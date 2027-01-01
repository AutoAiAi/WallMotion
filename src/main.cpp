// SPDX-License-Identifier: AGPL-3.0-or-later
// Copyright (C) 2026 AutoAiAi · WallMotion (3A动态桌面)
// 本文件是 WallMotion 的一部分，以 GNU Affero General Public License v3.0 发布；详见仓库根目录 LICENSE。
//
// main.cpp —— 动态壁纸引擎（C++ / Win32 / Direct3D 11）
//
// 多壁纸：
//   · 默认「捕鱼达人」—— 点击桌面发射渔网捕鱼，金币 / 连击计分
//   · 第二款「星云磁场」—— 紫色深空星云与漂浮星尘
//
// 运行形态：
//   1 桌面层（默认）：挂进 explorer 的 WorkerW，真正躺在桌面图标之下
//   0 覆盖层：铺满桌面、沉在所有应用之下
// 两种形态都是点击穿透，桌面照常可用；鼠标交互靠 GetCursorPos 全局轮询。
//
// 所有控制都在右下角托盘图标里（右键菜单）：切壁纸 / 切形态 / 调密度 / 退出。
// 桌面画面上不显示任何文字提示。

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#include <winreg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <exdisp.h>
#include <oleidl.h>
#include <uiautomation.h>
#include <commdlg.h>
#include <wininet.h>
#include <windowsx.h>
#include <commctrl.h>
#include <richedit.h>
#include <objidl.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "config.h"
#include "icons.h"
#include "macbar.h"
#include "overlay.h"
#include "search.h"
#include "palettes.h"
#include "renderer.h"
#include "scene.h"
#include "scene_ocean.h"
#include "scene_nebula.h"
#include "scene_styles.h"
#include "walllogo.h"
#include "components.h"
#include "vault.h"
#include "casting.h"
namespace wpgal { static const wchar_t* DynName(const wchar_t* zh); }
#include "scene_video.h"
#include "scene_image.h"
#include "scene_desktop.h"
#include "onlinephotos.h"
#include "update.h"
#include "kantu.h"
#include "pet.h"
#include "transfer.h"
#include "widget.h"
#include "nav.h"
#include "webwall.h"

static const int kInteractiveScene = 11;   // 交互壁纸（WebView2，占位场景，实际窗口由 webwall 管理）

static const wchar_t* kClassName  = L"DynamicWallpaperWnd";
static const wchar_t* kTrayClass  = L"DynamicWallpaperTray";
static const wchar_t* kAppTitle   = L"WALLMOTION";
static const wchar_t* kAppTitleCN = L"3A动态桌面";

// ---------------------------------------------------------------- 状态
struct App {
    HWND      hwnd = nullptr;
    HWND      trayHost = nullptr;
    HICON     trayIcon = nullptr;
    HINSTANCE inst = nullptr;

    Renderer     renderer;
    Config       cfg;
    std::wstring cfgPath;

    std::vector<Scene*> scenes;
    int sceneIndex = 0;

    bool  paused = false;

    int   width = 1920, height = 1080;
    float time = 0.0f;
    float fpsTimer = 0.0f;
    int   fpsFrames = 0;
    float fps = 60.0f;
    float slowTimer = 0.0f;

    BYTE  keyNow[256] = {};
    BYTE  keyPrev[256] = {};

    POINT mousePos = { 0, 0 };
    bool  mouseInside = true;
    bool  mouseDown = false;
    bool  mousePrev = false;
    bool  mouseClicked = false;
    bool  overWallpaper = true;
    bool  rmbPrev = false;

    DesktopIcons icons;
    int   dragIdx = -1;
    int   dockSlot = -1;      // 正在拖动的 Dock 收藏槽位（-1 = 没在拖）
    int   fenceIdx = -1;      // 正在拖动/缩放的整理框下标
    bool  newFenceAtStart = false;   // --new-fence：启动后在鼠标处新建一个格子
    int   startToolAction = 0;       // 桌面快捷方式：1 截图 2 新建便签
    int   fenceMode = 0;      // 1 移动  2 改大小
    POINT pressPos = { 0, 0 };
    POINT hookPress = { 0, 0 };       // 低级钩子记下的本次左键按下点（客户区坐标）
    bool  hookPressValid = false;     // hookPress 是否有待消费的按下点
    DWORD lastClickTick = 0;
    int   lastClickIdx = -1;
    int   ctrlClickDeselect = -1;   // Ctrl+点击已选图标：没拖动松手时取消选中（按住拖动则是整组复制）

    bool  running = true;
    bool  embedded = false;
    bool  shotBar = false;      // 调试：--shot-bar（把菜单栏存图自检后退出）
    bool  shotLp  = false;      // 调试：--shot-lp（打开 Launchpad 存图自检后退出）
    bool  shotDesk = false;     // 调试：--shot-desk（只存桌面 + Dock）
    float sinkTimer = 0.0f;
    float autoWpTimer = 0.0f;    // 自动壁纸计时（秒）
    float autoOnlineWait = 0.0f; // 自动壁纸等待在线图片下载的时间（秒）
    bool  autoPending = false;   // 自动壁纸正在等下一张在线图片就绪
};

static const float kAutoWallpaperSec = 30.0f;   // 自动壁纸轮换间隔

static App g;
static DWORD g_mainTid = 0;   // 主线程 ID：其它线程要主循环退出时可 PostThreadMessage(WM_QUIT)

// 桌面图标的客户区坐标原点：壁纸窗口可见时就是它的屏幕原点；关闭壁纸后壁纸窗口被隐藏，
// 桌面改画在位于屏幕 (0,0) 的全屏 Chrome 透明层上，此时隐藏窗口的 ClientToScreen 不再可靠，
// 必须回退到屏幕原点，否则点击/拖动坐标整体偏移，图标全部点不中。
static POINT LayerOrigin()
{
    POINT o = { 0, 0 };
    if (g.hwnd && IsWindowVisible(g.hwnd)) ClientToScreen(g.hwnd, &o);
    return o;
}
static VideoScene*  g_videoScene = nullptr;  // 场景表下标 2（视频壁纸）
static PictureScene* g_imageScene = nullptr; // 场景表下标 3（图片壁纸）
static DesktopWallpaperScene* g_desktopScene = nullptr; // 场景表下标 8（本机壁纸）

static inline float Clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static inline float SmoothStep(float a, float b, float x)
{
    float t = Clampf((x - a) / (b - a), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// ---------------------------------------------------------------- 运行日志
static LARGE_INTEGER g_logFreq = {}, g_logStart = {};
static bool LogClockReady()
{
    if (!g_logFreq.QuadPart) {
        QueryPerformanceFrequency(&g_logFreq);
        QueryPerformanceCounter(&g_logStart);
    }
    return g_logFreq.QuadPart != 0;
}
static void LogA(const char* msg)
{
    static wchar_t path[MAX_PATH * 2] = {};
    if (!path[0]) {
        std::wstring p = JoinPath(ExeDir(), L"wallpaper_log.txt");
        wcsncpy(path, p.c_str(), MAX_PATH * 2 - 1);
    }
    FILE* f = _wfopen(path, L"ab");
    if (!f) return;
    if (LogClockReady()) {
        LARGE_INTEGER now = {};
        QueryPerformanceCounter(&now);
        const double ms = (double)(now.QuadPart - g_logStart.QuadPart) * 1000.0 / g_logFreq.QuadPart;
        fprintf(f, "[%8.1f ms] %s\n", ms, msg);
    } else {
        fprintf(f, "%s\n", msg);
    }
    fclose(f);
}

// ---------------------------------------------------------------- 帧耗时诊断（p50 / p95）
static double PerfNowMs()
{
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER n = {};
    QueryPerformanceCounter(&n);
    return (double)n.QuadPart * 1000.0 / (double)f.QuadPart;
}
struct PerfStat {
    static const int N = 512;
    double a[N];
    int n = 0;
    void add(double v) { if (n < N) a[n++] = v; }
    double pct(double q) const
    {
        if (n <= 0) return 0.0;
        double t[N];
        memcpy(t, a, sizeof(double) * n);
        std::sort(t, t + n);
        int i = (int)(q * (n - 1));
        if (i < 0) i = 0;
        if (i >= n) i = n - 1;
        return t[i];
    }
    void reset() { n = 0; }
};
static PerfStat g_pfGap, g_pfWork, g_pfScene, g_pfIcons, g_pfPresent, g_pfClickDetect, g_pfClickFull, g_pfRenders, g_pfDraws, g_pfIdleWork;
static double g_idleWorkSum = 0.0;
static double g_perfSceneMs = 0, g_perfIconsMs = 0, g_perfPresentMs = 0;
static double g_perfClickDetectMs = -1, g_perfClickFullMs = -1;
static double g_perfPrevFrameStart = 0, g_perfLastLogMs = 0;
static double g_clickDownMs = -1.0;       // 本帧这次点击的按下时刻（PerfNowMs）
static DWORD  g_clickEvTick = 0;          // 本帧这次点击的按下系统 tick（钩子 ms->time）
static int g_perfLoops = 0;
static volatile LONG g_wkKey = 0, g_wkMove = 0, g_wkClick = 0, g_wkOther = 0;
static int g_rzScene = 0, g_rzUi = 0, g_rzWoke = 0, g_rzMsg = 0, g_rzRenders = 0;
static int g_perfLastMsg = 0;
static void PerfMaybeLog()
{
    const double now = PerfNowMs();
    if (g_perfLastLogMs <= 0.0) { g_perfLastLogMs = now; return; }
    if (now - g_perfLastLogMs < 5000.0) return;
    g_perfLastLogMs = now;
    char b[640];
    snprintf(b, sizeof(b),
             "perf: loops=%d frames=%d renders=%d (scene=%d ui=%d woke=%d msg=%d lastmsg=0x%X wk=%ld/%ld/%ld/%ld) gap p50=%.1f p95=%.1f | work p50=%.1f p95=%.1f | idleWork p50=%.2f sum=%.0fms(n=%d) | scene px p50=%.1f p95=%.1f | icons p50=%.1f p95=%.1f | present p50=%.1f p95=%.1f | draws p50=%.0f | clickDetect p50=%.1f p95=%.1f (n=%d) | clickFull p50=%.1f p95=%.1f (n=%d)",
             g_perfLoops, g_pfGap.n, g_pfRenders.n, g_rzScene, g_rzUi, g_rzWoke, g_rzMsg, g_perfLastMsg,
             g_wkKey, g_wkMove, g_wkClick, g_wkOther,
             g_pfGap.pct(0.5), g_pfGap.pct(0.95),
             g_pfWork.pct(0.5), g_pfWork.pct(0.95),
             g_pfIdleWork.pct(0.5), g_idleWorkSum, g_pfIdleWork.n,
             g_pfScene.pct(0.5), g_pfScene.pct(0.95),
             g_pfIcons.pct(0.5), g_pfIcons.pct(0.95), g_pfPresent.pct(0.5), g_pfPresent.pct(0.95),
             g_pfDraws.pct(0.5),
             g_pfClickDetect.pct(0.5), g_pfClickDetect.pct(0.95), g_pfClickDetect.n,
             g_pfClickFull.pct(0.5), g_pfClickFull.pct(0.95), g_pfClickFull.n);
    LogA(b);
    g_pfGap.reset(); g_pfWork.reset(); g_pfScene.reset(); g_pfIcons.reset(); g_pfPresent.reset();
    g_pfClickDetect.reset(); g_pfClickFull.reset(); g_pfRenders.reset(); g_pfDraws.reset();
    g_pfIdleWork.reset(); g_idleWorkSum = 0.0;
    g_perfLoops = 0;
    g_wkKey = g_wkMove = g_wkClick = g_wkOther = 0;
    g_rzScene = g_rzUi = g_rzWoke = g_rzMsg = 0;
}

static bool KeyPressed(int vk)
{
    return (g.keyNow[vk] & 0x80) && !(g.keyPrev[vk] & 0x80);
}

static Scene* CurrentScene()
{
    if (g.scenes.empty()) return nullptr;
    if (g.sceneIndex < 0 || g.sceneIndex >= (int)g.scenes.size()) g.sceneIndex = 0;
    return g.scenes[g.sceneIndex];
}

// ---------------------------------------------------------------- 桌面层 / 覆盖层
static HWND FindTopByClass(const wchar_t* cls)
{
    struct Ctx { const wchar_t* cls; HWND found; } ctx = { cls, nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t buf[64] = {};
        GetClassNameW(h, buf, 64);
        if (wcscmp(buf, c->cls) == 0) { c->found = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

// 找承载桌面图标的那个顶层窗口（内含 SHELLDLL_DefView 的 WorkerW）
static void NotifyResize(int w, int h);
static void MarkNotFullscreenApp(HWND h);

static HWND FindIconHost()
{
    struct Ctx { HWND found; } ctx = { nullptr };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        if (FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr)) {
            c->found = h;
            return FALSE;
        }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.found;
}

// 找“真正在图标下面画桌面背景”的那个 WorkerW（Win10 1803+ 的 Lively / Weebp 做法）：
// 给 Progman 发 0x052C 后，桌面会拆成两层 —— 内藏 SHELLDLL_DefView 的 WorkerW（图标层）
// 和 z 序排在它后面的 WorkerW（背景层）。只有把窗口挂到背景层，才会“壁纸看得见、图标照旧”。
// （之前挂 Progman+HWND_BOTTOM 的方案：图标层 SHELLDLL_DefView 不透明画静态壁纸，把我们的画面全盖住了）
static HWND FindWallpaperWorkerW()
{
    HWND progman = FindTopByClass(L"Progman");
    if (!progman) return nullptr;
    auto findHost = []() -> HWND {
        HWND host = nullptr;
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            wchar_t cls[32] = {};
            GetClassNameW(h, cls, 32);
            if (wcscmp(cls, L"WorkerW") != 0) return TRUE;
            if (FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr)) { *(HWND*)lp = h; return FALSE; }
            return TRUE;
        }, (LPARAM)&host);
        return host;
    };
    HWND host = findHost();
    if (!host) {   // 还没拆过：发 0x052C 让 Progman 生成 WorkerW 层
        DWORD_PTR res = 0;
        SendMessageTimeoutW(progman, 0x052C, 0xD, 0, SMTO_NORMAL, 1000, &res);
        SendMessageTimeoutW(progman, 0x052C, 0xD, 1, SMTO_NORMAL, 1000, &res);
        host = findHost();
    }
    if (!host) return nullptr;
    HWND behind = FindWindowExW(nullptr, host, L"WorkerW", nullptr);   // z 序里排在图标宿主之后的那一个
    if (!behind || FindWindowExW(behind, nullptr, L"SHELLDLL_DefView", nullptr)) return nullptr;
    return behind;
}

// 真正躺在桌面图标之下：把自己这张顶层窗口插到 Progman 的正前方。
// Progman 在画桌面壁纸，图标宿主 WorkerW 夹在我们上面，于是“壁纸之上、图标之下”。
static bool PlaceAboveProgman()
{
    if (!g.hwnd) return false;
    HWND progman = FindTopByClass(L"Progman");
    if (!progman) return false;

    if (GetParent(g.hwnd)) {
        SetParent(g.hwnd, nullptr);
        SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        g.embedded = false;
    }

    HWND host = FindIconHost();

    // 桌面分层模式：桌面图标是 SHELLDLL_DefView，只要还是顶层窗口，怎么排都压在图标上面。
    // 成熟做法（Lively / Weebp）是把自己的窗口变成桌面壳的子窗口，压在图标层之下 ——
    // 于是"壁纸在图标之下"，图标的一切（选中/拖拽/右键/重命名/角标）都还是 explorer 原生的。
    if (g.cfg.nativeDesk) {
        // 挂到「图标层后面的那个 WorkerW」（背景层）；拆不出来才退回 Progman
        HWND target = FindWallpaperWorkerW();
        if (!target) target = progman;
        if (GetParent(g.hwnd) != target) {
            SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_CHILD | WS_VISIBLE);
            SetParent(g.hwnd, target);
            g.embedded = true;
        }
        RECT pr = {};
        GetWindowRect(target, &pr);
        const int tw = pr.right - pr.left, th = pr.bottom - pr.top;
        // 关键：必须紧贴「图标层 SHELLDLL_DefView」的正下方，而不是盲目 HWND_BOTTOM。
        // 有些机器（如本机 Win11）没有拆出独立背景 WorkerW，Progman 下同时挂着
        // SHELLDLL_DefView（图标）、画 Windows 静态壁纸的 WorkerW 和我们的窗口；
        // 若用 HWND_BOTTOM 会沉到那个 WorkerW 之下，动态壁纸和画在壁纸层上的栅栏卡片
        // 全被系统壁纸盖住（表现为"新建格子没反应 / 看不到任何格子"）。
        // SetWindowPos(hwnd, X) 把 hwnd 插到 X 正下方，于是夹在「图标层」和「系统壁纸层」之间。
        HWND defview = FindWindowExW(target, nullptr, L"SHELLDLL_DefView", nullptr);
        HWND after = defview ? defview : HWND_BOTTOM;
        SetWindowPos(g.hwnd, after, 0, 0, tw > 0 ? tw : 0, th > 0 ? th : 0,
                     SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return true;
    }

    if (host && GetWindow(g.hwnd, GW_HWNDNEXT) == host) return true;   // 已经在图标层之下了

    // 先沉到底，再一格一格往上顶，直到“我后面紧挨着图标宿主”
    SetWindowPos(g.hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (!host) return true;
    for (int i = 0; i < 96; ++i) {
        if (GetWindow(g.hwnd, GW_HWNDNEXT) == host) break;
        HWND prev = GetWindow(g.hwnd, GW_HWNDPREV);
        if (!prev) break;
        SetWindowPos(g.hwnd, prev, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    return true;
}

// 顶层根窗口是不是真正的桌面壳（Progman / WorkerW，个别系统上桌面图标层直接作为顶层窗口）。
// 注意只能看根窗口的类名：资源管理器「文件夹窗口」里的 SHELLDLL_DefView / SysListView32 /
// DirectUIHWND 子窗口和桌面图标视图同名，按子窗口类名判断会把文件夹窗口当成桌面
// （实测：在 Explorer 里右键文件会同时弹出文件菜单 + 桌面背景菜单两份，Delete/F2 也会误伤桌面图标）。
static bool IsShellDesktopRoot(HWND root)
{
    if (!root) return false;
    wchar_t k[64] = {};
    if (!GetClassNameW(root, k, 63)) return false;
    if (!wcscmp(k, L"Progman") || !wcscmp(k, L"WorkerW")) return true;
    return !wcscmp(k, L"SHELLDLL_DefView") || !wcscmp(k, L"SysListView32");
}

// 桌面壳窗口（原生桌面/壁纸/图标层）：覆盖层模式下它们永远不该露在我们的动态壁纸上面
static bool IsShellDesktopWindow(HWND h)
{
    if (!h) return false;
    HWND root = GetAncestor(h, GA_ROOT);
    return IsShellDesktopRoot(root ? root : h);
}

// 压到“桌面之上、所有应用之下”（自绘覆盖层模式）。
// 注意 SetWindowPos(hwnd, X) 的语义是「把 hwnd 插到 X 的正下方」（X 在 z 序里排在 hwnd 前面），
// 所以想放在桌面壳的正上方，要传「壳上面紧邻的那个窗口」；没有（或紧邻的是 topmost 任务栏）就用 HWND_TOP。
// 之前那套「沉底再逐格往上顶」的循环其实每步都是原地不动，Win+D 把 Progman 顶到前面后就再也回不来。
static void FastLiftDesktopLayer();   // 见下方：立刻把小组件 / 网址导航等桌面层窗口插回桌面壳正上方
static void EnsureDesktopLayerWindows();   // 见下方：确保小组件 / 网址导航等桌面层窗口都已创建且可见

static bool SinkAboveDesktop()
{
    if (!g.cfg.featWallpaper) return false;   // 壁纸已关闭：窗口处于隐藏态，别把它重新显出来
    if (g.cfg.nativeDesk) {
        if (!FindTopByClass(L"Progman")) return false;
        PlaceAboveProgman();
        return true;
    }
    // 找到 z 序里最高的那个可见桌面壳（Win11 上可能是 Progman，也可能是内含 SHELLDLL_DefView 的 WorkerW）
    const int scrW = GetSystemMetrics(SM_CXSCREEN), scrH = GetSystemMetrics(SM_CYSCREEN);
    HWND shell = nullptr;
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h)) continue;
        wchar_t k[64] = {};
        if (!GetClassNameW(h, k, 63)) continue;
        if (wcscmp(k, L"Progman") && wcscmp(k, L"WorkerW")) continue;
        RECT r = {};
        if (!GetWindowRect(h, &r)) continue;
        // 只要铺满屏幕的桌面壳（其它应用的 WorkerW 不算）
        if ((r.right - r.left) < scrW || (r.bottom - r.top) < scrH * 9 / 10) continue;
        shell = h;
        break;
    }
    if (!shell) return false;
    if (GetWindow(g.hwnd, GW_HWNDNEXT) == shell) return true;      // 已经紧贴在桌面壳正上方
    HWND above = GetWindow(shell, GW_HWNDPREV);
    if (above == g.hwnd) return true;
    if (above && (GetWindowLongW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) above = nullptr;
    SetWindowPos(g.hwnd, above ? above : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    // 把壁纸窗口重新插回桌面壳上方时（Win+D / 桌面刷新 / 3s 守护），它可能被插到了小组件、网址导航之上：
    // 同一步里立刻把它们放回壁纸窗口之上，避免「桌面刷新后小组件被壁纸盖住闪一下」。
    // 先确保小组件 / 网址导航窗口都在（如果刚才被桌面壳抬起时短暂藏掉，这里同步拉回来，不留 1 帧空档）。
    EnsureDesktopLayerWindows();
    FastLiftDesktopLayer();
    return true;
}

static bool g_peek;   // Peek 速览态（定义见下方 TogglePeek）

// ---------------------------------------------------------------- 桌面层 z 序（小组件 / 网址导航）
static bool IsDesktopLayerOwnWindow(HWND w)
{
    if (!w) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId()) return false;
    wchar_t cls[64] = {};
    GetClassNameW(w, cls, 63);
    return !wcscmp(cls, L"WmDesktopWidget") || !wcscmp(cls, L"WmDesktopNav") ||
           !wcscmp(cls, L"WmNoteEditHost") || !wcscmp(cls, L"WallMotionChrome");
}

// 桌面层锚点基准窗口：覆盖层模式下是壁纸窗口自身；原生桌面模式（壁纸已嵌进 WorkerW/Progman）
// 取 z 序最靠前的可见桌面壳（Progman，或铺满屏幕/内含 SHELLDLL_DefView 的 WorkerW）。
static HWND DesktopLayerBase()
{
    // 按 z 序从上往下找最高的可见基准：壁纸窗口或桌面壳，谁在上面就以谁为基准。
    // 不能无条件返回壁纸窗口：Win10 桌面刷新时桌面壳会短暂压到壁纸上方，此时仍以壁纸为基准
    // 会把小组件 / 桌宠插到壳下面，看起来刷新时闪隐藏一下。
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h)) continue;
        if (g.hwnd && h == g.hwnd && !GetParent(h)) return h;
        wchar_t cls[32] = {};
        if (!GetClassNameW(h, cls, 32)) continue;
        if (wcscmp(cls, L"Progman") && wcscmp(cls, L"WorkerW")) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == GetCurrentProcessId()) continue;
        const bool hasDef = FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr;
        RECT r = {};
        if (!GetWindowRect(h, &r)) continue;
        const bool full = (r.right - r.left) >= sw && (r.bottom - r.top) >= sh * 9 / 10;
        if (hasDef || full) return h;
    }
    return nullptr;
}

HWND DesktopLayerAnchor(HWND h)
{
    HWND base = DesktopLayerBase();
    // 找不到桌面壳时保持原 z 序不动（绝不能返回 HWND_BOTTOM：会把窗口沉到桌面下面，点击后直接看不见）
    if (!base) return h;
    // 从桌面壳往上逐层扫描（GW_HWNDPREV = 更靠前/更上层）：中间只夹着自己的桌面层窗口 → 已在带内，保持不动
    for (HWND w = GetWindow(base, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == h) return h;
        if (!IsWindowVisible(w)) continue;
        if (!IsDesktopLayerOwnWindow(w)) {
            // 已经紧贴在该窗口正下方（仍高于桌面壳）→ 无需再 SetWindowPos，避免每次都重排导致闪一下
            if (GetWindow(w, GW_HWNDNEXT) == h) return h;
            break;
        }
    }
    // 重新插到桌面壳正上方：SetWindowPos 的 hwndInsertAfter 是「位于其下方」的参照
    HWND after = GetWindow(base, GW_HWNDPREV);
    if (after == h) return h;
    if (!after) {
        // 桌面壳已在最高处：h 已经是最高非置顶可见窗口就不用动（Win10 点击桌面后常见）
        for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
            if (!IsWindowVisible(w)) continue;
            if (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) continue;
            if (w == h) return h;
            break;
        }
        return HWND_TOP;
    }
    return after;
}

void PlaceDesktopLayerWindow(HWND h)
{
    if (!h || !IsWindow(h) || !IsWindowVisible(h)) return;
    HWND a = DesktopLayerAnchor(h);
    if (a == h) return;
    SetWindowPos(h, a, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static bool g_desktopRaiseInProgress = false;   // RaiseDesktopLayerWindow 执行期间放行小组件的 z 序守卫

bool DesktopLayerRaiseActive() { return g_desktopRaiseInProgress; }

void RaiseDesktopLayerWindow(HWND h)
{
    if (!h || !IsWindow(h) || !IsWindowVisible(h)) return;
    if (GetWindowLongPtrW(h, GWL_EXSTYLE) & WS_EX_TOPMOST) return;   // 置顶窗口不参与桌面层排序
    HWND base = DesktopLayerBase();
    if (!base) return;
    HWND after = HWND_TOP;
    // 从桌面壳往上逐层扫描（GW_HWNDPREV = 更上层）：跳过自己的桌面层窗口（其他小组件/导航/编辑宿主），
    // 遇到的第一个可见外部窗口就是“桌面层天花板”，把 h 插到它正下方（桌面层最上层）。
    // 若一路到顶（或遇到置顶窗口）则用 HWND_TOP：仍在所有普通应用窗口之下，不会盖住别人的窗口。
    for (HWND w = GetWindow(base, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (w == h) continue;
        if (!IsWindowVisible(w)) continue;
        if (IsDesktopLayerOwnWindow(w)) continue;
        if (!(GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST)) after = w;
        break;
    }
    // 已经紧贴在该参照窗口正下方（桌面层最上层）就不动，避免无谓重排闪烁
    if (after != HWND_TOP && GetWindow(after, GW_HWNDNEXT) == h) return;
    if (after == HWND_TOP) {
        for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
            if (!IsWindowVisible(w)) continue;
            if (GetWindowLongPtrW(w, GWL_EXSTYLE) & WS_EX_TOPMOST) continue;
            if (w == h) return;      // 已经是最高普通窗口
            break;
        }
    }
    g_desktopRaiseInProgress = true;
    SetWindowPos(h, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    g_desktopRaiseInProgress = false;
}

// 覆盖层模式：Win+D / 显示桌面后，系统会把 explorer 的桌面壳（Progman，连同原生图标层）提到最前面盖住我们。
// 一旦命中测到「壁纸窗口上面是桌面壳」，立刻把覆盖层重新插回桌面壳正上方（仍低于任务栏和普通应用）。
static bool KeepWallpaperAboveDesktop()
{
    if (g_peek) return false;
    if (!g.hwnd || g.embedded || g.cfg.nativeDesk || !IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) return false;
    POINT p = { g.width / 2, g.height / 2 };
    HWND at = WindowFromPoint(p);
    if (!at) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(at, &pid);
    if (pid == GetCurrentProcessId()) return false;       // 我们已经在最上面
    if (!IsShellDesktopWindow(at)) return false;          // 被普通应用窗口盖住：不抢
    const bool moved = SinkAboveDesktop();
    if (moved) {
        MarkNotFullscreenApp(g.hwnd);                     // 重新声明非全屏，防止任务栏 topmost 被系统摘掉
        FastLiftDesktopLayer();                           // 壁纸被抬起后，小组件 / 网址导航同步留在它上面
    }
    return moved;
}

// 关闭桌面整理（overlay 模式）：把壁纸窗口临时嵌到桌面图标层之下（与 nativeDesk 相同做法），
// 让 explorer 原生默认图标盖在动态壁纸之上，恢复系统原生图标与框选/拖拽交互。
static bool EmbedWallpaperUnderIcons()
{
    if (!g.hwnd || !IsWindow(g.hwnd) || !g.cfg.featWallpaper) return false;
    if (g.cfg.nativeDesk) return PlaceAboveProgman();   // 原生桌面模式本身已嵌在图标层之下
    HWND progman = FindTopByClass(L"Progman");
    if (!progman) return false;
    HWND target = FindWallpaperWorkerW();
    if (!target) target = progman;
    if (GetParent(g.hwnd) != target) {
        SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_CHILD | WS_VISIBLE);
        SetParent(g.hwnd, target);
        g.embedded = true;
    }
    RECT pr = {};
    GetWindowRect(target, &pr);
    const int tw = pr.right - pr.left, th = pr.bottom - pr.top;
    HWND defview = FindWindowExW(target, nullptr, L"SHELLDLL_DefView", nullptr);
    HWND after = defview ? defview : HWND_BOTTOM;   // SetWindowPos(hwnd, X) 插到 X 正下方
    SetWindowPos(g.hwnd, after, 0, 0, tw > 0 ? tw : g.width, th > 0 ? th : g.height,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return true;
}

static void NotifyResize(int w, int h)
{
    g.width  = w;
    g.height = h;
    g.renderer.Resize(w, h);
    for (Scene* s : g.scenes) s->Resize(g.renderer, w, h);
    macbar::Refresh();
    chrome::Resize(w, h);
}

static void EnterOverlay()
{
    if (!g.cfg.featWallpaper) return;   // 壁纸已关闭：保持窗口隐藏，桌面由 Chrome 透明层上的整理界面接管
    if (g.embedded) {
        SetParent(g.hwnd, nullptr);
        g.embedded = false;
    }

    SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE,
                      WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES);
    WallDropTargetRegister(g.hwnd, true);

    POINT origin = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    GetMonitorInfoW(mon, &mi);

    const int w = mi.rcMonitor.right - mi.rcMonitor.left;
    const int h = mi.rcMonitor.bottom - mi.rcMonitor.top;
    SetWindowPos(g.hwnd, HWND_BOTTOM, mi.rcMonitor.left, mi.rcMonitor.top, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_FRAMECHANGED);
    SinkAboveDesktop();

    // 必须在「显示之后」才声明「不是全屏应用」：Win11 会把铺满整屏的顶层窗口当成全屏应用，
    // 自动摘掉任务栏的 WS_EX_TOPMOST；任务栏一旦不在置顶层，就会被满屏壁纸/Chrome 层压住、
    // 表现为「任务栏点了没反应」。显示前调用 MarkFullscreenWindow(FALSE) 无效（实测），
    // 显示后再调用才会让 shell 把任务栏留在置顶层。
    MarkNotFullscreenApp(g.hwnd);

    if (w != g.width || h != g.height) NotifyResize(w, h);
    // 关闭桌面整理时壁纸退到 explorer 图标层之下，让系统默认图标显示在动态壁纸之上
    if (!g.cfg.featTidy && !g.cfg.nativeDesk) EmbedWallpaperUnderIcons();
}

// ---------------------------------------------------------------- Peek 速览（Ctrl+Alt+Space）
// 栅栏/图标都在壁纸覆盖层里，平时被普通窗口盖着。速览 = 临时把覆盖层顶到最前（置顶），
// 像 PecoFence 的 Peek：看一眼 / 拿个文件；再按一次热键、Esc、或双击打开文件后自动收回。
static void TogglePeek(bool on)
{
    if (on == g_peek || !g.hwnd) return;
    g_peek = on;
    if (on) {
        SetWindowPos(g.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        LogA("peek: on (wallpaper + fences raised above apps)");
    } else {
        SetWindowPos(g.hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SinkAboveDesktop();
        MarkNotFullscreenApp(g.hwnd);
        LogA("peek: off");
    }
}

static void ApplyScene(int index)
{
    if (g.scenes.empty()) return;
    const int n = (int)g.scenes.size();
    g.sceneIndex = ((index % n) + n) % n;
    g.cfg.scene  = g.sceneIndex;
    // 视频解码器很吃内存：4K 视频源（H.264 参考帧池 + MF 转换器）实测常驻 ~700MB。
    // 只在真正使用「视频壁纸」时保持打开，切到其它壁纸立刻关闭释放；切回视频壁纸时按配置路径按需重开。
    if (g_videoScene) {
        if (g.sceneIndex == 2) {
            if (!g_videoScene->IsOpen() && !g.cfg.video.empty()) {
                LogA(g_videoScene->Open(Utf8ToWide(g.cfg.video)) ? "video wallpaper ok (on demand)"
                                                                 : "video wallpaper on-demand open FAILED");
            }
        } else if (g_videoScene->IsOpen()) {
            g_videoScene->Close();
            LogA("video wallpaper closed (scene changed -> decoder released)");
        }
    }
    g.scenes[g.sceneIndex]->SetDensity(g.cfg.density);
    if (g.sceneIndex == kInteractiveScene) {
        if (g.cfg.interactive.empty() ||
            !webwall::Show(Utf8ToWide(g.cfg.interactive), g.width, g.height)) {
            LogA("interactive wallpaper: open FAILED -> fallback desktop ocean");
            g.sceneIndex = 0;
            g.cfg.scene = 0;
            g.scenes[0]->SetDensity(g.cfg.density);
        }
    } else if (webwall::IsActive()) {
        webwall::Hide();
    }
    g.autoWpTimer = 0.0f;      // 刚切过壁纸，自动轮换重新计时
    g.autoOnlineWait = 0.0f;
    g.autoPending = false;
}

// ---------------------------------------------------------------- 托盘图标
#define WM_TRAYICON (WM_APP + 1)
static const UINT kTrayId = 1;

enum {
    IDM_OCEAN = 1001,
    IDM_DENS_UP, IDM_DENS_DOWN, IDM_DENS_RESET,
    IDM_PAUSE, IDM_HELP, IDM_EXIT,
    IDM_TIDY, IDM_RESCAN, IDM_RESET_LAYOUT, IDM_SEARCH, IDM_AUTOLOOSE, IDM_NEW_FENCE,
    IDM_STYLE_WIN, IDM_STYLE_MAC, IDM_DOCK, IDM_LAUNCHPAD, IDM_MACBAR, IDM_DOCK_RESET,
    IDM_MACBAR_TRAY, IDM_MODE_WIN = 1030, IDM_MODE_MAC = 1031, IDM_SEARCHBOX = 1032,
    IDM_PICK_VIDEO = 1033, IDM_PICK_IMAGE = 1034, IDM_SEARCHBOX_RESET = 1035, IDM_WP_AUTO = 1036,
    IDM_WP_OCEAN = 1021, IDM_WP_NEBULA = 1022, IDM_WP_VIDEO = 1023, IDM_WP_IMAGE = 1024,
    IDM_WP_AURORA = 1025, IDM_WP_SAKURA = 1026, IDM_WP_CYBER = 1027, IDM_WP_FOREST = 1028,
    IDM_WP_DESKTOP = 1029, IDM_AUTOSTART = 1037, IDM_TASKBAR_KEEP = 1038, IDM_ABOUT = 1039,
    IDM_PORTAL = 1040, IDM_RULE = 1041, IDM_HIDE_ICONS = 1042, IDM_RULE_MGR = 1043,
    IDM_WP_GALLERY = 1044, IDM_SEARCHBOX_BIGGER = 1045, IDM_SEARCHBOX_SMALLER = 1046,
    IDM_PET_START = 1047, IDM_PET_EXIT = 1048, IDM_TRANSFER = 1049,
    IDM_WIDGET_WEATHER = 1050, IDM_WIDGET_CALENDAR = 1051, IDM_WIDGET_CALC = 1052, IDM_WIDGET_NOTE = 1053, IDM_WIDGET_NEWNOTE = 1054,
    IDM_NAV = 1055, IDM_WIDGET_SHOT = 1056, IDM_WP_SPACE = 1057, IDM_WP_WOLF = 1058, IDM_WIDGET_COUNTDOWN = 1059, IDM_WIDGET_NAV = 1061,
    IDM_LANG_ZH = 1062, IDM_LANG_EN = 1063, IDM_LANG_MENU = 1064,
IDM_WIDGET_TRANSLATE = 1065, IDM_WIDGET_CHECKLIST = 1066,
    IDM_WIDGET_STATUS = 1200, IDM_WIDGET_ANNI, IDM_WIDGET_FESTIVAL, IDM_WIDGET_STOCK, IDM_WIDGET_FOREX,
    IDM_WIDGET_HABIT, IDM_WIDGET_MUYU, IDM_WIDGET_BOOK, IDM_WIDGET_POMO, IDM_WIDGET_MUSIC,
    IDM_RECORDER = 1060,
    IDM_FEAT_WALLPAPER = 1070, IDM_FEAT_TRANSFER = 1071, IDM_FEAT_TIDY = 1072,
    IDM_FEAT_PET = 1073, IDM_FEAT_WIDGETS = 1074, IDM_FEAT_NAV = 1075, IDM_FEAT_TOOLS = 1076,
    IDM_MODE_ROW = 1090,
    IDM_TIDY_PANEL = 1080, IDM_PET_PANEL = 1081, IDM_WIDGETS_PANEL = 1082, IDM_PAUSE_PANEL = 1083, IDM_TOOLS_PANEL = 1084,
    IDM_TOOL_NEWNOTE = 1095, IDM_TOOL_SHOT, IDM_TOOL_RECORDER,
    IDM_TOOL_UNINSTALL, IDM_TOOL_DRIVER, IDM_TOOL_SHUTDOWN,
    IDM_TOOL_VAULT = 1103,
    IDM_TOOL_CAST = 1104,
    IDM_PET_SKIN_CAT = 1101, IDM_PET_SKIN_WHALE
};

static HICON CreateFishIcon(int S)
{
    BITMAPV5HEADER bh = {};
    bh.bV5Size        = sizeof(BITMAPV5HEADER);
    bh.bV5Width       = S;
    bh.bV5Height      = -S;
    bh.bV5Planes      = 1;
    bh.bV5BitCount    = 32;
    bh.bV5Compression = BI_BITFIELDS;
    bh.bV5RedMask     = 0x00FF0000;
    bh.bV5GreenMask   = 0x0000FF00;
    bh.bV5BlueMask    = 0x000000FF;
    bh.bV5AlphaMask   = 0xFF000000;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP color = CreateDIBSection(screen, (BITMAPINFO*)&bh, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, screen);
    if (!color || !bits) return LoadIconW(nullptr, IDI_APPLICATION);

    BYTE* px = (BYTE*)bits;
    ZeroMemory(px, (size_t)S * S * 4);

    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            const float nx = ((float)x + 0.5f) / (float)S * 2.0f - 1.0f;
            const float ny = ((float)y + 0.5f) / (float)S * 2.0f - 1.0f;

            // 鱼身
            const float bx = (nx + 0.04f) / 0.66f;
            const float by = ny / 0.42f;
            const float body = 1.0f - SmoothStep(0.90f, 1.02f, sqrtf(bx * bx + by * by));

            // 叉尾
            const float dd = (-0.55f - nx) / 0.40f;
            float tail = 0.0f;
            if (dd > 0.0f && dd <= 1.0f) {
                const float half = 0.09f + 0.32f * dd;
                const float lobe = fminf(fabsf(ny - 0.32f * dd), fabsf(ny + 0.32f * dd));
                tail = 1.0f - SmoothStep(half - 0.07f, half, lobe);
            }

            float cov = body > tail ? body : tail;
            if (cov <= 0.004f) continue;

            // 上深下亮的青蓝渐变
            const float sh = 0.48f + 0.52f * Clampf(0.5f - ny * 0.55f, 0.0f, 1.0f);
            float r = 0.18f * sh, gg = 0.62f * sh, bb = 1.00f * sh;
            if (fabsf(ny + 0.02f) < 0.055f) { r = 0.72f; gg = 0.90f; bb = 1.00f; }

            const float ex = nx - 0.40f, ey = ny + 0.12f;
            if (ex * ex * 1.0f + ey * ey * 1.4f < 0.016f) { r = 0.02f; gg = 0.04f; bb = 0.09f; }

            BYTE* q = px + ((size_t)y * S + x) * 4;
            q[0] = (BYTE)(Clampf(bb, 0.0f, 1.0f) * 255.0f);
            q[1] = (BYTE)(Clampf(gg, 0.0f, 1.0f) * 255.0f);
            q[2] = (BYTE)(Clampf(r,  0.0f, 1.0f) * 255.0f);
            q[3] = (BYTE)(Clampf(cov, 0.0f, 1.0f) * 255.0f);
        }
    }

    HBITMAP mask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii = {};
    ii.fIcon    = TRUE;
    ii.hbmColor = color;
    ii.hbmMask  = mask;
    HICON ic = CreateIconIndirect(&ii);
    DeleteObject(color);
    DeleteObject(mask);
    return ic ? ic : LoadIconW(nullptr, IDI_APPLICATION);
}

// ---- 后台提示框 / 打开网页：MessageBox 和 ShellExecute 都可能在主线程里卡住渲染循环，
// 统一扔到短命工作线程里执行，壁纸/Dock/图标照常动，不会被「假死」。
struct AsyncMsgJob {
    std::wstring text;
    std::wstring title;
    UINT         flags;
    std::wstring url;
};
static DWORD WINAPI AsyncMsgWorker(LPVOID param)
{
    AsyncMsgJob* j = (AsyncMsgJob*)param;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (!j->text.empty())
        MessageBoxW(nullptr, j->text.c_str(), j->title.c_str(),
                    j->flags | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
    if (!j->url.empty())
        ShellExecuteW(nullptr, L"open", j->url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    CoUninitialize();
    delete j;
    return 0;
}
static void PostAsyncMsgJob(AsyncMsgJob* j)
{
    HANDLE th = CreateThread(nullptr, 0, AsyncMsgWorker, j, 0, nullptr);
    if (th) CloseHandle(th); else delete j;
}
static void ShowMessageAsync(const std::wstring& text, const std::wstring& title, UINT iconFlag)
{
    PostAsyncMsgJob(new AsyncMsgJob{ text, title, iconFlag, std::wstring() });
}

// ---- 使用说明独立窗口：可拖动 / 缩放 / 最大化，只读富文本 + 常显竖向滚动条（下拉条），
// 不再用超长 MessageBox（内容超出屏幕且无法滚动）。Esc 或右上角 × 关闭。
struct HelpWinJob { std::wstring text, title; };
static const UINT kHelpEditId = 100;

static LRESULT CALLBACK HelpEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    WNDPROC prev = (WNDPROC)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
        HWND p = GetParent(h);
        if (p) PostMessageW(p, WM_CLOSE, 0, 0);
        return 0;
    }
    if (prev) return CallWindowProcW(prev, h, msg, wp, lp);
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK HelpWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_SIZE: {
        HWND e = GetDlgItem(h, kHelpEditId);
        if (e) MoveWindow(e, 0, 0, LOWORD(lp), HIWORD(lp), TRUE);
        return 0;
    }
    case WM_SETFOCUS: {
        HWND e = GetDlgItem(h, kHelpEditId);
        if (e) SetFocus(e);
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc = {};
        GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush(RGB(22, 26, 34));
        FillRect((HDC)wp, &rc, b);
        DeleteObject(b);
        return 1;
    }
    case WM_CTLCOLORSTATIC: {   // 标准 EDIT 兜底时也保持深色底浅色字
        static HBRUSH sb = CreateSolidBrush(RGB(22, 26, 34));
        SetTextColor((HDC)wp, RGB(232, 236, 244));
        SetBkColor((HDC)wp, RGB(22, 26, 34));
        return (LRESULT)sb;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static DWORD WINAPI HelpWinThread(LPVOID param)
{
    HelpWinJob* job = (HelpWinJob*)param;
    if (!job) return 0;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    HMODULE rich = LoadLibraryW(L"Msftedit.dll");
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static const wchar_t* kCls = L"WallMotionHelpWindow";
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HelpWndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);   // 已注册过时返回失败也无妨

    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int w = 880, h = 740;
    if (w > sw - 80) w = sw - 80;
    if (h > sh - 100) h = sh - 100;
    if (w < 480) w = 480;
    if (h < 360) h = 360;
    RECT rc = { 0, 0, w, h };
    AdjustWindowRectEx(&rc, WS_OVERLAPPEDWINDOW, FALSE, 0);
    const int W = rc.right - rc.left, H = rc.bottom - rc.top;
    const int x = (sw - W) / 2, y = (sh - H) / 2;
    HWND hwnd = CreateWindowExW(0, kCls, job->title.c_str(), WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                x, y, W, H, nullptr, nullptr, inst, nullptr);
    if (!hwnd) {
        delete job;
        if (rich) FreeLibrary(rich);
        CoUninitialize();
        return 0;
    }

    // 深色标题栏（Win11 / 新版 Win10 支持则生效，不支持自动忽略）
    {
        HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
        if (dwm) {
            typedef HRESULT (WINAPI *DwmSetAttrFn)(HWND, DWORD, LPCVOID, DWORD);
            DwmSetAttrFn fn = (DwmSetAttrFn)GetProcAddress(dwm, "DwmSetWindowAttribute");
            BOOL dark = TRUE;
            if (fn) fn(hwnd, 20, &dark, sizeof(dark));
            FreeLibrary(dwm);
        }
    }

    // 统一 \r\n 换行，首尾留空行形成内边距
    std::wstring body = L"\r\n";
    for (wchar_t c : job->text) {
        if (c == L'\r') continue;
        if (c == L'\n') body += L"\r\n";
        else body += c;
    }
    body += L"\r\n";

    const wchar_t* editCls = rich ? MSFTEDIT_CLASS : L"EDIT";
    const DWORD edStyle = WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY |
                          ES_AUTOVSCROLL | ES_NOHIDESEL;
    HWND edit = CreateWindowExW(0, editCls, body.c_str(), edStyle, 0, 0, w, h,
                                hwnd, (HMENU)(INT_PTR)kHelpEditId, inst, nullptr);
    if (!edit && rich) {
        editCls = L"EDIT";
        edit = CreateWindowExW(0, editCls, body.c_str(), edStyle, 0, 0, w, h,
                               hwnd, (HMENU)(INT_PTR)kHelpEditId, inst, nullptr);
    }
    if (edit) {
        if (rich && editCls == MSFTEDIT_CLASS) {
            CHARFORMAT2W cf = {};
            cf.cbSize = sizeof(cf);
            cf.dwMask = CFM_FACE | CFM_SIZE | CFM_COLOR;
            wcscpy_s(cf.szFaceName, L"Microsoft YaHei UI");
            cf.yHeight = 270;   // 13.5pt
            cf.crTextColor = RGB(232, 236, 244);
            SendMessageW(edit, EM_SETCHARFORMAT, SCF_ALL, (LPARAM)&cf);
            SendMessageW(edit, EM_SETBKGNDCOLOR, 0, (COLORREF)RGB(22, 26, 34));
            SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(16, 16));
        } else {
            HFONT f = CreateFontW(-19, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
            SendMessageW(edit, WM_SETFONT, (WPARAM)f, TRUE);
        }
        SetWindowLongPtrW(edit, GWLP_USERDATA, (LONG_PTR)GetWindowLongPtrW(edit, GWLP_WNDPROC));
        SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)HelpEditProc);
        SendMessageW(edit, EM_SETSEL, 0, 0);
        SendMessageW(edit, EM_SCROLLCARET, 0, 0);
    }

    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);
    if (edit) SetFocus(edit);
    delete job;

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (rich) FreeLibrary(rich);
    CoUninitialize();
    return 0;
}

static void ShowHelpWindowAsync(const std::wstring& text, const std::wstring& title)
{
    HelpWinJob* job = new HelpWinJob{ text, title };
    HANDLE th = CreateThread(nullptr, 0, HelpWinThread, job, 0, nullptr);
    if (th) CloseHandle(th);
    else delete job;
}

static void ShowHelpBox()
{
    if (UiIsEN()) {
        const std::wstring en =
            L"3A Dynamic Desktop (WALLMOTION)\n\n"
            L"Wallpaper Gallery (tray menu > Dynamic Wallpaper, or the top menu bar > Wallpaper)\n"
            L"  - Dynamic: 8 built-in animated wallpapers. Click a card to apply, or hover and click Preview.\n"
            L"  - Online: Bing daily wallpapers. Click a card to download and set as wallpaper.\n"
            L"  - Local: use your current system wallpaper, a local image or a local video.\n"
            L"  - LOGO: overlay text and/or an image on the wallpaper with 9-grid position and size.\n"
            L"  - Auto Wallpaper: rotates to a new online photo every 30 seconds.\n\n"
            L"Desktop Organizer\n"
            L"  - Group desktop icons into cards; drag icons in/out, resize, lock, rename, or sort automatically.\n"
            L"  - Folder drawers map real folders directly onto the desktop.\n"
            L"  - Desktop Search Box: click or start typing on the desktop to search local and cloud files.\n"
            L"  - Hotkey Ctrl+Alt+Space briefly shows desktop groups above all windows.\n\n"
            L"File Transfer (phone scan)\n"
            L"  - Open File Transfer from the tray menu, then scan the QR code with your phone on the same Wi-Fi.\n"
            L"  - Phone → PC and PC → phone share one Transfer list with direction filters, a single file picker and one drop zone.\n"
            L"  - Files are transferred directly on your local network and never leave it.\n\n"
            L"Desktop Pet / Widgets / Quick Links / PC Tools\n"
            L"  - Desktop Pet: cute pet that reacts to typing, mouse movement and videos.\n"
            L"  - Widgets: Weather, Calendar, Converter, To-Do, Countdown and Quick Links.\n"
            L"  - Quick Links: click a site to open it, double-click for the full navigator.\n"
            L"  - PC Tools: sticky notes, screenshot, screen recording, uninstaller, driver installer, scheduled shutdown, safe box.\n\n"
            L"Hotkeys: F1 skin  F2 rename  F10 Launchpad  F3 Search  F4 density  Ctrl+Alt+F Search  Ctrl+Alt+A Screenshot  Ctrl+Alt+Q Record  Space Pause  F9 Exit";
        ShowHelpWindowAsync(en, L"3A Dynamic Desktop · User Guide");
        return;
    }
    const std::wstring msg =
        L"3A动态桌面（WALLMOTION）\n\n"
        L"多款动态壁纸（托盘「动态壁纸」或 macOS 菜单栏「壁纸」打开壁纸选择器）\n"
        L"  · 捕鱼达人：点击桌面朝目标发射渔网，网住鱼得金币；连续捕获触发连击加成（鲨鱼 100、金龙鱼 60）\n"
        L"  · 星云磁场：紫色星云团与暗尘带、柔和核心辉光、稀疏星点与漂浮星尘（鼠标点亮紫粉光晕）\n"
        L"  · 本机壁纸：直接使用当前 Windows 桌面壁纸（系统更换壁纸后自动更新）\n"
        L"  · 极光雪原：极光帘幕 + 雪山 + 冰湖倒影 + 飘雪（鼠标让极光微抬）\n"
        L"  · 樱色黄昏：落日、鸟居剪影、水面倒影 + 飘落樱花瓣（鼠标拨开花瓣）\n"
        L"  · 赛博霓虹：雨夜霓虹都市、飞车光轨、湿街倒影（鼠标点亮霓虹光晕）\n"
        L"  · 萤火森林：夜林月光、光柱雾气 + 萤火虫（鼠标吸引萤火虫）\n"
        L"  · 星球日出：漆黑行星剪影与一线亮边，太阳从弧线后探出成金色钻石环，云顶与大气随之点亮（纯自动循环，不随鼠标偏移）\n"
        L"  · 狼啸月：深蓝夜空、满月星野与蓝色云雾，狼直接站立在山洞崖顶对月狂啸（纯自动循环，不随鼠标偏移）\n"
        L"  · 壁纸 Logo：壁纸选择器「壁纸 LOGO」页可设置文字和图片作为 Logo，显示在壁纸上（九宫格位置、大小可调，支持透明底 PNG）\n"
        L"  · 自动壁纸：每 30 秒自动切换一张联网精选美图（必应每日壁纸，后台下载缓存；离线时轮换缓存或内置动态壁纸）\n\n"
        L"桌面整理\n"
        L"  · 格子标题栏：− 缩小/展开、锁形按钮 锁定位置（锁定后不能拖动/缩放）\n"
        L"  · 右键格子：锁定 / 缩小 / 重命名 / 显示方式（大图标网格 · 紧凑列表）/ 文件夹抽屉 / 整理这个格子…\n"
        L"  · 拖标题条移动格子，拖右下角改大小；把图标拖到框外，就摆在桌面上自动排整齐\n"
        L"  · 图标右键是系统原生菜单（打开 / 发送到 / 删除 / 属性…）\n"
        L"  · 自动归类规则：右键格子 →「添加自动归类规则…」；「管理自动归类规则…」集中查看 / 新增 / 编辑 / 删除规则，↑上移 / ↓下移 调优先级（越靠上越优先），按扩展名 / 关键词 / 大小 / 最近天数把新文件自动归进对应格子\n"
        L"  · 文件夹抽屉（真实文件夹）：右键格子 →「文件夹抽屉」→ 绑定已有文件夹（就地映射，文件不动）或新建抽屉文件夹并收纳本格文件（复制校验后原文件进回收站）；格子内双击子文件夹进入，右键可返回 / 在资源管理器中打开 / 解除绑定\n"
        L"  · 悬停折叠的格子自动展开；右键菜单「隐藏桌面图标」可隐藏 / 显示全部图标与栅栏；桌面空白处按住拖拽只做框选，不会自动新建格子（新建格子请用右键菜单）；移动/缩放格子 8px 吸附\n"
        L"  · 桌面文件可拖到软件图标/窗口上打开，拖到文件夹图标/文件夹窗口/门户格子里放入；同盘拖拽默认移动、跨盘自动复制，按住 Ctrl 拖拽复制、Shift 拖拽强制移动（对齐 Windows 原生桌面）\n"
        L"  · Ctrl+Alt+Space 速览：把桌面栅栏临时提到所有窗口之上，再按一次 / Esc / 双击打开文件后收回\n\n"
        L"桌面搜索框 / 本地搜索\n"
        L"  · 桌面搜索框点一下即可打开本地搜索；也可以直接在桌面上打字，自动打开搜索并输入\n"
        L"  · 拖搜索框的右边缘 / 下边缘 / 右下角可调整大小（尺寸自动记住）\n"
        L"  · 托盘菜单「桌面整理 ▸」可开关「桌面搜索框」或复位位置；按 F3（或 Ctrl+Alt+F）随时打开本地搜索\n"
        L"  · 搜索窗支持分类胶囊筛选，结果右键可打开所在位置 / 复制完整路径\n\n"
        L"文件互传（手机扫码）\n"
        L"  · 托盘菜单「文件互传…」：打开电脑端页面并显示二维码\n"
        L"  · 手机和电脑连同一个 Wi-Fi，扫码后手机与电脑双向文件都汇总到「传输」列表，可按方向筛选并直接下载\n"
            L"  · 手机上传的文件保存在「下载\\3A互传」；电脑添加的文件可在手机下载\n"
        L"  · 只在局域网内直连，不经过外网；首次使用若 Windows 防火墙弹窗请点「允许访问」\n\n"
        L"托盘菜单分类\n"
        L"  · 右侧「动态壁纸」直接打开壁纸选择器；壁纸密度在「动态壁纸」页底部调节\n"
        L"  · 最上方「文件互传」打开手机扫码互传页面\n"
        L"  · 「桌面整理 ▸」桌面格子、自动归类规则、文件夹门户、图标整理与搜索框设置\n"
        L"  · 「桌面宠物 ▸」内置橘猫桌面宠物：你打字它也敲键盘、你动鼠标它也推鼠标、你看视频它也吃爆米花看电视\n\n"
        L"图片打不开 / 全能看图王\n"
        L"  · 点击系统打不开的图片（HEIC / PSD / RAW 等）会弹出下载提示\n"
        L"  · 点「立即下载并安装」自动下载官方最新版「全能看图王」：软件内多线路加速 + 断点续传，下载完自动启动安装\n\n"
        L"图片壁纸 / 视频壁纸\n"
        L"  · 壁纸选择器「本地」标签：选择本地 PNG / JPG / BMP 图片，等比铺满屏幕（不拉伸）\n"
        L"  · 壁纸选择器「本地」标签：选择本地 MP4 / MOV / WMV 等视频，静音循环、铺满屏幕\n"
        L"  · 空格暂停动画时视频壁纸会定格画面；两者的路径都会记住，下次启动直接还原\n\n"
        L"Dock 栏（macOS 显示方式下）\n"
        L"  · 按住图标左右拖：调顺序；往上拖出面板松手：从 Dock 移除\n"
        L"  · 把桌面图标拖到 Dock 上松手：加进 Dock\n"
        L"  · 鼠标扫过时图标随距离柔和起伏放大，停在一格不再闪烁\n\n"
        L"Launchpad 全屏面板（F10，或托盘菜单 / Dock 启动台按钮）\n"
        L"  · 默认显示一屏热门应用；直接打字可搜索本机全部软件（支持拼音 / 英文别名）\n"
        L"  · 回车启动第一个结果，退格删字，Esc 关闭\n\n"
        L"顶部菜单栏右上角：运行中 / 托盘里的软件图标\n"
        L"  · 点一下前置该窗口，右键弹它的系统菜单\n"
        L"左上或右下托盘图标右键：点 Windows 桌面 / macOS 桌面 一键切换整套界面\n"
        L"  · Windows 桌面：原有桌面 + 文件整理框 + 捕鱼达人壁纸\n"
        L"  · macOS 桌面：图标靠右 + Dock + 顶部菜单栏 + 星云磁场壁纸\n"
        L"热键：F1 形态  F2 重命名选中图标  F10 Launchpad  F3 本地搜索  F4 加密  Ctrl+Alt+F 本地搜索  Ctrl+Alt+A 截图  Ctrl+Alt+Q 屏幕录像  Ctrl+Alt+Space 速览桌面栅栏  空格 暂停  F9 退出";
    ShowHelpWindowAsync(msg, L"3A动态桌面 · 使用说明");
}

// ---------------------------------------------------------------- 关于（软件更新 / 官网 / 交流群）
// 托盘菜单 / 菜单栏「关于」点开：一个自绘的深色小窗（独立线程 + 自己的消息循环，
// 不占主渲染循环，壁纸照常动）。三块内容：
//   · 软件更新：当前版本 + 「检查更新」→ 后台探测官网 exe（Last-Modified 比本机 exe 新 = 有新版本）；
//     「立即下载」走 update.cpp：多线程 Range 分块下载 + 断点续传（.part / .part.state），
//     完成后「立即更新」→ 新 exe 的 --apply-update 等旧进程退出、覆盖、重启
//   · 官网：https://autoaiai.com/wallmotion/
//   · 交流群：GitHub Issues（问题反馈与功能建议）
static const wchar_t* kAppVersion  = L"1.4.9";
static const wchar_t* kWmSiteUrl   = L"https://autoaiai.com/wallmotion/";
static const wchar_t* kWmGroupUrl  = L"https://github.com/AutoAiAi/WallMotion/issues";
// 更新源：GitHub Releases 为主（latest/download 自动指向最新版本），官网作为备用镜像
#if defined(_M_ARM64) || defined(__aarch64__)
#define WM_UPDATE_EXE_NAME L"3A-WallMotion-arm64.exe"
#else
#define WM_UPDATE_EXE_NAME L"3A-WallMotion.exe"
#endif
static const wchar_t* kWmUpdateUrl    = L"https://github.com/AutoAiAi/WallMotion/releases/latest/download/" WM_UPDATE_EXE_NAME;
static const wchar_t* kWmUpdateMirror = L"https://autoaiai.com/wallmotion/" WM_UPDATE_EXE_NAME;
// 可选更新源（下载慢时可在「关于」里切换；选择会保存到配置）
struct AboutSource { const wchar_t* label; const wchar_t* url; };
static const AboutSource kAboutSources[] = {
    { L"GitHub 官方",      L"https://github.com/AutoAiAi/WallMotion/releases/latest/download/" WM_UPDATE_EXE_NAME },
    { L"GitHub 镜像 gh-proxy", L"https://gh-proxy.com/https://github.com/AutoAiAi/WallMotion/releases/latest/download/" WM_UPDATE_EXE_NAME },
    { L"GitHub 镜像 ghfast",   L"https://ghfast.top/https://github.com/AutoAiAi/WallMotion/releases/latest/download/" WM_UPDATE_EXE_NAME },
    { L"官网",             L"https://autoaiai.com/wallmotion/" WM_UPDATE_EXE_NAME },
};
static const int kAboutSourceCount = (int)(sizeof(kAboutSources) / sizeof(kAboutSources[0]));
static const wchar_t* kAboutClass   = L"WallMotionAboutWnd";
static const int      kAboutW = 480, kAboutH = 476;
#define WM_ABOUT_UPDATE (WM_APP + 91)
#define WM_ABOUT_DL     (WM_APP + 92)

struct AboutUi {
    HFONT fTitle = nullptr, fSub = nullptr, fSect = nullptr, fText = nullptr, fSmall = nullptr, fBtn = nullptr;
    HWND  hwnd = nullptr;
    int   hover = 0;      // 0 无 / 1 关闭 / 2 检查更新 / 3 立即下载(|取消|立即更新) / 4 访问官网 / 5 加入交流群
    int   press = 0;
    int   phase = 0;      // 0 初始 / 1 检查中 / 2 已是最新 / 3 发现新版本 / 4 检查失败
                          // 5 下载中 / 6 下载未完成(可继续) / 7 已下载待更新 / 8 下载失败
    std::wstring status;  // 状态行
    std::wstring localDate;  // 本机 exe 构建日期 2026-12-17
    int   source = 0;        // 当前更新源下标（kAboutSources）
    RECT  rcClose{}, rcCheck{}, rcDownload{}, rcSource{}, rcSite{}, rcGroup{}, rcHelp{};
    bool  tracking = false;
    volatile LONG dlPct = 0;       // 0..100
    volatile LONG dlCancel = 0;
    volatile LONG64 dlDone = 0, dlTotal = 0;
};
static AboutUi g_about;
static LONG s_aboutBusy = 0;
static volatile LONG s_dlRunning = 0;

struct AboutDlResult { bool ok; std::wstring text; int phase; };

static void AboutFillRect(HDC dc, int l, int t, int r, int b, COLORREF c)
{
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c);
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

static void AboutRoundButton(HDC dc, const RECT& r, const wchar_t* text, bool hover, bool press, HFONT font)
{
    // 白色主题：普通=白底灰边，悬停=淡灰底蓝边，按下=绿色填充
    const COLORREF kNormal = RGB(255, 255, 255), kHover = RGB(240, 244, 250), kPress = RGB(46, 164, 110);
    const COLORREF edge = press ? kPress : (hover ? RGB(94, 150, 240) : RGB(208, 214, 224));
    HBRUSH br = CreateSolidBrush(press ? kPress : (hover ? kHover : kNormal));
    HPEN   pen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);

    RECT tr = r;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, press ? RGB(255, 255, 255) : RGB(34, 40, 50));
    HGDIOBJ of = SelectObject(dc, font);
    DrawTextW(dc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
}

static bool AboutDlBtnVisible()
{
    // 有新版本(3) / 下载中(5) / 断点未完成(6) / 已下载待更新(7) / 下载失败(8)
    return g_about.phase == 3 || g_about.phase == 5 || g_about.phase == 6 ||
           g_about.phase == 7 || g_about.phase == 8;
}

static void AboutSaveSource()
{
    WritePrivateProfileStringW(L"Update", L"Source",
        std::to_wstring(g_about.source).c_str(), g.cfgPath.c_str());
}

static void AboutLoadSource()
{
    int idx = (int)GetPrivateProfileIntW(L"Update", L"Source", 0, g.cfgPath.c_str());
    if (idx < 0 || idx >= kAboutSourceCount) idx = 0;
    g_about.source = idx;
}

static int AboutHit(POINT p)
{
    if (PtInRect(&g_about.rcClose, p)) return 1;
    if (PtInRect(&g_about.rcCheck, p)) return 2;
    if (AboutDlBtnVisible() && PtInRect(&g_about.rcDownload, p)) return 3;
    if (PtInRect(&g_about.rcSite, p)) return 4;
    if (PtInRect(&g_about.rcGroup, p)) return 5;
    if (PtInRect(&g_about.rcHelp, p)) return 7;
    return 0;
}

static void AboutPaint(HWND hwnd, HDC dc0)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, kAboutW, kAboutH);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);

    AboutFillRect(mem, 0, 0, kAboutW, kAboutH, RGB(255, 255, 255));
    // 外框 1px
    {
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(212, 218, 228));
        HGDIOBJ op = SelectObject(mem, pen), ob = SelectObject(mem, GetStockObject(NULL_BRUSH));
        Rectangle(mem, 0, 0, kAboutW, kAboutH);
        SelectObject(mem, ob); SelectObject(mem, op);
        DeleteObject(pen);
    }
    SetBkMode(mem, TRANSPARENT);

    // 标题区
    RECT tr = { 24, 18, kAboutW - 24, 54 };
    SelectObject(mem, g_about.fTitle);
    SetTextColor(mem, RGB(24, 28, 36));
    DrawTextW(mem, Tr(L"3A动态桌面", L"3A Dynamic Desktop"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    std::wstring sub = L"WALLMOTION · v";
    sub += kAppVersion;
    sub += Tr(L" · 动态壁纸 + 桌面整理", L" · Dynamic Wallpaper + Desktop Organizer");
    tr = { 24, 56, kAboutW - 24, 78 };
    SelectObject(mem, g_about.fSub);
    SetTextColor(mem, RGB(110, 118, 132));
    DrawTextW(mem, sub.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    AboutFillRect(mem, 24, 88, kAboutW - 24, 89, RGB(230, 234, 241));

    const COLORREF kAccent = RGB(40, 158, 104);
    const COLORREF kText = RGB(34, 40, 50);
    const COLORREF kDim = RGB(120, 128, 142);

    // ---- 软件更新
    tr = { 24, 102, kAboutW - 24, 122 };
    SelectObject(mem, g_about.fSect);
    SetTextColor(mem, kAccent);
    DrawTextW(mem, Tr(L"软件更新", L"Software Update"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    std::wstring ver = Tr(L"当前版本  v", L"Current version  v");
    ver += kAppVersion;
    if (!g_about.localDate.empty()) { ver += Tr(L"  ·  构建于 ", L"  ·  Built "); ver += g_about.localDate; }
    tr = { 24, 126, kAboutW - 24, 146 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, ver.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    AboutRoundButton(mem, g_about.rcCheck, g_about.phase == 1 ? Tr(L"检查中…", L"Checking…") : Tr(L"检查更新", L"Check for Updates"),
                     g_about.hover == 2, g_about.press == 2, g_about.fBtn);
    if (AboutDlBtnVisible()) {
        const wchar_t* dlLabel = g_about.phase == 5 ? Tr(L"取消下载", L"Cancel Download") :
                                 g_about.phase == 6 ? Tr(L"继续下载", L"Resume Download") :
                                 g_about.phase == 7 ? Tr(L"立即更新", L"Update Now") :
                                 g_about.phase == 8 ? Tr(L"重新下载", L"Download Again") : Tr(L"立即下载", L"Download Now");
        AboutRoundButton(mem, g_about.rcDownload, dlLabel,
                         g_about.hover == 3, g_about.press == 3, g_about.fBtn);
    }

    if (!g_about.status.empty()) {
        const int ph = g_about.phase;
        tr = { 24, 194, kAboutW - 24, 214 };
        SelectObject(mem, g_about.fSmall);
        SetTextColor(mem, (ph == 3 || ph == 7) ? kAccent :
                          (ph == 4 || ph == 8) ? RGB(214, 72, 62) :
                          ph == 2 ? RGB(96, 132, 108) : RGB(190, 138, 30));
        DrawTextW(mem, g_about.status.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    if (g_about.phase >= 5) {
        // 下载进度条（phase 5 下载中 / 6 中断 / 7 完成 / 8 失败）
        RECT bar = { 24, 218, kAboutW - 24, 225 };
        AboutFillRect(mem, bar.left, bar.top, bar.right, bar.bottom, RGB(230, 234, 241));
        int pct = (int)InterlockedCompareExchange(&g_about.dlPct, 0, 0);
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        int w = (bar.right - bar.left) * pct / 100;
        if (w > 0) AboutFillRect(mem, bar.left, bar.top, bar.left + w, bar.bottom,
                                 g_about.phase == 8 ? RGB(214, 72, 62) : kAccent);
    }
    AboutFillRect(mem, 24, 236, kAboutW - 24, 237, RGB(230, 234, 241));

    // ---- 官网
    tr = { 24, 246, kAboutW - 24, 266 };
    SelectObject(mem, g_about.fSect);
    SetTextColor(mem, kAccent);
    DrawTextW(mem, Tr(L"官网", L"Website"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 270, kAboutW - 24, 290 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, kWmSiteUrl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    AboutRoundButton(mem, g_about.rcSite, Tr(L"访问官网", L"Visit Website"), g_about.hover == 4, g_about.press == 4, g_about.fBtn);

    AboutFillRect(mem, 24, 338, kAboutW - 24, 339, RGB(230, 234, 241));

    // ---- 交流群
    tr = { 24, 348, kAboutW - 24, 368 };
    SelectObject(mem, g_about.fSect);
    SetTextColor(mem, kAccent);
    DrawTextW(mem, Tr(L"交流群", L"Community"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 372, kAboutW - 24, 390 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, Tr(L"问题反馈与功能建议（GitHub Issues）", L"Feedback & feature requests (GitHub Issues)"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 390, kAboutW - 24, 406 };
    SelectObject(mem, g_about.fSmall);
    SetTextColor(mem, kDim);
    DrawTextW(mem, kWmGroupUrl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    AboutRoundButton(mem, g_about.rcGroup, Tr(L"加入交流群", L"Join Community"), g_about.hover == 5, g_about.press == 5, g_about.fBtn);
    AboutRoundButton(mem, g_about.rcHelp, Tr(L"使用说明", L"User Guide"), g_about.hover == 7, g_about.press == 7, g_about.fBtn);

    // ---- 关闭
    AboutRoundButton(mem, g_about.rcClose, Tr(L"关闭", L"Close"), g_about.hover == 1, g_about.press == 1, g_about.fBtn);

    // ---- 开源协议（AGPLv3 要求的版权/许可/无担保提示）
    tr = { 24, 448, kAboutW - 24, 469 };
    SelectObject(mem, g_about.fSmall);
    SetTextColor(mem, kDim);
    DrawTextW(mem, Tr(L"开源协议：GNU AGPLv3 · 按原样提供、不附带任何担保 · 详见 LICENSE", L"License: GNU AGPLv3 · Provided as-is without warranty · See LICENSE"),
              -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(dc, 0, 0, kAboutW, kAboutH, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

struct AboutUpdateResult { int phase; std::wstring text; };

// 版本号比较：1.0.1 vs 1.0.2 → -1 / 0 / 1（"v" 前缀忽略）
static int AboutCompareVer(const std::wstring& a, const std::wstring& b)
{
    const wchar_t* pa = a.c_str(); const wchar_t* pb = b.c_str();
    if (*pa == L'v' || *pa == L'V') ++pa;
    if (*pb == L'v' || *pb == L'V') ++pb;
    for (int i = 0; i < 4; ++i) {
        long va = wcstol(pa, (wchar_t**)&pa, 10);
        long vb = wcstol(pb, (wchar_t**)&pb, 10);
        if (va != vb) return va < vb ? -1 : 1;
        if (*pa == L'.') ++pa;
        if (*pb == L'.') ++pb;
    }
    return 0;
}

static DWORD WINAPI AboutUpdateThread(LPVOID param)
{
    HWND hwnd = (HWND)param;
    int phase = 4;
    std::wstring text = Tr(L"检查更新失败，请检查网络后重试", L"Update check failed. Check your network and try again.");

    wmupd::RemoteInfo info;
    {
        const int start = 0;   // 自动选择更新源
        for (int k = 0; k < kAboutSourceCount; ++k) {
            const int i = (start + k) % kAboutSourceCount;
            wmupd::RemoteInfo r = wmupd::CheckRemote(kAboutSources[i].url);
            if (r.ok && !r.remoteTag.empty()) { info = r; break; }   // 能拿到版本标签的最优先
            if (r.ok && !info.ok) info = r;
        }
    }
    if (info.ok) {
        // GitHub 源能拿到明确的版本标签：直接比较版本号（不依赖文件时间）；
        // 镜像源没有标签时退回 Last-Modified 比较。
        bool newer = info.newer;
        if (!info.remoteTag.empty()) newer = (AboutCompareVer(info.remoteTag, kAppVersion) > 0);
        if (newer) {
            phase = 3;
            wchar_t buf[160] = {};
            if (!info.remoteTag.empty()) {
                std::wstring tag = info.remoteTag;
                if (!tag.empty() && (tag[0] == L'v' || tag[0] == L'V')) tag.erase(0, 1);
                if (UiIsEN()) swprintf(buf, 160, L"New version v%ls available (%.1f MB)", tag.c_str(), info.total / 1048576.0); else swprintf(buf, 160, L"发现新版本 v%ls（%.1f MB）", tag.c_str(), info.total / 1048576.0);
            } else {
                if (UiIsEN()) swprintf(buf, 160, L"New version available (updated %04d-%02d-%02d, %.1f MB)",
                         info.remoteTime.wYear, info.remoteTime.wMonth, info.remoteTime.wDay,
                         info.total / 1048576.0);
            }
            text = buf;
        } else {
            phase = 2;
            text = Tr(L"已是最新版本", L"You are on the latest version");
            wchar_t buf[160] = {};
            if (UiIsEN()) swprintf(buf, 160, L"You are on the latest version (v%ls)", kAppVersion); else swprintf(buf, 160, L"已是最新版本（当前 v%ls）", kAppVersion);
            if (!info.remoteTag.empty() || info.remoteTime.wYear >= 2000) text = buf;
        }
    }
    if (IsWindow(hwnd)) {
        AboutUpdateResult* r = new AboutUpdateResult{ phase, text };
        if (!PostMessageW(hwnd, WM_ABOUT_UPDATE, 0, (LPARAM)r)) delete r;
    }
    return 0;
}

static std::wstring AboutFmtSize(long long b)
{
    wchar_t buf[64] = {};
    if (b >= 1048576) swprintf(buf, 64, L"%.2f MB", b / 1048576.0);
    else if (b >= 1024) swprintf(buf, 64, L"%.0f KB", b / 1024.0);
    else swprintf(buf, 64, L"%lld B", b);
    return buf;
}

// 后台线程：多线程分块下载 + 断点续传（update.cpp）到 %LOCALAPPDATA%\3A Wall Motion\updates
static DWORD WINAPI AboutDownloadThread(LPVOID param)
{
    HWND hwnd = (HWND)param;
    std::wstring err;
    const std::wstring path = wmupd::NewExePath();
    bool ok = false;
    const int start = 0;   // 自动选择更新源
    // 从自动选出的更新源开始；每个源遇到卡顿自动断点续传最多 4 轮，失败后自动换下一个源
    for (int si = 0; si < kAboutSourceCount && !ok && !g_about.dlCancel; ++si) {
        const int idx = (start + si) % kAboutSourceCount;
        const std::wstring url = kAboutSources[idx].url;
        if (si > 0) {
            wchar_t sbuf[160] = {};
            if (UiIsEN()) swprintf(sbuf, 160, L"Download failed, switching source: %ls", kAboutSources[idx].label); else swprintf(sbuf, 160, L"当前源下载失败，正在切换：%ls", kAboutSources[idx].label);
            g_about.status = sbuf;
            if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
            LogA("about: switch download source");
            Sleep(300);
        }
        for (int attempt = 0; attempt < 4 && !g_about.dlCancel; ++attempt) {
            if (attempt > 0) {
                g_about.status = Tr(L"下载连接卡住，正在自动续传…", L"Download stalled, resuming automatically…");
                if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
                LogA("about: auto resume download");
                Sleep(400);
            }
            err.clear();
            ok = wmupd::Download(url, path, &g_about.dlPct, &g_about.dlDone, &g_about.dlTotal,
                                 &g_about.dlCancel, &err, 8);
            if (ok || g_about.dlCancel) break;
            if (err.find(L"中断") == std::wstring::npos) break;   // 不是卡顿型中断就不再空转重试
        }
    }
    InterlockedExchange(&s_dlRunning, 0);
    if (IsWindow(hwnd)) {
        AboutDlResult* r = new AboutDlResult{ ok, err, 0 };
        if (!PostMessageW(hwnd, WM_ABOUT_DL, 0, (LPARAM)r)) delete r;
    }
    return 0;
}

static void AboutStartDownload(HWND hwnd)
{
    if (InterlockedExchange(&s_dlRunning, 1) != 0) return;
    InterlockedExchange(&g_about.dlCancel, 0);
    g_about.phase = 5;
    {
        // 已有 .part 有多少就显示多少
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        long long existing = 0;
        std::wstring part = wmupd::NewExePath() + L".part";
        if (GetFileAttributesExW(part.c_str(), GetFileExInfoStandard, &fad))
            existing = ((long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
        InterlockedExchange64(&g_about.dlDone, existing);
        if (existing > 0 && g_about.dlTotal > 0) {
            LONG p = (LONG)(existing * 100 / (long long)g_about.dlTotal);
            if (p > 99) p = 99;
            InterlockedExchange(&g_about.dlPct, p);
        } else {
            InterlockedExchange(&g_about.dlPct, 0);
        }
    }
    g_about.status = Tr(L"正在连接更新服务器…", L"Connecting to update server…");
    InvalidateRect(hwnd, nullptr, FALSE);
    HANDLE th = CreateThread(nullptr, 0, AboutDownloadThread, hwnd, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        InterlockedExchange(&s_dlRunning, 0);
        g_about.phase = 8;
        g_about.status = Tr(L"无法启动下载线程", L"Could not start download thread");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void AboutLaunchApply(HWND hwnd)
{
    const std::wstring newExe = wmupd::NewExePath();
    if (GetFileAttributesW(newExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        g_about.phase = 3;
        g_about.status = Tr(L"更新文件不存在，请重新下载", L"Update file not found, please download again");
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }
    wchar_t oldExe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, oldExe, MAX_PATH);
    wchar_t cmd[1200] = {};
    swprintf(cmd, 1200, L"\"%ls\" --apply-update \"%ls\" %lu",
             newExe.c_str(), oldExe, (unsigned long)GetCurrentProcessId());
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(newExe.c_str(), cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        // 旧进程退出，新 exe 会等我们结束再覆盖并重启。
        // 注意：这里跑在「关于」窗口自己的线程里，PostQuitMessage(0) 只会结束这个线程，
        // 主程序（旧 exe）还活着 → 更新器等 60 秒等不到旧进程退出、覆盖旧 exe 失败 →
        // 表现就是「更新完点立即更新，软件没有重启」。所以要：
        //   1) 关掉关于窗口；2) 给主线程投 WM_QUIT 让主循环 break；3) 置 g.running=false 双保险。
        LogA("about: apply launcher started, exiting old version");
        if (IsWindow(hwnd)) DestroyWindow(hwnd);
        g.running = false;
        if (g_mainTid) PostThreadMessageW(g_mainTid, WM_QUIT, 0, 0);   // 立刻把主循环从等待里叫醒
    } else {
        g_about.status = Tr(L"启动更新程序失败，请右键以管理员身份运行后重试", L"Failed to launch updater. Run as administrator and try again.");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void AboutClick(HWND hwnd, int id)
{
    switch (id) {
    case 1: DestroyWindow(hwnd); break;
    case 2:
        if (g_about.phase == 1 || g_about.phase == 5) break;
        g_about.phase = 1;
        g_about.status = Tr(L"正在检查更新…", L"Checking for updates…");
        InvalidateRect(hwnd, nullptr, FALSE);
        {
            HANDLE th = CreateThread(nullptr, 0, AboutUpdateThread, hwnd, 0, nullptr);
            if (th) CloseHandle(th);
            else { g_about.phase = 4; g_about.status = Tr(L"检查更新失败，请稍后重试", L"Update check failed, please try again later"); }
        }
        break;
    case 3:
        if (g_about.phase == 5) { InterlockedExchange(&g_about.dlCancel, 1); g_about.status = Tr(L"正在取消…", L"Cancelling…"); InvalidateRect(hwnd, nullptr, FALSE); }
        else if (g_about.phase == 7) AboutLaunchApply(hwnd);
        else if (g_about.phase == 3 || g_about.phase == 6 || g_about.phase == 8) AboutStartDownload(hwnd);
        break;
    case 4: ShellExecuteW(nullptr, L"open", kWmSiteUrl, nullptr, nullptr, SW_SHOWNORMAL); break;
    case 5: ShellExecuteW(nullptr, L"open", kWmGroupUrl, nullptr, nullptr, SW_SHOWNORMAL); break;
    case 7: ShowHelpBox(); break;
    case 6:
        if (g_about.phase == 5) break;      // 下载中不切换
        g_about.source = (g_about.source + 1) % kAboutSourceCount;
        AboutSaveSource();
        g_about.phase = 0;
        {
            std::wstring s = Tr(L"已切换更新源：", L"Update source switched: ");
            s += kAboutSources[g_about.source].label;
            s += Tr(L"，请点击「检查更新」", L". Click \"Check for Updates\" to continue.");
            g_about.status = s;
        }
        LogA("about: update source switched");
        InvalidateRect(hwnd, nullptr, FALSE);
        break;
    }
}

static LRESULT CALLBACK AboutWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        LogA("about: WM_CREATE");
        g_about.hwnd = hwnd;
        g_about.hover = g_about.press = 0;
        g_about.phase = 0;
        g_about.status.clear();
        g_about.localDate.clear();
        g_about.tracking = false;
        InterlockedExchange(&g_about.dlPct, 0);
        InterlockedExchange64(&g_about.dlDone, 0);
        InterlockedExchange64(&g_about.dlTotal, 0);
        InterlockedExchange(&g_about.dlCancel, 0);
        g_about.fTitle = CreateFontW(-26, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_about.fSub   = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_about.fSect  = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_about.fText  = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_about.fSmall = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_about.fBtn   = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");

        g_about.rcCheck    = { 24, 152, 24 + 104, 152 + 30 };
        g_about.rcDownload = { 138, 152, 138 + 96, 152 + 30 };
        g_about.rcSite     = { 24, 296, 24 + 104, 296 + 30 };
        g_about.rcGroup    = { 24, 414, 24 + 104, 414 + 30 };
        g_about.rcHelp     = { 140, 414, 140 + 96, 414 + 30 };
        g_about.rcClose    = { kAboutW - 24 - 88, 414, kAboutW - 24, 444 };

        // 本机 exe 构建日期
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW(exe, GetFileExInfoStandard, &fad)) {
            FILETIME loc = fad.ftLastWriteTime;
            FILETIME lt = {};
            FileTimeToLocalFileTime(&loc, &lt);
            SYSTEMTIME st = {};
            FileTimeToSystemTime(&lt, &st);
            wchar_t buf[32] = {};
            swprintf(buf, 32, L"%04d-%02d-%02d", st.wYear, st.wMonth, st.wDay);
            g_about.localDate = buf;
        }

        HRGN rgn = CreateRoundRectRgn(0, 0, kAboutW + 1, kAboutH + 1, 16, 16);
        SetWindowRgn(hwnd, rgn, TRUE);
        SetTimer(hwnd, 1, 120, nullptr);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1 && g_about.phase == 5) {
            const long long d = InterlockedCompareExchange64(&g_about.dlDone, 0, 0);
            const long long t = InterlockedCompareExchange64(&g_about.dlTotal, 0, 0);
            const int pct = (int)InterlockedCompareExchange(&g_about.dlPct, 0, 0);
            wchar_t buf[160] = {};
            if (t > 0)
                if (UiIsEN()) swprintf(buf, 160, L"Downloading %d%%  %ls / %ls", pct, AboutFmtSize(d).c_str(), AboutFmtSize(t).c_str()); else swprintf(buf, 160, L"正在下载 %d%%  %ls / %ls", pct, AboutFmtSize(d).c_str(), AboutFmtSize(t).c_str());
            else
                swprintf(buf, 160, UiIsEN() ? L"Connecting to update server…" : L"正在连接更新服务器…");
            std::wstring ns = buf;
            if (ns != g_about.status) { g_about.status = ns; }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_PAINT:
        AboutPaint(hwnd, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (!g_about.tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_about.tracking = true;
        }
        int h = AboutHit(p);
        if (h != g_about.hover) { g_about.hover = h; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_about.tracking = false;
        if (g_about.hover) { g_about.hover = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_about.press = AboutHit(p);
        if (g_about.press) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        int id = AboutHit(p);
        int pressed = g_about.press;
        g_about.press = 0;
        if (id && id == pressed) AboutClick(hwnd, id);
        else InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR: {
        POINT p = {};
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        if (AboutHit(p)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    }
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        if (p.y < 88) return HTCAPTION;   // 顶部标题区可拖动
        return HTCLIENT;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        break;
    case WM_CLOSE:
        LogA("about: WM_CLOSE");
        DestroyWindow(hwnd);
        return 0;
    case WM_ABOUT_UPDATE: {
        AboutUpdateResult* r = (AboutUpdateResult*)lp;
        if (r) {
            g_about.phase = r->phase;
            g_about.status = r->text;
            delete r;
        }
        if (g_about.phase == 3) {
            // 上次下载中断/取消过：.part 与 .part.state 还在 → 直接可继续
            const std::wstring part = wmupd::NewExePath() + L".part";
            WIN32_FILE_ATTRIBUTE_DATA fad = {};
            if (GetFileAttributesExW(part.c_str(), GetFileExInfoStandard, &fad) && fad.nFileSizeLow > 0) {
                const long long existing = ((long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                if (existing > 0) {
                    g_about.phase = 6;
                    g_about.status += Tr(L"，检测到上次未下完的文件，可继续下载", L". An unfinished download was found — you can resume it.");
                }
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_ABOUT_DL: {
        AboutDlResult* r = (AboutDlResult*)lp;
        if (r) {
            if (r->ok) {
                g_about.phase = 7;
                InterlockedExchange(&g_about.dlPct, 100);
                g_about.status = Tr(L"新版本已下载完成，点「立即更新」自动重启升级", L"New version downloaded. Click \"Update Now\" to restart and upgrade.");
            } else {
                const bool canceled = (r->text == L"已取消" || r->text == L"Cancelled");
                const long long d = InterlockedCompareExchange64(&g_about.dlDone, 0, 0);
                const long long t = InterlockedCompareExchange64(&g_about.dlTotal, 0, 0);
                if (t > 0 && d > 0 && d < t) {
                    g_about.phase = 6;
                    wchar_t buf[200] = {};
                    if (canceled) {
                        if (UiIsEN()) swprintf(buf, 200, L"Download paused (%d%% done). Click \"Resume Download\" to continue.", (int)(d * 100 / t));
                        else swprintf(buf, 200, L"已暂停下载（已完成 %d%%），点「继续下载」从断点续传", (int)(d * 100 / t));
                    } else {
                        if (UiIsEN()) swprintf(buf, 200, L"Download interrupted (%d%% done). Click \"Resume Download\" to continue.", (int)(d * 100 / t));
                        else swprintf(buf, 200, L"下载中断（已完成 %d%%），点「继续下载」从断点续传", (int)(d * 100 / t));
                    }
                    g_about.status = buf;
                } else {
                    g_about.phase = 8;
                    g_about.status = r->text.empty() ? Tr(L"下载失败，请稍后重试", L"Download failed, please try again later") : r->text;
                }
            }
            delete r;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_DESTROY: {
        LogA("about: WM_DESTROY");
        KillTimer(hwnd, 1);
        InterlockedExchange(&g_about.dlCancel, 1);
        if (g_about.fTitle) DeleteObject(g_about.fTitle);
        if (g_about.fSub)   DeleteObject(g_about.fSub);
        if (g_about.fSect)  DeleteObject(g_about.fSect);
        if (g_about.fText)  DeleteObject(g_about.fText);
        if (g_about.fSmall) DeleteObject(g_about.fSmall);
        if (g_about.fBtn)   DeleteObject(g_about.fBtn);
        g_about.fTitle = g_about.fSub = g_about.fSect = g_about.fText = g_about.fSmall = g_about.fBtn = nullptr;
        g_about.hwnd = nullptr;
        InterlockedExchange(&s_aboutBusy, 0);
        PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI AboutThreadProc(LPVOID)
{
    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = AboutWndProc;
    wc.hInstance     = g.inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kAboutClass;
    RegisterClassExW(&wc);

    POINT pt = {};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - kAboutW) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - kAboutH) / 2;

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, kAboutClass, Tr(L"关于 3A动态桌面", L"About 3A Dynamic Desktop"),
                             WS_POPUP, x, y, kAboutW, kAboutH, nullptr, nullptr, g.inst, nullptr);
    if (!h) {
        char b[96] = {};
        snprintf(b, sizeof(b), "about: CreateWindowExW failed err=%lu", (unsigned long)GetLastError());
        LogA(b);
        InterlockedExchange(&s_aboutBusy, 0);
        return 0;
    }
    LogA("about: window created");
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(h);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

static void ShowAboutWindow()
{
    HWND ex = FindWindowW(kAboutClass, nullptr);
    if (ex) { SetForegroundWindow(ex); return; }
    if (InterlockedCompareExchange(&s_aboutBusy, 1, 0) != 0) return;
    HANDLE th = CreateThread(nullptr, 0, AboutThreadProc, nullptr, 0, nullptr);
    LogA(th ? "about: thread created" : "about: CreateThread failed");
    if (th) CloseHandle(th);
    else InterlockedExchange(&s_aboutBusy, 0);
}

// ---------------------------------------------------------------- 自动升级桌面提示
// 启动约 4 秒后后台检测新版本（不打扰、不弹窗）；发现新版本 → 桌面右下角浮出提示卡片。
// 用户点击卡片 → 后台断点续传下载新 exe（卡片显示进度）→ 下载完成自动启动新 exe 的
// --apply-update：旧版退出 → 新版覆盖旧 exe → 重新打开新版。
// 右上角 × 可忽略此版本（记到 wallpaper.ini [Update] SkipTag，下次不再提示同一版本）。
static const UINT WM_UPDTOAST_FOUND = WM_APP + 83;
struct UpdateToastMsg { std::wstring title, skipKey; };

struct UpdateToastUi {
    HWND hwnd = nullptr;
    int  phase = 0;          // 0 隐藏 / 1 发现新版（点击更新） / 2 下载中 / 3 下载失败（可重试） / 4 正在安装
    int  hover = 0;          // 0 无 / 1 卡片 / 2 关闭
    int  pct = 0;
    std::wstring title, skipKey;
    HFONT fTitle = nullptr, fText = nullptr, fSub = nullptr, fBtn = nullptr;
    RECT rcClose = {}, rcBtn = {};
};
static UpdateToastUi s_ut;
static const int kUtW = 420, kUtH = 110;
static volatile LONG  s_utDlRunning = 0, s_utDlCancel = 0, s_utDlPct = 0, s_utDlDoneFlag = 0;
static volatile LONG64 s_utDlDone = 0, s_utDlTotal = 0;
static volatile LONG  s_utCheckBusy = 0;
static DWORD s_utNextCheck = 0;

static void UpdateToastFillRound(HDC dc, int x0, int y0, int x1, int y1, int r, COLORREF color)
{
    HBRUSH b = CreateSolidBrush(color);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, x0, y0, x1, y1, r, r);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(b);
}

static void UpdateToastOutlineRound(HDC dc, int x0, int y0, int x1, int y1, int r, COLORREF color)
{
    HPEN pen = CreatePen(PS_SOLID, 1, color);
    HGDIOBJ op = SelectObject(dc, pen);
    HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, x0, y0, x1, y1, r, r);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}

static void UpdateToastPaint(HWND hwnd, HDC dc)
{
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) return;
    const bool clickable = (s_ut.phase == 1 || s_ut.phase == 3);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    // 深色卡片底（悬停可点状态略提亮）
    HBRUSH bg = CreateSolidBrush((s_ut.hover == 1 && clickable) ? RGB(28, 33, 46) : RGB(23, 26, 36));
    FillRect(mem, &rc, bg);
    DeleteObject(bg);
    UpdateToastOutlineRound(mem, 0, 0, W, H, 18,
                            (s_ut.hover == 1 && clickable) ? RGB(74, 140, 235) : RGB(58, 66, 86));
    // 左侧强调竖条
    UpdateToastFillRound(mem, 14, 18, 19, H - 18, 5,
                         s_ut.phase == 3 ? RGB(235, 110, 95) : RGB(64, 150, 255));

    // 标题
    SelectObject(mem, s_ut.fTitle);
    SetTextColor(mem, RGB(245, 247, 252));
    RECT tr = { 34, 12, W - 42, 40 };
    DrawTextW(mem, s_ut.title.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 副标题 / 进度
    std::wstring sub;
    if (s_ut.phase == 1)      sub = Tr(L"点击自动下载并安装 · 退出旧版后打开新版", L"Click to download and install · Opens after the old version exits");
    else if (s_ut.phase == 2) { wchar_t b[64] = {}; if (UiIsEN()) swprintf(b, 64, L"Downloading new version… %d%%", s_ut.pct); else swprintf(b, 64, L"正在下载新版本… %d%%", s_ut.pct); sub = b; }
    else if (s_ut.phase == 3) sub = Tr(L"更新下载失败，点击重试", L"Download failed. Click to retry.");
    else if (s_ut.phase == 4) sub = Tr(L"正在退出旧版并安装新版，马上重新打开…", L"Exiting old version and installing new version…");
    SelectObject(mem, s_ut.fSub);
    SetTextColor(mem, s_ut.phase == 3 ? RGB(255, 150, 140) : RGB(168, 178, 198));
    RECT sr = { 34, 40, (s_ut.phase == 4) ? W - 14 : W - 122, 66 };
    DrawTextW(mem, sub.c_str(), -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 进度条
    if (s_ut.phase == 2) {
        const int bx0 = 34, bx1 = W - 34, by0 = 84, by1 = 90;
        UpdateToastFillRound(mem, bx0, by0, bx1, by1, 6, RGB(46, 52, 68));
        int p = s_ut.pct;
        if (p < 0) p = 0;
        if (p > 100) p = 100;
        if (p > 0) {
            int fx1 = bx0 + (bx1 - bx0) * p / 100;
            if (fx1 < bx0 + 6) fx1 = bx0 + 6;
            UpdateToastFillRound(mem, bx0, by0, fx1, by1, 6, RGB(64, 150, 255));
        }
    }

    // 右侧按钮
    if (s_ut.phase != 4) {
        const bool bHot = (s_ut.hover == 1 && clickable);
        UpdateToastFillRound(mem, s_ut.rcBtn.left, s_ut.rcBtn.top, s_ut.rcBtn.right, s_ut.rcBtn.bottom, 17,
                             clickable ? (bHot ? RGB(92, 166, 255) : RGB(64, 145, 245)) : RGB(48, 54, 70));
        const wchar_t* label = s_ut.phase == 1 ? Tr(L"立即更新", L"Update Now") : (s_ut.phase == 2 ? Tr(L"下载中", L"Downloading") : Tr(L"重试", L"Retry"));
        SelectObject(mem, s_ut.fBtn);
        SetTextColor(mem, clickable ? RGB(255, 255, 255) : RGB(188, 196, 214));
        RECT br = s_ut.rcBtn;
        DrawTextW(mem, label, -1, &br, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 关闭 ×
    if (s_ut.hover == 2) UpdateToastFillRound(mem, s_ut.rcClose.left - 2, s_ut.rcClose.top - 1, s_ut.rcClose.right + 2, s_ut.rcClose.bottom + 1, 12, RGB(46, 53, 72));
    SelectObject(mem, s_ut.fText);
    SetTextColor(mem, s_ut.hover == 2 ? RGB(255, 255, 255) : RGB(148, 158, 178));
    DrawTextW(mem, L"×", -1, &s_ut.rcClose, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static bool UpdateToastLaunchApply()
{
    const std::wstring newExe = wmupd::NewExePath();
    if (GetFileAttributesW(newExe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    wchar_t oldExe[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, oldExe, MAX_PATH);
    wchar_t cmd[1200] = {};
    swprintf(cmd, 1200, L"\"%ls\" --apply-update \"%ls\" %lu",
             newExe.c_str(), oldExe, (unsigned long)GetCurrentProcessId());
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(newExe.c_str(), cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        LogA("auto-update: apply launcher started, exiting old version");
        return true;
    }
    LogA("auto-update: apply launcher FAILED");
    return false;
}

static DWORD WINAPI UpdateToastDlThread(LPVOID)
{
    std::wstring err;
    const std::wstring path = wmupd::NewExePath();
    bool ok = false;
    for (int si = 0; si < kAboutSourceCount && !ok && !s_utDlCancel; ++si) {
        const std::wstring url = kAboutSources[(si) % kAboutSourceCount].url;
        for (int attempt = 0; attempt < 4 && !s_utDlCancel; ++attempt) {
            if (attempt > 0) { Sleep(400); LogA("auto-update: resume download"); }
            err.clear();
            ok = wmupd::Download(url, path, &s_utDlPct, &s_utDlDone, &s_utDlTotal,
                                 &s_utDlCancel, &err, 8);
            if (ok || s_utDlCancel) break;
            if (err.find(L"中断") == std::wstring::npos) break;
        }
    }
    InterlockedExchange(&s_utDlDoneFlag, ok ? 1 : -1);
    InterlockedExchange(&s_utDlRunning, 0);
    if (IsWindow(s_ut.hwnd)) PostMessageW(s_ut.hwnd, WM_APP + 96, 0, 0);
    return 0;
}

static void UpdateToastStartDownload(HWND hwnd)
{
    if (s_ut.phase == 2 || s_ut.phase == 4) return;
    const std::wstring newExe = wmupd::NewExePath();
    const DWORD attr = GetFileAttributesW(newExe.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        // 旧的下载缓存不能直接拿来安装：可能是上个版本的 exe（上次更新留下的），
        // 也可能是上次下载到一半的坏文件——直接安装会导致"更新完还是旧版"甚至启动失败。
        // 删掉重新下载；断点续传进度在 .part/.part.state 里，不受影响。
        DeleteFileW(newExe.c_str());
    }
    if (InterlockedExchange(&s_utDlRunning, 1) != 0) return;
    InterlockedExchange(&s_utDlCancel, 0);
    InterlockedExchange(&s_utDlPct, 0);
    InterlockedExchange(&s_utDlDoneFlag, 0);
    s_utDlDone = 0;
    s_utDlTotal = 0;
    s_ut.phase = 2;
    s_ut.pct = 0;
    LogA("auto-update: user clicked, downloading new version");
    InvalidateRect(hwnd, nullptr, FALSE);
    HANDLE th = CreateThread(nullptr, 0, UpdateToastDlThread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        InterlockedExchange(&s_utDlRunning, 0);
        s_ut.phase = 3;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void UpdateToastDismiss(HWND hwnd)
{
    if (!s_ut.skipKey.empty() && !g.cfgPath.empty())
        WritePrivateProfileStringW(L"Update", L"SkipTag", s_ut.skipKey.c_str(), g.cfgPath.c_str());
    if (s_ut.phase == 2) InterlockedExchange(&s_utDlCancel, 1);
    s_ut.phase = 0;
    LogA("auto-update: prompt dismissed (skip this version)");
    if (IsWindow(hwnd)) DestroyWindow(hwnd);
}

static LRESULT CALLBACK UpdateToastProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT psPaint;
        HDC dc = BeginPaint(hwnd, &psPaint);
        UpdateToastPaint(hwnd, dc);
        EndPaint(hwnd, &psPaint);
        return 0;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const int hv = PtInRect(&s_ut.rcClose, p) ? 2 : 1;
        if (hv != s_ut.hover) { s_ut.hover = hv; InvalidateRect(hwnd, nullptr, FALSE); }
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (s_ut.hover) { s_ut.hover = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (PtInRect(&s_ut.rcClose, p)) { UpdateToastDismiss(hwnd); return 0; }
        if (s_ut.phase == 1 || s_ut.phase == 3) UpdateToastStartDownload(hwnd);
        return 0;
    }
    case WM_APP + 96:      // 下载线程完成/失败
        if (s_ut.phase == 2) {
            const LONG done = InterlockedExchange(&s_utDlDoneFlag, 0);
            if (done > 0) {
                LogA("auto-update: download complete, applying new version");
                s_ut.phase = 4;
                InvalidateRect(hwnd, nullptr, FALSE);
                if (UpdateToastLaunchApply()) { g.running = false; return 0; }
                s_ut.phase = 3;
            } else if (done < 0) {
                LogA("auto-update: download failed");
                s_ut.phase = 3;
            }
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_DESTROY:
        if (s_ut.fTitle) DeleteObject(s_ut.fTitle);
        if (s_ut.fText)  DeleteObject(s_ut.fText);
        if (s_ut.fSub)   DeleteObject(s_ut.fSub);
        if (s_ut.fBtn)   DeleteObject(s_ut.fBtn);
        s_ut.fTitle = s_ut.fText = s_ut.fSub = s_ut.fBtn = nullptr;
        s_ut.hwnd = nullptr;
        s_ut.hover = 0;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void ShowUpdateToast(const std::wstring& title, const std::wstring& skipKey)
{
    if (g.cfgPath.empty()) return;
    wchar_t skip[128] = {};
    GetPrivateProfileStringW(L"Update", L"SkipTag", L"", skip, 128, g.cfgPath.c_str());
    if (!skipKey.empty() && skipKey == skip) {
        LogA("auto-update: newer version already skipped by user");
        return;
    }
    if (!IsWindow(s_ut.hwnd)) {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = UpdateToastProc;
        wc.hInstance     = g.inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"WallMotionUpdateToast";
        RegisterClassExW(&wc);
        RECT wa = {};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int x = wa.right - kUtW - 18, y = wa.bottom - kUtH - 18;
        s_ut.hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                    L"WallMotionUpdateToast", Tr(L"发现新版本", L"Update Available"), WS_POPUP,
                                    x, y, kUtW, kUtH, nullptr, nullptr, g.inst, nullptr);
        if (!s_ut.hwnd) { LogA("auto-update: toast window create FAILED"); return; }
        HRGN rgn = CreateRoundRectRgn(0, 0, kUtW + 1, kUtH + 1, 18, 18);
        if (rgn) SetWindowRgn(s_ut.hwnd, rgn, TRUE);
        if (!s_ut.fTitle) s_ut.fTitle = CreateFontW(-18, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        if (!s_ut.fText)  s_ut.fText  = CreateFontW(-18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        if (!s_ut.fSub)   s_ut.fSub   = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        if (!s_ut.fBtn)   s_ut.fBtn   = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        ShowWindow(s_ut.hwnd, SW_SHOWNOACTIVATE);
    }
    s_ut.rcClose = { kUtW - 32, 8, kUtW - 6, 34 };
    s_ut.rcBtn   = { kUtW - 110, 38, kUtW - 24, 72 };
    s_ut.phase   = 1;
    s_ut.pct     = 0;
    s_ut.hover   = 0;
    s_ut.title   = title;
    s_ut.skipKey = skipKey;
    SetWindowPos(s_ut.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(s_ut.hwnd, nullptr, FALSE);
    LogA("auto-update: prompt shown on desktop");
}

static DWORD WINAPI UpdateToastCheckThread(LPVOID)
{
    wmupd::RemoteInfo info;
    for (int k = 0; k < kAboutSourceCount; ++k) {
        wmupd::RemoteInfo r = wmupd::CheckRemote(kAboutSources[k].url);
        if (r.ok && !r.remoteTag.empty()) { info = r; break; }
        if (r.ok && !info.ok) info = r;
    }
    bool newer = false;
    std::wstring title, skip;
    if (info.ok) {
        if (!info.remoteTag.empty()) {
            const std::wstring fullTag = info.remoteTag;
            std::wstring tag = fullTag;
            if (!tag.empty() && (tag[0] == L'v' || tag[0] == L'V')) tag.erase(0, 1);
            newer = (AboutCompareVer(fullTag, kAppVersion) > 0);
            if (newer) { title = Tr(L"发现新版本 v", L"New version v") + tag; skip = tag; }
        } else if (info.newer) {
            newer = true;
            wchar_t b[64] = {};
            swprintf(b, 64, L"%04d-%02d-%02d", info.remoteTime.wYear, info.remoteTime.wMonth, info.remoteTime.wDay);
            title = UiIsEN() ? (std::wstring(L"New version (") + b + L")") : (std::wstring(L"发现新版本（") + b + L"）");
            skip = b;
        }
    }
    if (newer) {
        LogA("auto-update: newer version detected");
        auto* m = new UpdateToastMsg{ title, skip };
        if (!PostMessageW(g.trayHost, WM_UPDTOAST_FOUND, 0, (LPARAM)m)) delete m;
        s_utNextCheck = GetTickCount() + 6u * 3600u * 1000u;
    } else {
        if (info.ok) LogA("auto-update: check ok, already latest");
        s_utNextCheck = GetTickCount() + (info.ok ? 6u * 3600u * 1000u : 3600u * 1000u);
    }
    InterlockedExchange(&s_utCheckBusy, 0);
    return 0;
}

static void UpdateToastTick()
{
    // 挂在主循环里（不依赖 Frame 渲染）：桌面被全屏窗口盖住进入 idle 时也能检测/提示
    static DWORD s_start = 0;
    const DWORD now = GetTickCount();
    if (!s_start) s_start = now;
    if ((DWORD)(now - s_start) < 4000u) return;      // 启动约 4 秒后再后台检测，避免拖慢首屏
    // 提示卡片显示期间周期重新置顶：桌面宠物等别的置顶窗口（WS_EX_TOPMOST）一后置顶就会压住
    // 卡片右侧的「立即更新」按钮（实测鲸鱼娘正好挡在按钮上），点了没反应。这里把卡片重新
    // SetWindowPos(HWND_TOPMOST) 抬回置顶带最上面。
    static DWORD s_lastTop = 0;
    if (s_ut.hwnd && s_ut.phase != 0 && IsWindowVisible(s_ut.hwnd) && (DWORD)(now - s_lastTop) >= 250) {
        s_lastTop = now;
        SetWindowPos(s_ut.hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    if (!s_utNextCheck) s_utNextCheck = now;
    if (!s_utCheckBusy && s_ut.phase != 2 && s_ut.phase != 4 && (LONG)(now - s_utNextCheck) >= 0) {
        if (InterlockedExchange(&s_utCheckBusy, 1) == 0) {
            HANDLE th = CreateThread(nullptr, 0, UpdateToastCheckThread, nullptr, 0, nullptr);
            if (th) CloseHandle(th);
            else InterlockedExchange(&s_utCheckBusy, 0);
        }
    }
}

static void SetDensity(float d)
{
    g.cfg.density = Clampf(d, 0.25f, 2.5f);
    for (Scene* s : g.scenes) s->SetDensity(g.cfg.density);
}

static void UpdateTrayTip()
{
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g.trayHost;
    nid.uID    = kTrayId;
    nid.uFlags = NIF_TIP;
    Scene* sc = CurrentScene();
    std::wstring tip = Tr(L"3A动态桌面 · ", L"3A Dynamic Desktop · ");
    if (g.sceneIndex == 3 && g_imageScene && g_imageScene->IsOpen() &&
        onlinephotos::IsOnlinePath(g_imageScene->File())) {
        const std::wstring t = onlinephotos::TitleFor(g_imageScene->File());
        tip += t.empty() ? Tr(L"在线美图", L"Online Photo") : (Tr(L"在线美图 · ", L"Online Photo · ") + t);
    } else {
        tip += sc ? wpgal::DynName(sc->Name()) : L"–";
    }
    swprintf(nid.szTip, 128, L"%ls", tip.c_str());
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// 自动壁纸：优先切换联网美图（必应每日壁纸，后台下载缓存）；
// 网络不可用且无缓存时，回退到内置程序化壁纸之间轮换。
static bool TrySwitchToOnlinePhoto()
{
    if (!g_imageScene) return false;
    std::wstring cur;
    if (g.sceneIndex == 3 && g_imageScene->IsOpen()) cur = g_imageScene->File();
    std::wstring next;
    if (!onlinephotos::NextReady(cur, next)) return false;
    if (!g_imageScene->Open(g.renderer, next)) return false;
    g.cfg.autoPhoto = WideToUtf8(next);
    ApplyScene(3);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    LogA("auto wallpaper next (online)");
    return true;
}

static void AutoNextProcedural()
{
    static const int kOrder[] = { 0, 1, 4, 5, 6, 7, 9, 10 };
    const int n = (int)(sizeof(kOrder) / sizeof(kOrder[0]));
    int cur = -1;
    for (int i = 0; i < n; ++i)
        if (kOrder[i] == g.sceneIndex) { cur = i; break; }
    const int total = (int)g.scenes.size();
    for (int step = 1; step <= n; ++step) {
        const int idx = kOrder[(cur + step + n) % n];
        if (idx >= total) continue;
        ApplyScene(idx);
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        LogA("auto wallpaper next (fallback)");
        return;
    }
}

static void ToggleAutoWallpaper()
{
    g.cfg.autoWallpaper = !g.cfg.autoWallpaper;
    g.autoWpTimer = 0.0f;
    g.autoOnlineWait = 0.0f;
    g.autoPending = false;
    if (g.cfg.autoWallpaper) onlinephotos::Prefetch();   // 提前后台拉取，下一轮就能换
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
}

// ---------------------------------------------------------------- 开机启动 / 右键菜单 / 看图王兜底
static bool IsAutoStartEnabled()
{
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD sz = sizeof(buf);
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                     L"3A WallMotion", RRF_RT_REG_SZ, nullptr, buf, &sz) != ERROR_SUCCESS)
        return false;
    return buf[0] != 0;
}

static void SetAutoStart(bool on)
{
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run",
                        0, nullptr, 0, KEY_SET_VALUE, nullptr, &hk, nullptr) != ERROR_SUCCESS)
        return;
    if (on) {
        wchar_t exe[MAX_PATH * 2] = {};
        GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
        const std::wstring cmd = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(hk, L"3A WallMotion", 0, REG_SZ, (const BYTE*)cmd.c_str(),
                       (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(hk, L"3A WallMotion");
    }
    RegCloseKey(hk);
}

// 桌面 / 文件夹空白处右键菜单里的「打开 3A 桌面整理」
// 保险箱文件关联：.wmlock 双击输入密码打开；文件/文件夹右键可「使用 3A 保险箱单独加密」
static void RegisterVaultFileAssoc()
{
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    const std::wstring exeW = exe;
    auto setVal = [](const wchar_t* sub, const wchar_t* name, const std::wstring& val) {
        HKEY h = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, sub, 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) == ERROR_SUCCESS) {
            RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(h);
        }
    };
    setVal(L"Software\\Classes\\.wmlock", nullptr, L"WallMotionLockFile");
    setVal(L"Software\\Classes\\WallMotionLockFile", nullptr, L"3A保险箱加密文件");
    setVal(L"Software\\Classes\\WallMotionLockFile\\DefaultIcon", nullptr, L"\"" + exeW + L"\",-3");
    setVal(L"Software\\Classes\\WallMotionLockFile\\shell\\open\\command", nullptr,
           L"\"" + exeW + L"\" --tool-vault --open-lock \"%1\"");
    const std::wstring encCmd = L"\"" + exeW + L"\" --tool-vault --encrypt-path \"%1\"";
    setVal(L"Software\\Classes\\*\\shell\\3AWallMotionSafeEncrypt", nullptr, L"使用 3A 保险箱单独加密");
    setVal(L"Software\\Classes\\*\\shell\\3AWallMotionSafeEncrypt\\command", nullptr, encCmd);
    setVal(L"Software\\Classes\\Directory\\shell\\3AWallMotionSafeEncrypt", nullptr, L"使用 3A 保险箱单独加密");
    setVal(L"Software\\Classes\\Directory\\shell\\3AWallMotionSafeEncrypt\\command", nullptr, encCmd);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

static void RegisterShellContextMenu()
{
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    static const wchar_t* kRoots[] = {
        L"Software\\Classes\\DesktopBackground\\shell\\3AWallMotion",
        L"Software\\Classes\\Directory\\Background\\shell\\3AWallMotion",
    };
    for (const wchar_t* root : kRoots) {
        HKEY hk = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, root, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hk, nullptr) != ERROR_SUCCESS)
            continue;
        const wchar_t* label = Tr(L"打开 3A动态桌面", L"Open 3A Dynamic Desktop");
        RegSetValueExW(hk, nullptr, 0, REG_SZ, (const BYTE*)label, (DWORD)((wcslen(label) + 1) * sizeof(wchar_t)));
        RegSetValueExW(hk, L"Icon", 0, REG_SZ, (const BYTE*)exe, (DWORD)((wcslen(exe) + 1) * sizeof(wchar_t)));
        HKEY hcmd = nullptr;
        if (RegCreateKeyExW(hk, L"command", 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hcmd, nullptr) == ERROR_SUCCESS) {
            const std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --open";
            RegSetValueExW(hcmd, nullptr, 0, REG_SZ, (const BYTE*)cmd.c_str(),
                           (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
            RegCloseKey(hcmd);
        }
        RegCloseKey(hk);
    }
}

// 图片打不开：弹出「全能看图王」下载提示窗（点击后软件内多线路加速下载最新版 + 断点续传）
static void OfferKantuDownload(HWND owner, const std::wstring& path)
{
    (void)owner;
    kantu::ShowPrompt(path);
}

static void ChooseVideoAndApply();
static void ChooseImageAndApply();
static std::wstring ImageDisplayName();
namespace wpgal { void Open(); void OpenFeature(int page); }

// ---------------------------------------------------------------- 弹出菜单（独立线程，不阻塞主循环）
// TrackPopupMenu 是模态的：以前直接在主循环里弹菜单，菜单开着期间壁纸动画、图标拖拽、搜索热键全部停住，
// 从任务栏/桌面右键「打开 3A 桌面整理」再次唤起时整个界面看着就像假死。
// 现在把菜单放到一个短命的工作线程里弹：主渲染循环照常跑，选中的菜单项再投递回主线程执行。
enum WallpaperMenuCmd {
    WP_OCEAN = 3001, WP_NEBULA, WP_AURORA, WP_SAKURA, WP_CYBER, WP_FOREST, WP_SPACE,
    WP_DESKTOP, WP_IMAGE, WP_VIDEO, WP_PICK_IMAGE, WP_PICK_VIDEO, WP_AUTO, WP_WOLF
};

static LONG g_menuBusy = 0;   // 同一时间只允许弹一个菜单

static HMENU BuildWallpaperMenu();
static void FillWallpaperMenu(HMENU m);

// ---- 功能开关（每个功能独立启用 / 停用）
static void FeatureWallpaperSet(bool on);
static void FeatureTransferSet(bool on);
static void FeatureTidySet(bool on);
static void FeaturePetSet(bool on);
static void FeatureWidgetsSet(bool on);
static void FeatureNavSet(bool on);

// ---- 桌面宠物（内置在主程序进程内，不再依赖单独的 DesktopPet.exe）
static void StartDesktopPet()
{
    if (!g.cfg.featPet) return;
    if (pet::IsRunning()) {
        pet::Show();
        return;
    }
    // 手动启动只本次运行，不改写 enabled：关闭宠物后下次启动仍保持不自动打开
    if (!pet::Start()) {
        ShowMessageAsync(Tr(L"桌面宠物启动失败。", L"Failed to start desktop pet."), Tr(L"桌面宠物", L"Desktop Pet"), MB_ICONINFORMATION);
    }
}

static void StopDesktopPet()
{
    if (!g.cfg.featPet) return;
    pet::Stop();
    pet::SetEnabled(false);      // 下次启动主程序不再自动带出宠物
}

// 打开「文件互传」面板：启动本地服务并用默认浏览器打开展示二维码的页面
static void OpenTransferPanel()
{
    std::wstring terr;
    if (!transfer::OpenPanel(&terr)) {
        ShowMessageAsync(Tr(L"文件互传启动失败：", L"Failed to start File Transfer: ") + (terr.empty() ? std::wstring(Tr(L"未知错误", L"Unknown error")) : terr),
                         Tr(L"文件互传", L"File Transfer"), MB_ICONINFORMATION);
    }
}

// ---- 功能开关行（自绘菜单项：胶囊开关 + 标签；开关区点击 = 启用/停用，文字区点击 = 打开对应面板/子菜单）
struct FeatRowDef { int id; const wchar_t* label; const wchar_t* labelEn; bool hasSub; bool hasSwitch; };
static const FeatRowDef kFeatRows[] = {
    { IDM_FEAT_WALLPAPER, L"动态壁纸", L"Dynamic Wallpaper", false, true  },
    { IDM_FEAT_TIDY,      L"桌面整理", L"Desktop Tidy",      true,  true  },   // 胶囊开关 + 二级级联分类（不再弹窗）
    { IDM_FEAT_PET,       L"桌面宠物", L"Desktop Pet",       true,  true  },   // 胶囊开关 + 二级级联分类（不再弹窗）
    { IDM_FEAT_WIDGETS,   L"小组件",   L"Widgets",           false, true  },
    { IDM_FEAT_TOOLS,     L"电脑工具", L"PC Tools",          true,  false },   // 无开关：二级导航级联子菜单
    { IDM_FEAT_NAV,       L"网址导航", L"Web Navigator",     false, false },   // 无开关，点击直接打开网址导航
    { IDM_FEAT_TRANSFER,  L"文件互传…", L"File Transfer…",  false, false },   // 无开关，点击直接打开文件互传
};
static constexpr int kFeatRowCount = (int)(sizeof(kFeatRows) / sizeof(kFeatRows[0]));
// 托盘暂停动画行：自绘胶囊开关，点击直接切换暂停/播放，不再弹面板
static const FeatRowDef kPauseRow = { IDM_PAUSE, L"暂停壁纸动画", L"Pause Wallpaper", false, true };
// 开机启动行：同样用胶囊开关，点击直接切换
static const FeatRowDef kAutoStartRow = { IDM_AUTOSTART, L"开机启动", L"Start with Windows", false, true };
// 其余普通菜单行统一用同样的行高和字体，避免和开关行大小不一致
static const FeatRowDef kLaunchpadRow = { IDM_LAUNCHPAD, L"Launchpad 全屏面板", L"Launchpad", false, false };
static const FeatRowDef kAboutRow = { IDM_ABOUT, L"关于 3A动态桌面", L"About 3A Wallpaper", false, false };
static const FeatRowDef kExitRow = { IDM_EXIT, L"退出", L"Exit", false, false };
// 语言子菜单父行（自绘，与其它菜单行同一套样式）
static const FeatRowDef kLangRow = { IDM_LANG_MENU, L"语言", L"Language", true, false };
static const FeatRowDef* ExtraSwitchRowByData(ULONG_PTR d)
{
    if (d == (ULONG_PTR)&kPauseRow) return &kPauseRow;
    if (d == (ULONG_PTR)&kAutoStartRow) return &kAutoStartRow;
    if (d == (ULONG_PTR)&kLaunchpadRow) return &kLaunchpadRow;
    if (d == (ULONG_PTR)&kAboutRow) return &kAboutRow;
    if (d == (ULONG_PTR)&kExitRow) return &kExitRow;
    if (d == (ULONG_PTR)&kLangRow) return &kLangRow;
    return nullptr;
}
// 托盘菜单顶部的桌面模式图标行（Windows / macOS 横排）
static const int g_modeRowTag = 0;
static const FeatRowDef* FindFeatRow(UINT id)
{
    for (const FeatRowDef& r : kFeatRows) if ((UINT)r.id == id) return &r;
    return nullptr;
}
static const FeatRowDef* FindFeatRowByData(ULONG_PTR d)
{
    if (!d) return nullptr;
    for (const FeatRowDef& r : kFeatRows) if ((ULONG_PTR)&r == d) return &r;
    return nullptr;
}
static bool FeatRowOn(UINT id)
{
    switch (id) {
    case IDM_FEAT_WALLPAPER: return g.cfg.featWallpaper;
    case IDM_FEAT_TRANSFER:  return true;   // 文件互传改为直接入口，不再提供开关
    case IDM_FEAT_TIDY:      return g.cfg.featTidy;
    case IDM_FEAT_PET:       return g.cfg.featPet;
    case IDM_FEAT_WIDGETS:   return g.cfg.featWidgets;
    case IDM_FEAT_TOOLS:     return true;   // 电脑工具为常驻入口，无开关
    case IDM_FEAT_NAV:       return true;   // 网址导航改为直接入口，不再提供开关
    case IDM_PAUSE:          return g.paused;
    case IDM_AUTOSTART:      return IsAutoStartEnabled();
    default: return false;
    }
}


static HMENU BuildWidgetSubMenu()
{
    HMENU widgetMenu = CreatePopupMenu();
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kWeather) ? MF_CHECKED : 0),
                IDM_WIDGET_WEATHER, Tr(L"天气", L"Weather"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kCalendar) ? MF_CHECKED : 0),
                IDM_WIDGET_CALENDAR, Tr(L"日历", L"Calendar"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kCalculator) ? MF_CHECKED : 0),
                IDM_WIDGET_CALC, Tr(L"换算器", L"Converter"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kNote) ? MF_CHECKED : 0),
                IDM_WIDGET_NOTE, Tr(L"待办", L"To-Do"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kCountdown) ? MF_CHECKED : 0),
                IDM_WIDGET_COUNTDOWN, Tr(L"倒计时", L"Countdown"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kNav) ? MF_CHECKED : 0),
                IDM_WIDGET_NAV, Tr(L"网址导航", L"Quick Links"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kTranslate) ? MF_CHECKED : 0),
                IDM_WIDGET_TRANSLATE, Tr(L"AI 翻译", L"AI Translate"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kStatus) ? MF_CHECKED : 0),
                IDM_WIDGET_STATUS, Tr(L"系统状态", L"System Status"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kAnni) ? MF_CHECKED : 0),
                IDM_WIDGET_ANNI, Tr(L"纪念日", L"Anniversary"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kFestival) ? MF_CHECKED : 0),
                IDM_WIDGET_FESTIVAL, Tr(L"节日", L"Festivals"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kStock) ? MF_CHECKED : 0),
                IDM_WIDGET_STOCK, Tr(L"股票", L"Stocks"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kForex) ? MF_CHECKED : 0),
                IDM_WIDGET_FOREX, Tr(L"汇率", L"Exchange Rate"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kHabit) ? MF_CHECKED : 0),
                IDM_WIDGET_HABIT, Tr(L"习惯养成", L"Habits"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kMuyu) ? MF_CHECKED : 0),
                IDM_WIDGET_MUYU, Tr(L"赛博木鱼", L"Cyber Muyu"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kBook) ? MF_CHECKED : 0),
                IDM_WIDGET_BOOK, Tr(L"记账", L"Expenses"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kPomo) ? MF_CHECKED : 0),
                IDM_WIDGET_POMO, Tr(L"番茄时钟", L"Pomodoro"));
    AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kMusic) ? MF_CHECKED : 0),
                IDM_WIDGET_MUSIC, Tr(L"音乐播放", L"Music Player"));
    {
        // 截图项右侧显示当前生效的全局快捷键（\t 让菜单右对齐显示，如「截图    Ctrl+Alt+A」）
        const std::wstring shotItem = std::wstring(Tr(L"截图", L"Screenshot")) + L"\t" + widgets::ShotHotkey();
        AppendMenuW(widgetMenu, MF_STRING | (widgets::IsEnabled(widgets::kShot) ? MF_CHECKED : 0),
                    IDM_WIDGET_SHOT, shotItem.c_str());
    }
    // 屏幕录像：可选组件，首次使用时按需单独下载（不进安装包）；截图保存位置在每次截图时于「另存为」里选
    AppendMenuW(widgetMenu, MF_STRING, IDM_RECORDER, Tr(L"屏幕录像\tCtrl+Alt+Q", L"Screen Recorder\tCtrl+Alt+Q"));
    if (!g.cfg.featWidgets) {
        for (int i = 0; i < GetMenuItemCount(widgetMenu); ++i) {
            UINT id = GetMenuItemID(widgetMenu, i);
            if (id) EnableMenuItem(widgetMenu, id, MF_BYCOMMAND | MF_GRAYED);
        }
    }
    return widgetMenu;
}

// 电脑工具二级菜单项：自绘（与一级菜单同字号、前置矢量图标）；「新建便签」已从该菜单移除
struct ToolMenuRowDef { int id; const wchar_t* label; const wchar_t* labelEn; int icon; };
static const ToolMenuRowDef kToolRows[] = {
    { IDM_TOOL_SHOT,      L"3A屏幕截图", L"3A Screenshot", 7 },
    { IDM_TOOL_RECORDER,  L"3A屏幕录像", L"3A Screen Recording", 8 },
    { IDM_TOOL_UNINSTALL, L"3A软件卸载", L"3A Uninstaller", 9 },
    { IDM_TOOL_DRIVER,    L"3A驱动安装", L"3A Driver Installer", 10 },
    { IDM_TOOL_SHUTDOWN,  L"3A定时关机", L"3A Scheduled Shutdown", 11 },
    { IDM_TOOL_VAULT,     L"3A保险箱", L"3A Safe Box", 31 },
    { IDM_TOOL_CAST,      L"3A播控台", L"3A Broadcast Console", 32 },
};
// 「桌面宠物」二级分类行：只列皮肤（小橘猫 / 鲸鱼娘）。
// 「启动/运行中（点击前置）」「退出桌面宠物」两行不再显示（用户要求）；启停改在桌面宠物面板 / 托盘功能开关里。
static const ToolMenuRowDef kPetRows[] = {
    { IDM_PET_SKIN_CAT,   L"小橘猫", L"Orange Cat", 26 },
    { IDM_PET_SKIN_WHALE, L"鲸鱼娘", L"Whale Girl", 27 },
};
// 「桌面整理」二级分类行：与「电脑工具」同一套自绘样式（同字号 + 前置矢量图标），不再弹桌面面板
static const ToolMenuRowDef kTidyRows[] = {
    { IDM_NEW_FENCE,        L"新建桌面格子", L"New Desktop Fence", 12 },
    { IDM_PORTAL,           L"新建文件夹抽屉…", L"New Folder Drawer…", 13 },
    { 0, nullptr, nullptr, 0 },   // 分隔
    { IDM_RULE,             L"自动归类规则…", L"Auto-Sort Rules…", 14 },
    { IDM_RULE_MGR,         L"管理自动归类规则…", L"Manage Sort Rules…", 15 },
    { 0, nullptr, nullptr, 0 },
    { IDM_HIDE_ICONS,       L"隐藏桌面图标", L"Hide Desktop Icons", 16 },
    { IDM_TIDY,             L"整理桌面图标", L"Tidy Desktop Icons", 17 },
    { IDM_RESCAN,           L"刷新桌面图标", L"Refresh Desktop Icons", 18 },
    { 0, nullptr, nullptr, 0 },
    { IDM_SEARCH,           L"本地搜索", L"Local Search", 19 },
    { IDM_SEARCHBOX,        L"桌面搜索框", L"Desktop Search Box", 20 },
    { IDM_SEARCHBOX_RESET,  L"搜索框位置复位", L"Reset Search Box Position", 21 },
};
static const ToolMenuRowDef kLangRows[] = {
    { IDM_LANG_ZH, L"简体中文", L"简体中文", 29 },
    { IDM_LANG_EN, L"English", L"English", 30 },
};
static const ToolMenuRowDef* FindToolRowByData(ULONG_PTR d)
{
    if (!d) return nullptr;
    for (const ToolMenuRowDef& r : kToolRows) if ((ULONG_PTR)&r == d) return &r;
    for (const ToolMenuRowDef& r : kTidyRows) if ((ULONG_PTR)&r == d) return &r;
    for (const ToolMenuRowDef& r : kPetRows)  if ((ULONG_PTR)&r == d) return &r;
    for (const ToolMenuRowDef& r : kLangRows) if ((ULONG_PTR)&r == d) return &r;
    return nullptr;
}

static HMENU BuildComputerToolsMenu()
{
    HMENU m = CreatePopupMenu();
    for (const ToolMenuRowDef& r : kToolRows) {
        AppendMenuW(m, MF_OWNERDRAW, (UINT_PTR)r.id, (LPCWSTR)&r);
        if (r.id == IDM_TOOL_RECORDER) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    return m;
}

static HMENU BuildPetSubMenu()
{
    HMENU m = CreatePopupMenu();
    const int curSkin = pet::Skin();
    for (const ToolMenuRowDef& r : kPetRows) {
        if (r.id == 0) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); continue; }
        UINT flags = MF_OWNERDRAW;
        if (r.id == IDM_PET_SKIN_CAT && curSkin == 0) flags |= MF_CHECKED;
        if (r.id == IDM_PET_SKIN_WHALE && curSkin == 1) flags |= MF_CHECKED;
        AppendMenuW(m, flags, (UINT_PTR)r.id, (LPCWSTR)&r);
    }
    if (!g.cfg.featPet) {
        for (int i = 0; i < GetMenuItemCount(m); ++i) {
            UINT id = GetMenuItemID(m, i);
            if (id) EnableMenuItem(m, id, MF_BYCOMMAND | MF_GRAYED);
        }
    }
    return m;
}

static HMENU BuildTidySubMenu()
{
    HMENU m = CreatePopupMenu();
    for (const ToolMenuRowDef& r : kTidyRows) {
        if (r.id == 0) { AppendMenuW(m, MF_SEPARATOR, 0, nullptr); continue; }
        UINT flags = MF_OWNERDRAW;
        if (r.id == IDM_HIDE_ICONS && g.icons.IconsHidden()) flags |= MF_CHECKED;
        if (r.id == IDM_SEARCHBOX && g.icons.SearchBoxOn()) flags |= MF_CHECKED;
        AppendMenuW(m, flags, (UINT_PTR)r.id, (LPCWSTR)&r);
    }
    if (!g.cfg.featTidy) {
        for (int i = 0; i < GetMenuItemCount(m); ++i) {
            UINT id = GetMenuItemID(m, i);
            if (id) EnableMenuItem(m, id, MF_BYCOMMAND | MF_GRAYED);
        }
    }
    return m;
}

// 切换界面语言（0 = 简体中文，1 = English）：保存配置并让网址导航面板 / 桌面导航小组件同步切换推荐站点与文案
static void SetUiLanguage(int lang)
{
    lang = (lang == 1) ? 1 : 0;
    g_uiLang = lang;
    if (g.cfg.lang != lang) {
        g.cfg.lang = lang;
        SaveConfig(g.cfgPath, g.cfg);
    }
    widgets::OnLanguageChanged();
    nav::OnLanguageChanged();
}

static HMENU BuildTrayMenu()
{
    const bool macMode = macbar::Visible() && g.icons.Style() == 1 && g.icons.DockOn();

    HMENU m = CreatePopupMenu();

    // 六个功能开关直接嵌在各自功能行左侧（自绘胶囊开关）：
    //  • 点击文字区统一打开桌面弹窗（动态壁纸 / 桌面整理 / 桌面宠物 / 小组件 / 文件互传 / 网址导航）
    //  • 已关闭的行 = 置灰不可点（只能通过左侧胶囊开关重新开启）
    for (int i = 0; i < (int)(sizeof(kFeatRows) / sizeof(kFeatRows[0])); ++i) {
        const FeatRowDef& fr = kFeatRows[i];
        if (fr.hasSub) {
            // 二级级联分类行：电脑工具 / 桌面整理（自带胶囊开关的行，左侧开关由低级鼠标钩子拦截）
            HMENU subMenu = (fr.id == IDM_FEAT_TIDY) ? BuildTidySubMenu()
                          : (fr.id == IDM_FEAT_PET) ? BuildPetSubMenu() : BuildComputerToolsMenu();
            MENUITEMINFOW mii = {};
            mii.cbSize = sizeof(mii);
            mii.fMask = MIIM_ID | MIIM_FTYPE | MIIM_SUBMENU | MIIM_DATA;
            mii.fType = MFT_OWNERDRAW;
            mii.wID = (UINT)fr.id;
            mii.hSubMenu = subMenu;
            mii.dwItemData = (ULONG_PTR)&fr;
            if (!InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mii)) {
                DestroyMenu(subMenu);
                HMENU fb = (fr.id == IDM_FEAT_TIDY) ? BuildTidySubMenu()
                         : (fr.id == IDM_FEAT_PET) ? BuildPetSubMenu() : BuildComputerToolsMenu();
                AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)fb, Tr(fr.label, fr.labelEn));
            }
        } else {
            AppendMenuW(m, MF_OWNERDRAW, (UINT_PTR)fr.id, (LPCWSTR)&fr);   // 保持可绘制；关闭态由自绘置灰 + 钩子拦截点击
        }
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // 两个主选项改用图标横排：一张自绘菜单行里并排画出 Windows / macOS 两个桌面模式图标
    AppendMenuW(m, MF_OWNERDRAW, IDM_MODE_ROW, (LPCWSTR)&g_modeRowTag);
    (void)macMode;
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_OWNERDRAW, IDM_PAUSE, (LPCWSTR)&kPauseRow);   // 自绘胶囊开关：直接暂停/播放，不弹面板
    // Launchpad 全屏面板属于 macOS 桌面形态，Windows 桌面下不显示该菜单项
    if (g.icons.Style() != 0)
        AppendMenuW(m, MF_OWNERDRAW, IDM_LAUNCHPAD, (LPCWSTR)&kLaunchpadRow);
    AppendMenuW(m, MF_OWNERDRAW, IDM_AUTOSTART, (LPCWSTR)&kAutoStartRow);   // 自绘胶囊开关：直接切换开机启动
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // 界面语言：与其他菜单行同一套自绘样式（同字体/行高/底色 + 左侧图标 + 选中项右侧蓝勾）
    HMENU langMenu = CreatePopupMenu();
    for (const ToolMenuRowDef& r : kLangRows) {
        UINT flags = MF_OWNERDRAW;
        if (r.id == IDM_LANG_ZH && !UiIsEN()) flags |= MF_CHECKED;
        if (r.id == IDM_LANG_EN && UiIsEN()) flags |= MF_CHECKED;
        AppendMenuW(langMenu, flags, (UINT_PTR)r.id, (LPCWSTR)&r);
    }
    {
        MENUITEMINFOW mii = {};
        mii.cbSize = sizeof(mii);
        mii.fMask = MIIM_ID | MIIM_FTYPE | MIIM_SUBMENU | MIIM_DATA;
        mii.fType = MFT_OWNERDRAW;
        mii.wID = (UINT)IDM_LANG_MENU;
        mii.hSubMenu = langMenu;
        mii.dwItemData = (ULONG_PTR)&kLangRow;
        if (!InsertMenuItemW(m, GetMenuItemCount(m), TRUE, &mii)) {
            AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)langMenu, Tr(L"语言", L"Language"));
        }
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_OWNERDRAW, IDM_ABOUT, (LPCWSTR)&kAboutRow);
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_OWNERDRAW, IDM_EXIT, (LPCWSTR)&kExitRow);
    return m;
}
// 壁纸分类里的具体项（场景 / 本地壁纸 / 自动壁纸 / 密度）。
// 抽出来供托盘「壁纸选择」分类复用；顶部菜单栏的「壁纸」按钮仍用 BuildWallpaperMenu 单独成菜单。
static void FillWallpaperMenu(HMENU m)
{
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 0 ? MF_CHECKED : 0), WP_OCEAN,  Tr(L"捕鱼达人", L"Ocean Fishing"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 1 ? MF_CHECKED : 0), WP_NEBULA, Tr(L"星云磁场", L"Nebula Field"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 4 ? MF_CHECKED : 0), WP_AURORA, Tr(L"极光雪原", L"Aurora Snowfield"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 5 ? MF_CHECKED : 0), WP_SAKURA, Tr(L"樱色黄昏", L"Sakura Dusk"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 6 ? MF_CHECKED : 0), WP_CYBER,  Tr(L"赛博霓虹", L"Cyber Neon"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 7 ? MF_CHECKED : 0), WP_FOREST, Tr(L"萤火森林", L"Firefly Forest"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 9 ? MF_CHECKED : 0), WP_SPACE,  Tr(L"星球日出", L"Planet Sunrise"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 10 ? MF_CHECKED : 0), WP_WOLF, Tr(L"狼啸月", L"Wolf Moon"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 8 ? MF_CHECKED : 0), WP_DESKTOP, Tr(L"本机壁纸", L"Local Wallpaper"));
    std::wstring il = g.cfg.image.empty() ? std::wstring(Tr(L"图片壁纸（点击选择图片…）", L"Image Wallpaper (click to choose…)"))
                                          : std::wstring(Tr(L"图片壁纸（本地图片）", L"Image Wallpaper (local image)"));
    if (g_imageScene && g_imageScene->IsOpen() && onlinephotos::IsOnlinePath(g_imageScene->File()))
        il = std::wstring(Tr(L"图片壁纸（", L"Image Wallpaper (")) + ImageDisplayName() + L")";
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 3 ? MF_CHECKED : 0), WP_IMAGE, il.c_str());
    const std::wstring vl = g.cfg.video.empty() ? std::wstring(Tr(L"视频壁纸（点击选择视频…）", L"Video Wallpaper (click to choose…)"))
                                                : std::wstring(Tr(L"视频壁纸（本地视频）", L"Video Wallpaper (local video)"));
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 2 ? MF_CHECKED : 0), WP_VIDEO, vl.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g.cfg.autoWallpaper ? MF_CHECKED : 0), WP_AUTO, Tr(L"自动壁纸（联网美图，每 30 秒换一张）", L"Auto Wallpaper (online photos, every 30s)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, WP_PICK_IMAGE, Tr(L"选择本地图片…", L"Choose Local Image…"));
    AppendMenuW(m, MF_STRING, WP_PICK_VIDEO, Tr(L"选择本地视频…", L"Choose Local Video…"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU densMenu = CreatePopupMenu();
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_UP,    Tr(L"密度 +", L"Density +"));
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_DOWN,  Tr(L"密度 -", L"Density -"));
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_RESET, Tr(L"密度复位", L"Reset Density"));
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)densMenu, Tr(L"壁纸密度", L"Wallpaper Density"));
}

static HMENU BuildWallpaperMenu()
{
    HMENU m = CreatePopupMenu();
    FillWallpaperMenu(m);
    return m;
}

// 顶部菜单栏「壁纸」按钮选中的命令（主线程执行）
static void HandleWallpaperMenuCommand(int cmd)
{
    if (!cmd) return;
    if (!g.cfg.featWallpaper) FeatureWallpaperSet(true);   // 选壁纸时自动重新开启「壁纸」功能
    if (cmd == IDM_DENS_UP)    { SetDensity(g.cfg.density + 0.15f); return; }
    if (cmd == IDM_DENS_DOWN)  { SetDensity(g.cfg.density - 0.15f); return; }
    if (cmd == IDM_DENS_RESET) { SetDensity(1.0f); return; }
    if (cmd == WP_OCEAN || cmd == WP_NEBULA || cmd == WP_AURORA || cmd == WP_SAKURA ||
        cmd == WP_CYBER || cmd == WP_FOREST || cmd == WP_SPACE || cmd == WP_WOLF) {
        static const int kMap[][2] = {
            { WP_OCEAN, 0 }, { WP_NEBULA, 1 }, { WP_AURORA, 4 },
            { WP_SAKURA, 5 }, { WP_CYBER, 6 }, { WP_FOREST, 7 }, { WP_SPACE, 9 }, { WP_WOLF, 10 },
        };
        for (int i = 0; i < 8; ++i) {
            if (cmd == kMap[i][0]) { ApplyScene(kMap[i][1]); break; }
        }
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        return;
    }
    if (cmd == WP_DESKTOP) {
        ApplyScene(8); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip();
        return;
    }
    if (cmd == WP_VIDEO) {
        if (!g_videoScene) return;
        if (g.sceneIndex == 2 && g_videoScene->IsOpen()) return;
        if (g.cfg.video.empty()) { ChooseVideoAndApply(); return; }
        if (!g_videoScene->IsOpen() && !g_videoScene->Open(Utf8ToWide(g.cfg.video))) { ChooseVideoAndApply(); return; }
        ApplyScene(2); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip();
        return;
    }
    if (cmd == WP_PICK_VIDEO) { ChooseVideoAndApply(); return; }
    if (cmd == WP_IMAGE) {
        const bool onlineActive = g_imageScene && g_imageScene->IsOpen() &&
                                  onlinephotos::IsOnlinePath(g_imageScene->File());
        if (onlineActive) { ApplyScene(3); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); return; }
        if (g.cfg.image.empty() || !g_imageScene || !g_imageScene->IsOpen()) ChooseImageAndApply();
        else { ApplyScene(3); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); }
        return;
    }
    if (cmd == WP_AUTO) { ToggleAutoWallpaper(); return; }
    if (cmd == WP_PICK_IMAGE) { ChooseImageAndApply(); return; }
}

struct MenuJob { int kind; bool fromTop; POINT pt; };
struct MenuHostState { bool prevDown; DWORD startTick; };
struct MenuHitCtx { DWORD pid; POINT pt; bool inside; };

static BOOL CALLBACK MenuHitProc(HWND w, LPARAM lp)
{
    MenuHitCtx* c = (MenuHitCtx*)lp;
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

// 自绘功能开关行：左侧胶囊开关（ON 绿 / OFF 灰）+ 标签 + 子菜单箭头；无开关的行直接从左起写标签
static HFONT g_featRowFont = nullptr;
static HFONT g_featPillFont = nullptr;
static HFONT g_modeFont = nullptr;

// 无开关菜单行前置的小图标（GDI 矢量绘制，不依赖外部资源）
static int RowIconId(UINT id)
{
    switch (id) {
    case IDM_FEAT_NAV:      return 1;   // 网址导航：地球
    case IDM_FEAT_TRANSFER: return 2;   // 文件互传：双向箭头
    case IDM_FEAT_TOOLS:    return 6;   // 电脑工具：工具箱
    case IDM_LAUNCHPAD:     return 3;   // Launchpad：四宫格
    case IDM_ABOUT:         return 4;   // 关于：信息圆
    case IDM_EXIT:          return 5;   // 退出：退出门箭头
    case IDM_TOOL_SHOT:      return 7;   // 截图：裁剪框
    case IDM_TOOL_RECORDER:  return 8;   // 屏幕录像：摄像机
    case IDM_TOOL_UNINSTALL: return 9;   // 软件卸载：垃圾桶
    case IDM_TOOL_DRIVER:    return 10;  // 驱动安装：芯片
    case IDM_TOOL_SHUTDOWN:  return 11;  // 定时关机：电源
    case IDM_TOOL_VAULT:     return 31;  // 保险箱：挂锁
    case IDM_TOOL_CAST:      return 32;  // 投屏：屏幕 + 上传箭头
    case IDM_LANG_MENU:      return 28;  // 语言：地球 + 文字
    default: return 0;
    }
}

// ---- 菜单自绘用 GDI+ 抗锯齿工具：GDI 的 Ellipse / RoundRect / 斜线不做抗锯齿，圆角和斜线全是锯齿，
// 菜单里的胶囊开关、矢量小图标统一改用 GDI+（和小组件卡片同一套渲染）画。
namespace mdraw {
static bool Ensure() {
    static int st = -1;
    if (st < 0) {
        Gdiplus::GdiplusStartupInput si;
        ULONG_PTR tok = 0;
        st = (Gdiplus::GdiplusStartup(&tok, &si, nullptr) == Gdiplus::Ok) ? 1 : 0;
    }
    return st == 1;
}
static void AddRoundRect(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180.0f, 90.0f);
    p.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    p.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    p.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}
static void FillRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, const Gdiplus::Color& c) {
    Gdiplus::GraphicsPath p;
    AddRoundRect(p, x, y, w, h, r);
    Gdiplus::SolidBrush b(c);
    g.FillPath(&b, &p);
}
static void StrokeRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, const Gdiplus::Color& c, float lw) {
    Gdiplus::GraphicsPath p;
    AddRoundRect(p, x, y, w, h, r);
    Gdiplus::Pen pen(c, lw);
    g.DrawPath(&pen, &p);
}
static Gdiplus::Color FromCOLORREF(COLORREF c, int a = 255) {
    return Gdiplus::Color(a, GetRValue(c), GetGValue(c), GetBValue(c));
}
}  // namespace mdraw

// 点击后打开桌面弹窗 / 面板的行（不是二级子菜单，而是弹出一个窗口）：右侧画「弹窗」小图标
static bool RowOpensPopup(UINT id)
{
    switch (id) {
    case IDM_FEAT_WALLPAPER:   // 壁纸选择器弹窗
    case IDM_FEAT_WIDGETS:     // 小组件面板
    case IDM_FEAT_NAV:         // 网址导航面板
    case IDM_FEAT_TRANSFER:    // 文件互传页面
    case IDM_LAUNCHPAD:        // Launchpad 全屏面板
        return true;
    default:
        return false;
    }
}

// 菜单行右侧的「弹窗」图标：小窗口框 + 向右上弹出的箭头（GDI+ 抗锯齿）
static void DrawPopupMenuGlyph(HDC dc, const RECT& r, bool sel, bool dim)
{
    if (!mdraw::Ensure()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    // 横向位置：system 对带子菜单的 owner-draw 行会在右侧自己画 ▶（实测中心在 r.right-9.5 附近），
    // 弹窗图标也以同一列为中心，这样"弹窗 ↗"与"子菜单 ▶"上下排成一条竖线
    const float cx = (float)r.right - 8.8f;
    const float cy = ((float)r.top + (float)r.bottom) * 0.5f;
    const Gdiplus::Color bg = sel ? Gdiplus::Color(255, 232, 238, 248) : Gdiplus::Color(255, 250, 250, 251);
    const Gdiplus::Color ink = dim ? Gdiplus::Color(255, 176, 180, 190)
                                   : (sel ? Gdiplus::Color(255, 28, 40, 62) : Gdiplus::Color(255, 78, 90, 112));
    // 窗口框
    mdraw::StrokeRound(g, cx - 8.0f, cy - 7.0f, 13.0f, 11.5f, 2.4f, ink, 1.4f);
    // 右上角用行底色擦开一个缺口，给弹出的箭头让位
    Gdiplus::SolidBrush patch(bg);
    g.FillRectangle(&patch, cx + 1.5f, cy - 8.5f, 10.0f, 8.0f);
    // 向右上方弹出的箭头
    Gdiplus::Pen pen(ink, 1.5f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    g.DrawLine(&pen, cx - 1.0f, cy + 0.5f, cx + 6.6f, cy - 6.2f);
    Gdiplus::PointF head[3] = { { cx + 1.6f, cy - 6.2f }, { cx + 6.6f, cy - 6.2f }, { cx + 6.6f, cy - 1.2f } };
    g.DrawLines(&pen, head, 3);
}

static void DrawRowIcon(HDC dc, int kind, const RECT& r, COLORREF col)
{
    if (!mdraw::Ensure()) return;
    const float cx = (float)r.left + 23.0f;
    const float cy = ((float)r.top + (float)r.bottom) * 0.5f;
    const float s = 7.0f;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const Gdiplus::Color c = mdraw::FromCOLORREF(col);
    Gdiplus::Pen pen(c, 1.5f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    Gdiplus::SolidBrush br(c);
    if (kind == 1) {
        // 地球：外圆 + 经线椭圆 + 赤道
        g.DrawEllipse(&pen, cx - s, cy - s, s * 2.0f, s * 2.0f);
        g.DrawEllipse(&pen, cx - s * 0.5f, cy - s, s, s * 2.0f);
        g.DrawLine(&pen, cx - s, cy, cx + s, cy);
    } else if (kind == 2) {
        // 文件互传：上下两条反向箭头
        g.DrawLine(&pen, cx - s, cy - 3.4f, cx + s, cy - 3.4f);
        Gdiplus::PointF a1[3] = { { cx + s - 3.0f, cy - 6.4f }, { cx + s, cy - 3.4f }, { cx + s - 3.0f, cy - 0.4f } };
        g.DrawLines(&pen, a1, 3);
        g.DrawLine(&pen, cx + s, cy + 3.4f, cx - s, cy + 3.4f);
        Gdiplus::PointF a2[3] = { { cx - s + 3.0f, cy + 0.4f }, { cx - s, cy + 3.4f }, { cx - s + 3.0f, cy + 6.4f } };
        g.DrawLines(&pen, a2, 3);
    } else if (kind == 3) {
        // Launchpad：2x2 圆角小方块
        mdraw::FillRound(g, cx - 7.5f, cy - 7.5f, 5.0f, 5.0f, 1.6f, c);
        mdraw::FillRound(g, cx + 2.5f, cy - 7.5f, 5.0f, 5.0f, 1.6f, c);
        mdraw::FillRound(g, cx - 7.5f, cy + 2.5f, 5.0f, 5.0f, 1.6f, c);
        mdraw::FillRound(g, cx + 2.5f, cy + 2.5f, 5.0f, 5.0f, 1.6f, c);
    } else if (kind == 4) {
        // 关于：圆圈 i
        g.DrawEllipse(&pen, cx - s, cy - s, s * 2.0f, s * 2.0f);
        g.FillEllipse(&br, cx - 1.1f, cy - 5.2f, 2.2f, 2.2f);
        g.DrawLine(&pen, cx, cy - 1.0f, cx, cy + 4.0f);
    } else if (kind == 5 || kind == 25) {
        // 退出：门框 + 向外箭头
        Gdiplus::PointF door[4] = { { cx - 1.0f, cy - s }, { cx - s, cy - s }, { cx - s, cy + s }, { cx - 1.0f, cy + s } };
        g.DrawLines(&pen, door, 4);
        g.DrawLine(&pen, cx - 2.0f, cy, cx + s, cy);
        Gdiplus::PointF ar[3] = { { cx + s - 3.0f, cy - 3.2f }, { cx + s, cy }, { cx + s - 3.0f, cy + 3.2f } };
        g.DrawLines(&pen, ar, 3);
    } else if (kind == 6) {
        // 电脑工具：工具箱（箱体 + 提手 + 锁扣）
        mdraw::StrokeRound(g, cx - s - 1.0f, cy - 2.0f, s * 2.0f + 2.0f, s + 2.0f, 3.0f, c, 1.5f);
        Gdiplus::PointF hd[4] = { { cx - 4.0f, cy - 2.0f }, { cx - 4.0f, cy - 5.0f }, { cx + 4.0f, cy - 5.0f }, { cx + 4.0f, cy - 2.0f } };
        g.DrawLines(&pen, hd, 4);
        g.DrawLine(&pen, cx, cy + 2.0f, cx, cy + 5.0f);
    } else if (kind == 7) {
        // 截图：裁剪框（两条 L 形角线 + 内框）
        Gdiplus::PointF l1[3] = { { cx - 7.0f, cy - 3.0f }, { cx - 3.0f, cy - 3.0f }, { cx - 3.0f, cy - 7.0f } };
        Gdiplus::PointF l2[3] = { { cx + 7.0f, cy + 3.0f }, { cx + 3.0f, cy + 3.0f }, { cx + 3.0f, cy + 7.0f } };
        g.DrawLines(&pen, l1, 3);
        g.DrawLines(&pen, l2, 3);
        Gdiplus::PointF box[5] = { { cx - 3.0f, cy - 3.0f }, { cx + 3.0f, cy - 3.0f }, { cx + 3.0f, cy + 3.0f }, { cx - 3.0f, cy + 3.0f }, { cx - 3.0f, cy - 3.0f } };
        g.DrawLines(&pen, box, 5);
    } else if (kind == 8) {
        // 屏幕录像：圆角机身 + 镜头三角
        mdraw::StrokeRound(g, cx - 7.0f, cy - 4.0f, 9.0f, 8.0f, 2.2f, c, 1.5f);
        Gdiplus::PointF lens[4] = { { cx + 2.0f, cy }, { cx + 7.0f, cy - 4.0f }, { cx + 7.0f, cy + 4.0f }, { cx + 2.0f, cy } };
        g.DrawLines(&pen, lens, 4);
    } else if (kind == 9) {
        // 软件卸载：垃圾桶（盖 + 提手 + 桶身 + 两条竖线）
        g.DrawLine(&pen, cx - 6.0f, cy - 4.0f, cx + 6.0f, cy - 4.0f);
        Gdiplus::PointF hd[4] = { { cx - 2.0f, cy - 4.0f }, { cx - 2.0f, cy - 6.2f }, { cx + 2.0f, cy - 6.2f }, { cx + 2.0f, cy - 4.0f } };
        g.DrawLines(&pen, hd, 4);
        Gdiplus::PointF body[4] = { { cx - 5.0f, cy - 4.0f }, { cx - 4.0f, cy + 6.0f }, { cx + 4.0f, cy + 6.0f }, { cx + 5.0f, cy - 4.0f } };
        g.DrawLines(&pen, body, 4);
        g.DrawLine(&pen, cx - 2.0f, cy - 1.0f, cx - 2.0f, cy + 3.0f);
        g.DrawLine(&pen, cx + 2.0f, cy - 1.0f, cx + 2.0f, cy + 3.0f);
    } else if (kind == 10) {
        // 驱动安装：芯片（方框 + 内核 + 四边引脚）
        g.DrawRectangle(&pen, cx - 5.0f, cy - 5.0f, 10.0f, 10.0f);
        g.DrawRectangle(&pen, cx - 2.0f, cy - 2.0f, 4.0f, 4.0f);
        for (int k = -3; k <= 3; k += 3) {
            g.DrawLine(&pen, cx + (float)k, cy - 5.0f, cx + (float)k, cy - 8.0f);
            g.DrawLine(&pen, cx + (float)k, cy + 5.0f, cx + (float)k, cy + 8.0f);
            g.DrawLine(&pen, cx - 5.0f, cy + (float)k, cx - 8.0f, cy + (float)k);
            g.DrawLine(&pen, cx + 5.0f, cy + (float)k, cx + 8.0f, cy + (float)k);
        }
    } else if (kind == 11) {
        // 定时关机：电源符号（顶部开口的圆弧 + 竖线）
        g.DrawArc(&pen, cx - 6.0f, cy - 4.0f, 12.0f, 12.0f, -45.0f, 270.0f);
        g.DrawLine(&pen, cx, cy - 7.0f, cx, cy + 1.0f);
    } else if (kind == 12) {
        // 新建桌面格子：圆角方框 + 加号
        mdraw::StrokeRound(g, cx - 8.0f, cy - 8.0f, 16.0f, 16.0f, 3.5f, c, 1.5f);
        g.DrawLine(&pen, cx - 3.6f, cy, cx + 3.6f, cy);
        g.DrawLine(&pen, cx, cy - 3.6f, cx, cy + 3.6f);
    } else if (kind == 13) {
        // 新建文件夹抽屉：文件夹
        Gdiplus::PointF fd[6] = { { cx - 8.0f, cy - 5.0f }, { cx - 2.0f, cy - 5.0f }, { cx, cy - 3.0f },
                                  { cx + 8.0f, cy - 3.0f }, { cx + 8.0f, cy + 6.0f }, { cx - 8.0f, cy + 6.0f } };
        g.DrawPolygon(&pen, fd, 6);
    } else if (kind == 14) {
        // 自动归类规则：漏斗
        Gdiplus::PointF fn[5] = { { cx - 8.0f, cy - 6.0f }, { cx + 8.0f, cy - 6.0f }, { cx + 2.0f, cy },
                                  { cx + 2.0f, cy + 6.0f }, { cx - 2.0f, cy + 4.0f } };
        g.DrawPolygon(&pen, fn, 5);
        g.DrawLine(&pen, cx - 2.0f, cy, cx - 2.0f, cy - 0.5f);
    } else if (kind == 15) {
        // 管理自动归类规则：三条滑杆
        const float ys[3] = { cy - 5.0f, cy, cy + 5.0f };
        const float kx[3] = { cx + 3.0f, cx - 3.0f, cx + 1.5f };
        for (int k = 0; k < 3; ++k) g.DrawLine(&pen, cx - 8.0f, ys[k], cx + 8.0f, ys[k]);
        Gdiplus::SolidBrush kb(c);
        Gdiplus::SolidBrush bg(c);
        for (int k = 0; k < 3; ++k) g.FillEllipse(&kb, kx[k] - 2.2f, ys[k] - 2.2f, 4.4f, 4.4f);
        (void)bg;
    } else if (kind == 16) {
        // 隐藏桌面图标：眼睛
        Gdiplus::GraphicsPath eye;
        eye.AddArc(cx - 8.0f, cy - 4.5f, 16.0f, 9.0f, 180.0f, 180.0f);
        eye.AddArc(cx - 8.0f, cy - 4.5f, 16.0f, 9.0f, 0.0f, 180.0f);
        eye.CloseFigure();
        g.DrawPath(&pen, &eye);
        g.FillEllipse(&br, cx - 2.6f, cy - 2.6f, 5.2f, 5.2f);
    } else if (kind == 17) {
        // 整理桌面图标：对齐的横线
        g.DrawLine(&pen, cx - 8.0f, cy - 5.0f, cx + 2.0f, cy - 5.0f);
        g.DrawLine(&pen, cx - 8.0f, cy, cx + 8.0f, cy);
        g.DrawLine(&pen, cx - 8.0f, cy + 5.0f, cx - 1.0f, cy + 5.0f);
    } else if (kind == 18) {
        // 刷新桌面图标：圆形箭头
        g.DrawArc(&pen, cx - 6.0f, cy - 6.0f, 12.0f, 12.0f, 40.0f, 280.0f);
        const float ang = 320.0f * 3.14159265f / 180.0f;
        const float pex = cx + 6.0f * cosf(ang), pey = cy + 6.0f * sinf(ang);
        const float tx = -sinf(ang), ty = cosf(ang);
        const float nx = -ty, ny = tx;
        Gdiplus::PointF tri[3] = { { pex + 2.8f * tx, pey + 2.8f * ty },
                                   { pex - 1.2f * tx - 3.0f * nx, pey - 1.2f * ty - 3.0f * ny },
                                   { pex - 1.2f * tx + 3.0f * nx, pey - 1.2f * ty + 3.0f * ny } };
        g.FillPolygon(&br, tri, 3);
    } else if (kind == 19 || kind == 22 || kind == 23) {
        // 本地搜索 / 搜索框放大 / 搜索框缩小：放大镜（± 号）
        g.DrawEllipse(&pen, cx - 6.6f, cy - 6.6f, 10.0f, 10.0f);
        g.DrawLine(&pen, cx + 1.8f, cy + 1.8f, cx + 7.0f, cy + 7.0f);
        if (kind == 22) {
            g.DrawLine(&pen, cx - 4.2f, cy - 1.6f, cx + 1.0f, cy - 1.6f);
            g.DrawLine(&pen, cx - 1.6f, cy - 4.2f, cx - 1.6f, cy + 1.0f);
        } else if (kind == 23) {
            g.DrawLine(&pen, cx - 4.2f, cy - 1.6f, cx + 1.0f, cy - 1.6f);
        }
    } else if (kind == 20) {
        // 桌面搜索框：圆角输入框 + 框内小放大镜
        mdraw::StrokeRound(g, cx - 8.0f, cy - 5.5f, 16.0f, 11.0f, 3.0f, c, 1.4f);
        g.DrawEllipse(&pen, cx - 5.0f, cy - 3.2f, 5.2f, 5.2f);
        g.DrawLine(&pen, cx - 0.6f, cy + 1.4f, cx + 2.4f, cy + 3.6f);
    } else if (kind == 21) {
        // 搜索框位置复位：准星
        g.DrawEllipse(&pen, cx - 5.6f, cy - 5.6f, 11.2f, 11.2f);
        g.DrawLine(&pen, cx, cy - 8.5f, cx, cy - 3.6f);
        g.DrawLine(&pen, cx, cy + 3.6f, cx, cy + 8.5f);
        g.DrawLine(&pen, cx - 8.5f, cy, cx - 3.6f, cy);
        g.DrawLine(&pen, cx + 3.6f, cy, cx + 8.5f, cy);
        g.FillEllipse(&br, cx - 1.4f, cy - 1.4f, 2.8f, 2.8f);
    } else if (kind == 24) {
        // 启动桌面宠物：圆角方框里的播放三角
        mdraw::StrokeRound(g, cx - 8.0f, cy - 8.0f, 16.0f, 16.0f, 4.0f, c, 1.5f);
        Gdiplus::PointF tri[4] = { { cx - 2.6f, cy - 3.8f }, { cx + 4.0f, cy }, { cx - 2.6f, cy + 3.8f }, { cx - 2.6f, cy - 3.8f } };
        g.DrawLines(&pen, tri, 4);
    } else if (kind == 26) {
        // 小橘猫：圆脸 + 两只尖耳 + 眼睛
        g.DrawEllipse(&pen, cx - 6.2f, cy - 4.6f, 12.4f, 11.0f);
        Gdiplus::PointF earL[4] = { { cx - 5.8f, cy - 2.6f }, { cx - 6.6f, cy - 8.6f }, { cx - 1.8f, cy - 5.0f }, { cx - 5.8f, cy - 2.6f } };
        Gdiplus::PointF earR[4] = { { cx + 5.8f, cy - 2.6f }, { cx + 6.6f, cy - 8.6f }, { cx + 1.8f, cy - 5.0f }, { cx + 5.8f, cy - 2.6f } };
        g.DrawLines(&pen, earL, 4);
        g.DrawLines(&pen, earR, 4);
        g.FillEllipse(&br, cx - 3.4f, cy - 0.6f, 2.0f, 2.4f);
        g.FillEllipse(&br, cx + 1.4f, cy - 0.6f, 2.0f, 2.4f);
        g.DrawLine(&pen, cx - 1.4f, cy + 3.0f, cx + 1.4f, cy + 3.0f);
    } else if (kind == 27) {
        // 鲸鱼娘：鲸鱼身体 + 尾鳍 + 头顶水花
        g.DrawEllipse(&pen, cx - 8.2f, cy - 2.8f, 12.4f, 9.0f);
        Gdiplus::PointF tail[3] = { { cx + 3.8f, cy + 1.4f }, { cx + 8.4f, cy - 2.6f }, { cx + 8.4f, cy + 5.0f } };
        g.DrawLines(&pen, tail, 3);
        g.DrawLine(&pen, cx - 7.0f, cy + 0.4f, cx - 3.4f, cy + 0.4f);
        g.DrawArc(&pen, cx - 5.0f, cy - 8.4f, 5.6f, 5.6f, 200.0f, 140.0f);
    } else if (kind == 28) {
        // 语言：地球（外圆 + 经线 + 纬线）
        g.DrawEllipse(&pen, cx - s, cy - s, s * 2.0f, s * 2.0f);
        g.DrawEllipse(&pen, cx - s * 0.45f, cy - s, s * 0.9f, s * 2.0f);
        g.DrawLine(&pen, cx - s, cy, cx + s, cy);
        g.DrawArc(&pen, cx - s, cy - s * 1.6f, s * 2.0f, s * 1.3f, 20.0f, 140.0f);
        g.DrawArc(&pen, cx - s, cy + s * 0.3f, s * 2.0f, s * 1.3f, 200.0f, 140.0f);
    } else if (kind == 29) {
        // 简体中文：五星红旗（红底圆角矩形 + 黄色五角星）
        mdraw::FillRound(g, cx - 9.0f, cy - 6.0f, 18.0f, 12.0f, 2.0f, Gdiplus::Color(255, 222, 41, 16));
        Gdiplus::SolidBrush yb(Gdiplus::Color(255, 255, 222, 0));
        Gdiplus::PointF big[10];
        for (int i = 0; i < 10; ++i) {
            const float ang = -1.5708f + (float)i * 3.14159f / 5.0f;
            const float rr = (i % 2 == 0) ? 3.0f : 1.25f;
            big[i] = { cx - 4.4f + rr * cosf(ang), cy - 1.6f + rr * sinf(ang) };
        }
        g.FillPolygon(&yb, big, 10);
        g.FillEllipse(&yb, cx - 0.6f, cy - 4.6f, 1.7f, 1.7f);
        g.FillEllipse(&yb, cx + 1.6f, cy - 2.8f, 1.7f, 1.7f);
        g.FillEllipse(&yb, cx + 1.6f, cy + 0.4f, 1.7f, 1.7f);
        g.FillEllipse(&yb, cx - 0.6f, cy + 2.4f, 1.7f, 1.7f);
    } else if (kind == 30) {
        // English：星条旗（红白条纹 + 蓝底白点，圆角裁切）
        Gdiplus::GraphicsPath clip;
        mdraw::AddRoundRect(clip, cx - 9.0f, cy - 6.0f, 18.0f, 12.0f, 2.0f);
        g.SetClip(&clip);
        Gdiplus::SolidBrush red(Gdiplus::Color(255, 205, 32, 48));
        Gdiplus::SolidBrush white(Gdiplus::Color(255, 246, 246, 250));
        Gdiplus::SolidBrush blue(Gdiplus::Color(255, 36, 66, 158));
        for (int i = 0; i < 7; ++i) {
            Gdiplus::SolidBrush& b = (i % 2 == 0) ? red : white;
            g.FillRectangle(&b, cx - 9.0f, cy - 6.0f + i * (12.0f / 7.0f), 18.0f, 12.0f / 7.0f + 0.3f);
        }
        g.FillRectangle(&blue, cx - 9.0f, cy - 6.0f, 8.0f, 6.4f);
        Gdiplus::SolidBrush wd(Gdiplus::Color(255, 246, 246, 250));
        for (int r = 0; r < 3; ++r)
            for (int c = 0; c < 4; ++c)
                g.FillEllipse(&wd, cx - 8.2f + c * 1.9f, cy - 5.4f + r * 1.9f, 1.1f, 1.1f);
        g.ResetClip();
    } else if (kind == 31) {
        // 保险箱：挂锁（锁梁 + 圆角锁体 + 锁孔）—— 与其他电脑工具图标统一为细线描边风格
        g.DrawArc(&pen, cx - 4.6f, cy - 8.0f, 9.2f, 10.4f, 180.0f, 180.0f);
        g.DrawLine(&pen, cx - 4.6f, cy - 2.8f, cx - 4.6f, cy - 1.0f);
        g.DrawLine(&pen, cx + 4.6f, cy - 2.8f, cx + 4.6f, cy - 1.0f);
        mdraw::StrokeRound(g, cx - 7.2f, cy - 1.0f, 14.4f, 10.0f, 2.8f, c, 1.5f);
        g.FillEllipse(&br, cx - 1.3f, cy + 2.2f, 2.6f, 2.6f);
        g.DrawLine(&pen, cx, cy + 4.6f, cx, cy + 6.4f);
    } else if (kind == 32) {
        // 投屏：显示器 + 屏幕内向上投送箭头 + 支架
        mdraw::StrokeRound(g, cx - 9.0f, cy - 8.0f, 18.0f, 12.5f, 2.2f, c, 1.5f);
        g.DrawLine(&pen, cx, cy + 4.5f, cx, cy + 8.2f);
        g.DrawLine(&pen, cx - 3.6f, cy + 8.2f, cx + 3.6f, cy + 8.2f);
        g.DrawLine(&pen, cx, cy - 2.8f, cx, cy + 1.6f);
        g.DrawLine(&pen, cx - 3.0f, cy + 0.2f, cx, cy - 2.8f);
        g.DrawLine(&pen, cx + 3.0f, cy + 0.2f, cx, cy - 2.8f);
    }
}
static void DrawFeatMenuRow(const DRAWITEMSTRUCT* di, const FeatRowDef& fr)
{
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    const bool sel = (di->itemState & ODS_SELECTED) != 0;
    const bool on  = FeatRowOn((UINT)fr.id);
    const bool popupRow = RowOpensPopup((UINT)fr.id);

    HBRUSH bb = CreateSolidBrush(sel ? RGB(232, 238, 248) : RGB(250, 250, 251));
    FillRect(dc, &r, bb);
    DeleteObject(bb);

    if (!g_featRowFont)
        g_featRowFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (!g_featPillFont)
        g_featPillFont = CreateFontW(-10, 0, 0, 0, FW_BOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    SetBkMode(dc, TRANSPARENT);
    RECT lr;
    if (fr.hasSwitch) {
        const float pw = 46.0f, ph = 22.0f;
        const float px = (float)r.left + 14.0f;
        const float py = (float)r.top + ((float)(r.bottom - r.top) - ph) * 0.5f;

        // 胶囊底（GDI+ 抗锯齿，圆角/圆边不再有锯齿）
        if (mdraw::Ensure()) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            mdraw::FillRound(g, px, py, pw, ph, ph * 0.5f,
                             on ? Gdiplus::Color(255, 158, 204, 42) : Gdiplus::Color(255, 104, 108, 108));
            mdraw::StrokeRound(g, px + 0.5f, py + 0.5f, pw - 1.0f, ph - 1.0f, (ph - 1.0f) * 0.5f,
                               on ? Gdiplus::Color(255, 124, 170, 24) : Gdiplus::Color(255, 78, 82, 82), 1.0f);
        }

        // ON / OFF 字样
        HGDIOBJ of = SelectObject(dc, g_featPillFont);
        RECT tr = { (int)px, (int)py, (int)(px + pw), (int)(py + ph) };
        if (on) {
            SetTextColor(dc, RGB(250, 255, 226));
            tr.left += 7; tr.right -= 18;
            DrawTextW(dc, L"ON", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        } else {
            SetTextColor(dc, RGB(206, 209, 209));
            tr.left += 18; tr.right -= 6;
            DrawTextW(dc, L"OFF", -1, &tr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        // 圆形滑块（GDI+ 抗锯齿）
        if (mdraw::Ensure()) {
            const float kr = 8.0f;
            const float kx = on ? (px + pw - kr - 3.0f) : (px + kr + 3.0f);
            const float ky = py + ph * 0.5f;
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::SolidBrush kb(Gdiplus::Color(255, 238, 240, 234));
            Gdiplus::Pen kp(on ? Gdiplus::Color(255, 86, 120, 16) : Gdiplus::Color(255, 54, 58, 58), 2.0f);
            g.FillEllipse(&kb, kx - kr, ky - kr, kr * 2.0f, kr * 2.0f);
            g.DrawEllipse(&kp, kx - kr, ky - kr, kr * 2.0f, kr * 2.0f);
        }

        // 标签（顶部功能行关闭时变灰，表示分类不可用；暂停/开机启动等独立开关行保持正常颜色）
        SelectObject(dc, g_featRowFont);
        const bool topFeat = FindFeatRow((UINT)fr.id) != nullptr;
        SetTextColor(dc, (topFeat && !on) ? RGB(166, 169, 176) : (sel ? RGB(16, 20, 28) : RGB(32, 36, 46)));
        lr = { (int)(px + pw) + 12, r.top, r.right - ((fr.hasSub || popupRow) ? 28 : 8), r.bottom };
        DrawTextW(dc, Tr(fr.label, fr.labelEn), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, of);
    } else {
        SelectObject(dc, g_featRowFont);
        const int icon = RowIconId((UINT)fr.id);
        const COLORREF txt = sel ? RGB(16, 20, 28) : RGB(32, 36, 46);
        SetTextColor(dc, txt);
        const int textRight = popupRow ? 30 : 8;      // 右侧给「弹窗」图标留出位置
        if (icon) {
            DrawRowIcon(dc, icon, r, sel ? RGB(16, 20, 28) : RGB(72, 78, 92));
            lr = { r.left + 40, r.top, r.right - textRight, r.bottom };
        } else {
            lr = { r.left + 16, r.top, r.right - textRight, r.bottom };
        }
        DrawTextW(dc, Tr(fr.label, fr.labelEn), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    // 点击后打开弹窗 / 面板的行：右侧画「弹窗」小图标（窗口框 + 右上弹出箭头）；子菜单行仍由系统画 ▶
    if (popupRow) DrawPopupMenuGlyph(dc, r, sel, fr.hasSwitch && !on);
    // 二级菜单箭头：系统对带子菜单的 owner-draw 项会自己画（▶），这里不再自绘，避免出现两个箭头
}

// 电脑工具二级菜单自绘行：与一级菜单同一字体（Microsoft YaHei UI -15px）、同样行高，前置矢量图标；截图行右侧显示快捷键
static void DrawToolMenuRow(const DRAWITEMSTRUCT* di, const ToolMenuRowDef& tr)
{
    std::wstring labelText = Tr(tr.label, tr.labelEn);
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    const bool sel = (di->itemState & ODS_SELECTED) != 0;
    HBRUSH bb = CreateSolidBrush(sel ? RGB(232, 238, 248) : RGB(250, 250, 251));
    FillRect(dc, &r, bb);
    DeleteObject(bb);
    if (!g_featRowFont)
        g_featRowFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (!g_modeFont)
        g_modeFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    SetBkMode(dc, TRANSPARENT);
    const bool dis = (di->itemState & ODS_DISABLED) != 0;
    const COLORREF tcol = dis ? RGB(162, 166, 174) : (sel ? RGB(16, 20, 28) : RGB(32, 36, 46));
    SelectObject(dc, g_featRowFont);
    SetTextColor(dc, tcol);
    DrawRowIcon(dc, tr.icon, r, dis ? RGB(178, 182, 190) : (sel ? RGB(16, 20, 28) : RGB(72, 78, 92)));
    RECT lr = { r.left + 40, r.top, r.right - 12, r.bottom };
    DrawTextW(dc, labelText.c_str(), -1, &lr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    // 勾选态（隐藏桌面图标 / 桌面搜索框）：右侧画个小勾
    if ((di->itemState & ODS_CHECKED) && mdraw::Ensure()) {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        Gdiplus::Pen ckp(Gdiplus::Color(255, 40, 120, 235), 2.0f);
        ckp.SetStartCap(Gdiplus::LineCapRound);
        ckp.SetEndCap(Gdiplus::LineCapRound);
        ckp.SetLineJoin(Gdiplus::LineJoinRound);
        const float kx = (float)r.right - 18.0f;
        const float ky = ((float)r.top + (float)r.bottom) * 0.5f;
        Gdiplus::PointF chk[3] = { { kx - 4.0f, ky }, { kx - 1.0f, ky + 3.0f }, { kx + 4.0f, ky - 4.0f } };
        g.DrawLines(&ckp, chk, 3);
    }
    if (tr.id == IDM_TOOL_SHOT) {
        const std::wstring hk = widgets::ShotHotkey();
        SelectObject(dc, g_modeFont);
        SetTextColor(dc, sel ? RGB(52, 60, 76) : RGB(120, 126, 138));
        RECT hr = { r.left + 40, r.top, r.right - 14, r.bottom };
        DrawTextW(dc, hk.c_str(), -1, &hr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    } else if (tr.id == IDM_TOOL_RECORDER) {
        SelectObject(dc, g_modeFont);
        SetTextColor(dc, sel ? RGB(52, 60, 76) : RGB(120, 126, 138));
        RECT hr = { r.left + 40, r.top, r.right - 14, r.bottom };
        DrawTextW(dc, L"Ctrl+Alt+Q", -1, &hr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    } else if (tr.id == IDM_SEARCH) {
        SelectObject(dc, g_modeFont);
        SetTextColor(dc, sel ? RGB(52, 60, 76) : RGB(120, 126, 138));
        RECT hr = { r.left + 40, r.top, r.right - 14, r.bottom };
        DrawTextW(dc, L"F3", -1, &hr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
}

static bool IsMacDesktopMode()
{
    return macbar::Visible() && g.icons.Style() == 1 && g.icons.DockOn();
}

// 桌面模式横排图标行：左边 Windows（四格蓝窗）、右边 macOS（Finder 笑脸），选中项高亮
static void DrawModeMenuRow(const DRAWITEMSTRUCT* di)
{
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    const bool sel = (di->itemState & ODS_SELECTED) != 0;
    const bool mac = IsMacDesktopMode();
    HBRUSH bg = CreateSolidBrush(RGB(250, 250, 251));
    FillRect(dc, &r, bg);
    DeleteObject(bg);
    if (!g_modeFont)
        g_modeFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    SetBkMode(dc, TRANSPARENT);

    const int gap = 8, pad = 8, top = r.top + 6;
    const int tw = (r.right - r.left - pad * 2 - gap) / 2;
    const int th = (r.bottom - r.top) - 12;
    if (mdraw::Ensure()) {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        for (int i = 0; i < 2; ++i) {
            const bool active = (i == 1) ? mac : !mac;
            const float tx = (float)(r.left + pad + i * (tw + gap)), ty = (float)top;
            const float twf = (float)tw, thf = (float)th;
            const Gdiplus::Color fill = active ? Gdiplus::Color(255, 229, 240, 255)
                                               : (sel ? Gdiplus::Color(255, 242, 245, 250) : Gdiplus::Color(255, 246, 247, 249));
            const Gdiplus::Color edge = active ? Gdiplus::Color(255, 72, 132, 238)
                                               : (sel ? Gdiplus::Color(255, 206, 214, 227) : Gdiplus::Color(255, 232, 235, 240));
            Gdiplus::GraphicsPath path;
            mdraw::AddRoundRect(path, tx + 0.5f, ty + 0.5f, twf - 1.0f, thf - 1.0f, 6.0f);
            Gdiplus::SolidBrush tb(fill);
            g.FillPath(&tb, &path);
            Gdiplus::Pen tp(edge, active ? 2.0f : 1.0f);
            g.DrawPath(&tp, &path);

            const float cx = tx + twf * 0.5f;
            const float iy = (float)top + 9.0f;
            if (i == 0) {
                // Windows：四格蓝窗
                const float s = 11.0f, gg = 3.0f;
                const float x0 = cx - s - gg * 0.5f, y0 = iy;
                Gdiplus::SolidBrush wb(Gdiplus::Color(255, 0, 120, 215));
                g.FillRectangle(&wb, x0, y0, s, s);
                g.FillRectangle(&wb, x0 + s + gg, y0, s, s);
                g.FillRectangle(&wb, x0, y0 + s + gg, s, s);
                g.FillRectangle(&wb, x0 + s + gg, y0 + s + gg, s, s);
            } else {
                // macOS：Finder 蓝底笑脸
                const float s = 27.0f;
                const float x0 = cx - s * 0.5f, y0 = iy;
                mdraw::FillRound(g, x0, y0, s, s, 6.5f, Gdiplus::Color(255, 64, 156, 255));
                mdraw::StrokeRound(g, x0 + 0.5f, y0 + 0.5f, s - 1.0f, s - 1.0f, 6.0f, Gdiplus::Color(255, 38, 130, 230), 1.0f);
                Gdiplus::SolidBrush eb(Gdiplus::Color(255, 24, 66, 124));
                g.FillEllipse(&eb, cx - 7.0f, y0 + 8.0f, 3.4f, 3.4f);
                g.FillEllipse(&eb, cx + 3.6f, y0 + 8.0f, 3.4f, 3.4f);
                Gdiplus::Pen sp(Gdiplus::Color(240, 240, 248, 255), 2.0f);
                sp.SetStartCap(Gdiplus::LineCapRound);
                sp.SetEndCap(Gdiplus::LineCapRound);
                g.DrawArc(&sp, cx - 8.5f, y0 + 9.0f, 17.0f, 12.0f, 25.0f, 130.0f);
            }
        }
        // 选中项右上角小勾
        const int ci = mac ? 1 : 0;
        const float kx = (float)(r.left + pad + ci * (tw + gap) + tw - 11);
        const float ky = (float)(top + 11);
        Gdiplus::Pen ckp(Gdiplus::Color(255, 40, 120, 235), 2.0f);
        ckp.SetStartCap(Gdiplus::LineCapRound);
        ckp.SetEndCap(Gdiplus::LineCapRound);
        ckp.SetLineJoin(Gdiplus::LineJoinRound);
        Gdiplus::PointF chk[3] = { { kx - 4.0f, ky }, { kx - 1.0f, ky + 3.0f }, { kx + 4.0f, ky - 4.0f } };
        g.DrawLines(&ckp, chk, 3);
    }
    for (int i = 0; i < 2; ++i) {
        const bool active = (i == 1) ? mac : !mac;
        RECT t = { r.left + pad + i * (tw + gap), top, r.left + pad + i * (tw + gap) + tw, top + th };
        SelectObject(dc, g_modeFont);
        SetTextColor(dc, active ? RGB(24, 70, 150) : RGB(45, 50, 60));
        RECT tr = { t.left + 2, t.bottom - 24, t.right - 2, t.bottom - 4 };
        DrawTextW(dc, i == 0 ? Tr(L"Windows 桌面", L"Windows") : Tr(L"macOS 桌面", L"macOS"), -1, &tr,
                  DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

// 菜单打开期间（WM_TIMER 运行时）缓存的每个功能行屏幕矩形：供关闭后判断点击是否落在左侧开关区
static HMENU g_menuRectSrc = nullptr;
static int   g_pendingTrayCmd = 0;        // 菜单选中命令（宿主窗口收到 WM_COMMAND 后暂存）
static volatile LONG g_trayMenuOpen = 0;  // 托盘菜单当前是否展开（供低级鼠标钩子识别胶囊点击）
static HWND  g_menuHostHwnd = nullptr;    // 当前菜单宿主窗口（钩子据此请求关闭菜单）
static RECT  g_featRowRect[kFeatRowCount] = {};
static bool  g_featRowRectOk[kFeatRowCount] = {};
static RECT  g_trayMenuRect = {};
static bool  g_trayMenuRectOk = false;
static volatile LONG g_menuCapLogged = 0;   // 本次菜单打开期间是否已打过一行「菜单矩形已捕获」日志
static RECT  g_modeRowRect = {};
static volatile LONG g_modeRowRectOk = 0;
// 「暂停壁纸动画」「开机启动」两行：整行都是开关（不在 kFeatRows 里，单独记矩形）
static RECT  g_pauseRowRect = {};
static bool  g_pauseRowRectOk = false;
static RECT  g_autoRowRect = {};
static bool  g_autoRowRectOk = false;
static HWND  g_trayMenuPopup = nullptr;     // 当前一级菜单的 #32768 窗口（开关切完后要重绘它）
static LONG  g_menuSwitchSig = -1;          // 上一次重绘时的开关状态签名（menu 线程写）

// 托盘菜单里各开关行的当前状态（按位打包）：胶囊开关切完后菜单保持展开，
// MenuHostProc 的 WM_TIMER 比较这个签名，变了就 Invalidate 一级菜单窗口 → 立刻重绘成新 ON/OFF
static LONG TrayMenuSwitchSig()
{
    LONG s = 0;
    for (int i = 0; i < kFeatRowCount; ++i)
        if (kFeatRows[i].hasSwitch && FeatRowOn((UINT)kFeatRows[i].id)) s |= (1L << i);
    if (g.paused) s |= (1L << 20);
    if (IsAutoStartEnabled()) s |= (1L << 21);
    return s;
}

// 一级托盘菜单窗口的弹出锚点（菜单左上角）：用来在 #32768 窗口里认出主菜单（二级子菜单不含该点）
static POINT g_trayMenuAnchor = {};
static volatile LONG g_trayMenuAnchorOk = 0;

static void CaptureTrayMenuRects()
{
    if (!g_menuRectSrc) return;
    // 一级托盘菜单窗口：紧贴弹出锚点的那一个 #32768（二级子菜单离锚点很远）；
    // 不能按类名随便取一个：#32768 也可能是电脑工具 / 桌面整理的二级子菜单，
    // 用子菜单窗口算功能行会把菜单项点击误判成胶囊开关。
    // 注意：不要用 PtInRect(&r, anchor) 判「包含锚点」——向上弹出（TPM_BOTTOMALIGN）时
    // 锚点正好压在菜单下边界上，而 PtInRect 对右/下边界是开区间，永远判不进去，
    // 结果整个菜单认不出来 → 胶囊开关的点击全被放过 → 「按钮都没法按」。
    struct Ctx { HWND best; RECT br; POINT anchor; bool haveAnchor; } ctx = { nullptr, {}, g_trayMenuAnchor, g_trayMenuAnchorOk != 0 };
    EnumWindows([](HWND w, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        wchar_t cls[32] = {};
        if (!GetClassNameW(w, cls, 32) || wcscmp(cls, L"#32768") != 0 || !IsWindowVisible(w)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid != GetCurrentProcessId()) return TRUE;
        RECT r = {};
        if (!GetWindowRect(w, &r) || r.right - r.left < 200) return TRUE;
        if (c->haveAnchor) {
            // 菜单贴着锚点弹出：向下展开 = 锚点在左上角，向上展开 = 锚点在左下角。
            // Windows 会按菜单内边距微调几个像素，这里给 24px 容差。
            const int tol = 24;
            const bool nearX = abs((int)c->anchor.x - (int)r.left) <= tol;
            const bool nearY = abs((int)c->anchor.y - (int)r.top) <= tol || abs((int)c->anchor.y - (int)r.bottom) <= tol;
            if (nearX && nearY) { c->best = w; c->br = r; return FALSE; }   // 贴锚点的一定是一级菜单
            return TRUE;
        }
        if (!c->best || r.left < c->br.left) { c->best = w; c->br = r; }
        return TRUE;
    }, (LPARAM)&ctx);
    if (!ctx.best) return;
    HWND pop = ctx.best;
    g_trayMenuPopup = pop;
    g_trayMenuRect = ctx.br;
    g_trayMenuRectOk = true;
    // 功能行在菜单顶部纵向排列：行高 38，无内部分隔条
    static const int kRowOff[kFeatRowCount] = { 3, 41, 79, 117, 155, 193, 231 };
    bool rectFound[kFeatRowCount] = {};
    g_pauseRowRectOk = false;
    g_autoRowRectOk = false;
    // GetMenuItemRect 的 uItem 是「从 0 开始的位置」而不是命令 ID：按位置遍历菜单项、用
    // GetMenuItemID 对上号再取矩形；万一取不到再退回固定行高估算。
    const int itemCount = g_menuRectSrc ? GetMenuItemCount(g_menuRectSrc) : 0;
    for (int pos = 0; pos < itemCount; ++pos) {
        const UINT id = (UINT)GetMenuItemID(g_menuRectSrc, pos);
        for (int i = 0; i < kFeatRowCount; ++i) {
            if (id != (UINT)kFeatRows[i].id || rectFound[i]) continue;
            RECT r = {};
            if (GetMenuItemRect(pop, g_menuRectSrc, (UINT)pos, &r) && r.right > r.left && r.bottom > r.top) {
                g_featRowRect[i] = r;
                rectFound[i] = true;
            }
        }
        if (id == (UINT)IDM_PAUSE || id == (UINT)IDM_AUTOSTART) {
            RECT r = {};
            if (GetMenuItemRect(pop, g_menuRectSrc, (UINT)pos, &r) && r.right > r.left && r.bottom > r.top) {
                if (id == (UINT)IDM_PAUSE) { g_pauseRowRect = r; g_pauseRowRectOk = true; }
                else { g_autoRowRect = r; g_autoRowRectOk = true; }
            }
        }
    }
    for (int i = 0; i < kFeatRowCount; ++i) {
        if (!rectFound[i]) {
            RECT r = {};
            r.left = g_trayMenuRect.left + 2;
            r.right = g_trayMenuRect.right - 2;
            r.top = g_trayMenuRect.top + kRowOff[i];
            r.bottom = r.top + 38;
            g_featRowRect[i] = r;
        }
        g_featRowRectOk[i] = true;
    }
    InterlockedExchange(&g_modeRowRectOk, 0);
    for (int pos = 0; pos < itemCount; ++pos) {
        if ((UINT)GetMenuItemID(g_menuRectSrc, pos) != (UINT)IDM_MODE_ROW) continue;
        RECT mr2 = {};
        if (GetMenuItemRect(pop, g_menuRectSrc, (UINT)pos, &mr2) && mr2.right > mr2.left && mr2.bottom > mr2.top) {
            g_modeRowRect = mr2;
            InterlockedExchange(&g_modeRowRectOk, 1);
        }
        break;
    }
    if (InterlockedExchange(&g_menuCapLogged, 1) == 0) {
        char b[240] = {};
        sprintf(b, "tray menu captured: rect=(%ld,%ld)-(%ld,%ld) anchor=(%ld,%ld) row0=(%ld,%ld)-(%ld,%ld) modeRow=%d",
                (long)g_trayMenuRect.left, (long)g_trayMenuRect.top, (long)g_trayMenuRect.right, (long)g_trayMenuRect.bottom,
                (long)g_trayMenuAnchor.x, (long)g_trayMenuAnchor.y,
                (long)g_featRowRect[0].left, (long)g_featRowRect[0].top,
                (long)g_featRowRect[0].right, (long)g_featRowRect[0].bottom,
                (int)InterlockedCompareExchange(&g_modeRowRectOk, 0, 0));
        LogA(b);
    }
}

static bool GetFeatRowRect(int idx, RECT& r)
{
    if (idx < 0 || idx >= kFeatRowCount || !g_featRowRectOk[idx]) return false;
    r = g_featRowRect[idx];
    return true;
}

static int FeatRowIndex(UINT id)
{
    for (int i = 0; i < kFeatRowCount; ++i) if ((UINT)kFeatRows[i].id == id) return i;
    return -1;
}

static LRESULT CALLBACK MenuHostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_MEASUREITEM) {
        MEASUREITEMSTRUCT* mi = (MEASUREITEMSTRUCT*)lp;
        if (mi && mi->itemData == (UINT_PTR)&g_modeRowTag) {
            mi->itemWidth = 248;
            mi->itemHeight = 78;
            return TRUE;
        }
        const FeatRowDef* fr = mi ? FindFeatRowByData(mi->itemData) : nullptr;
        if (!fr && mi) fr = ExtraSwitchRowByData(mi->itemData);
        if (fr) {
            mi->itemWidth = 248;
            mi->itemHeight = 38;
            return TRUE;
        }
        if (mi && FindToolRowByData(mi->itemData)) {
            mi->itemWidth = 248;
            mi->itemHeight = 38;
            return TRUE;
        }
        return FALSE;
    }
    if (msg == WM_DRAWITEM) {
        DRAWITEMSTRUCT* di = (DRAWITEMSTRUCT*)lp;
        if (di) {
            if (di->itemData == (UINT_PTR)&g_modeRowTag) { DrawModeMenuRow(di); return TRUE; }
            const FeatRowDef* fr = FindFeatRowByData(di->itemData);
            if (!fr) fr = ExtraSwitchRowByData(di->itemData);
            if (fr) { DrawFeatMenuRow(di, *fr); return TRUE; }
            if (const ToolMenuRowDef* tr = FindToolRowByData(di->itemData)) { DrawToolMenuRow(di, *tr); return TRUE; }
        }
        return FALSE;
    }
    // 菜单项被选中：Windows 把命令发到菜单宿主窗口（子菜单项 / 文字区点击都走这里）
    if (msg == WM_COMMAND) {
        const UINT id = LOWORD(wp);
        if (const FeatRowDef* fr = FindFeatRow(id)) {
            // 开关区点击由低级鼠标钩子拦截；能走到这里的都是文字区点击（关闭态忽略）
            if (FeatRowOn(id)) {
                if (id == IDM_FEAT_WALLPAPER)      g_pendingTrayCmd = IDM_WP_GALLERY;
                else if (id == IDM_FEAT_TRANSFER)  g_pendingTrayCmd = IDM_TRANSFER;
                else if (id == IDM_FEAT_NAV)       g_pendingTrayCmd = IDM_NAV;
                else if (id == IDM_FEAT_WIDGETS)   g_pendingTrayCmd = IDM_WIDGETS_PANEL;
                // 电脑工具 / 桌面整理 / 桌面宠物 都是级联子菜单：点击父行进入子菜单，子项直接返回子项命令，不再弹面板
            }
        } else if (id == IDM_MODE_ROW) {
            // 键盘回车选中图标行：切换到另一个桌面模式
            g_pendingTrayCmd = IsMacDesktopMode() ? IDM_MODE_WIN : IDM_MODE_MAC;
        } else if (id > 0) {
            g_pendingTrayCmd = (int)id;
        }
        return 0;
    }
    // 钩子拦截了胶囊开关点击：关闭当前菜单（开关命令已另行投递给主线程）
    if (msg == WM_APP + 10) {
        EndMenu();
        return 0;
    }
    if (msg == WM_MENUSELECT) {
        // 选中项变化时顺便刷新菜单窗口矩形（供开关区命中判定使用）
        CaptureTrayMenuRects();
        return 0;
    }    if (msg == WM_TIMER) {
        CaptureTrayMenuRects();
        // 胶囊开关点完后菜单不关闭：盯着开关状态，一变就把一级菜单重绘成新的 ON/OFF
        if (g_trayMenuOpen && g_trayMenuPopup && IsWindow(g_trayMenuPopup)) {
            const LONG sig = TrayMenuSwitchSig();
            if (g_menuSwitchSig < 0) g_menuSwitchSig = sig;
            else if (sig != g_menuSwitchSig) {
                g_menuSwitchSig = sig;
                InvalidateRect(g_trayMenuPopup, nullptr, FALSE);
            }
        }
        MenuHostState* st = (MenuHostState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st) {
            const bool down = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                              ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
            if (down && !st->prevDown && GetTickCount() - st->startTick > 300) {
                POINT cur = {};
                GetCursorPos(&cur);
                MenuHitCtx c = { GetCurrentProcessId(), cur, false };
                EnumWindows(MenuHitProc, (LPARAM)&c);
                if (!c.inside) EndMenu();   // 菜单万一没拿到前台、点别处收不到消息：兜底关掉
            }
            st->prevDown = down;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI MenuThreadProc(LPVOID param)
{
    MenuJob* job = (MenuJob*)param;

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = MenuHostProc;
    wc.hInstance     = g.inst;
    wc.lpszClassName = L"WallMotionMenuHost";
    RegisterClassExW(&wc);

    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW, L"WallMotionMenuHost", L"", WS_POPUP,
                                0, 0, 1, 1, nullptr, nullptr, g.inst, nullptr);
    int cmd = 0;
    if (host) {
        HMENU menu = (job->kind == 0) ? BuildTrayMenu() : BuildWallpaperMenu();

        // 菜单位置：贴着鼠标，并保证整块菜单落在显示器工作区内（不跑到屏幕外）
        POINT pt = job->pt;
        HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi = { sizeof(mi) };
        RECT wa = { 0, 0, g.width, g.height };
        if (GetMonitorInfoW(mon, &mi)) wa = mi.rcWork;
        const int menuW = (job->kind == 0) ? 300 : 380;
        const int menuH = (job->kind == 0) ? 580 : 340;
        if (pt.x + menuW > wa.right) pt.x = wa.right - menuW;
        if (pt.x < wa.left) pt.x = wa.left;
        bool upward = job->fromTop ? false : (pt.y + menuH > wa.bottom);
        if (upward) {
            if (pt.y > wa.bottom) pt.y = wa.bottom;
        } else {
            if (pt.y + menuH > wa.bottom) pt.y = wa.bottom - menuH;
        }
        if (pt.y < wa.top) pt.y = wa.top;

        MenuHostState st = { false, GetTickCount() };
        SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&st);
        SetForegroundWindow(host);
        for (int i = 0; i < kFeatRowCount; ++i) { g_featRowRectOk[i] = false; g_featRowRect[i] = {}; }
        InterlockedExchange(&g_modeRowRectOk, 0);
        g_trayMenuRectOk = false;
        g_pauseRowRectOk = false;
        g_autoRowRectOk = false;
        g_trayMenuPopup = nullptr;
        g_menuSwitchSig = -1;
        InterlockedExchange(&g_menuCapLogged, 0);
        g_menuRectSrc = menu;
        g_pendingTrayCmd = 0;
        g_menuHostHwnd = host;
        g_trayMenuAnchor = pt;                 // 菜单左上角：CaptureTrayMenuRects 用它区分一级菜单和二级子菜单
        InterlockedExchange(&g_trayMenuAnchorOk, 1);
        SetTimer(host, 1, 40, nullptr);
        InterlockedExchange(&g_trayMenuOpen, 1);
        const UINT flags = TPM_RETURNCMD | TPM_RIGHTBUTTON | (upward ? TPM_BOTTOMALIGN : TPM_TOPALIGN);
        cmd = (int)TrackPopupMenu(menu, flags, pt.x, pt.y, 0, host, nullptr);
        InterlockedExchange(&g_trayMenuOpen, 0);
        InterlockedExchange(&g_trayMenuAnchorOk, 0);
        KillTimer(host, 1);
        PostMessageW(host, WM_NULL, 0, 0);
        g_menuHostHwnd = nullptr;
        g_menuRectSrc = nullptr;
        if (cmd <= 0) { cmd = g_pendingTrayCmd; g_pendingTrayCmd = 0; }
        if (cmd == IDM_MODE_ROW) cmd = IsMacDesktopMode() ? IDM_MODE_WIN : IDM_MODE_MAC;
        // 功能开关行文字区点击：映射为原功能入口 / 桌面弹窗页面
        if (cmd > 0 && job->kind == 0) {
            if (cmd == IDM_FEAT_WALLPAPER)      cmd = IDM_WP_GALLERY;
            else if (cmd == IDM_FEAT_TRANSFER)  cmd = IDM_TRANSFER;
            else if (cmd == IDM_FEAT_NAV)       cmd = IDM_NAV;
            else if (cmd == IDM_FEAT_WIDGETS)   cmd = IDM_WIDGETS_PANEL;
            // 电脑工具 / 桌面整理 / 桌面宠物 是级联子菜单，点击其子项会直接返回子项命令；父行本身不映射为面板
            // IDM_PAUSE 直接交给主线程切换暂停/播放，不再打开暂停面板
        }
        DestroyMenu(menu);
        DestroyWindow(host);
    }

    if (cmd > 0 && g.trayHost) {
        if (job->kind == 0) PostMessageW(g.trayHost, WM_COMMAND, (WPARAM)cmd, 0);
        else                PostMessageW(g.trayHost, WM_APP + 78, (WPARAM)cmd, 0);
    }
    InterlockedExchange(&g_menuBusy, 0);
    delete job;
    return 0;
}

static void OpenMenuAsync(int kind, bool fromTop)
{
    if (InterlockedCompareExchange(&g_menuBusy, 1, 0) != 0) return;   // 已经有一个菜单开着
    POINT pt = {};
    GetCursorPos(&pt);
    MenuJob* job = new MenuJob{ kind, fromTop, pt };
    HANDLE th = CreateThread(nullptr, 0, MenuThreadProc, job, 0, nullptr);
    if (th) { CloseHandle(th); return; }
    delete job;
    InterlockedExchange(&g_menuBusy, 0);
}

static void ShowTrayMenu(bool fromTop = false) { OpenMenuAsync(0, fromTop); }
static void ShowWallpaperMenu() { wpgal::Open(); }   // 顶部菜单栏「壁纸」：直接弹出桌面壁纸选择器

static void OnMacBarClick(int action)
{
    if (action == macbar::ACTION_LAUNCHPAD)      g.icons.OpenLaunchpad();
    else if (action == macbar::ACTION_MENU)      ShowTrayMenu(true);   // 从右上角状态图标点出，向下展开
    else if (action == macbar::ACTION_QUIT)      g.running = false;
    else if (action == macbar::ACTION_HELP)      ShowHelpBox();
    else if (action == macbar::ACTION_ABOUT)     ShowAboutWindow();
    else if (action == macbar::ACTION_SEARCH)    dwsearch::OpenWindow(g.inst, nullptr);
    else if (action == macbar::ACTION_RESCAN)    g.icons.Refresh(g.renderer.Device(), g.width, g.height);
    else if (action == macbar::ACTION_TIDY)      g.icons.Organize();
    else if (action == macbar::ACTION_TOGGLE_DOCK) g.icons.SetDockOn(!g.icons.DockOn());
    else if (action == macbar::ACTION_WALLPAPER)   ShowWallpaperMenu();
}

// 输入框弹窗（无 .rc 资源）：自绘圆角卡片 + 圆角输入框 + 主次按钮，回车确定 / Esc 取消
static std::wstring g_rnResult;
static bool g_rnAccept = false;
static WNDPROC g_rnEditProc = nullptr;
static HWND g_rnEdit = nullptr;
static HFONT g_rnFont = nullptr;
static HFONT g_rnFTitle = nullptr, g_rnFEdit = nullptr, g_rnFBtn = nullptr, g_rnFBtnBold = nullptr, g_rnFSmall = nullptr;
static std::wstring g_rnTitle = L"重命名整理框";
static std::wstring g_rnLabel = L"整理框名称";
static RECT g_rnRcOk{}, g_rnRcCancel{}, g_rnRcClose{};
static int g_rnHover = 0, g_rnPress = 0;   // 0 无 / 1 关闭 / 2 确定 / 3 取消
static bool g_rnTrack = false;
static const int kRnW = 420, kRnH = 214;

// 文本输入框（EDIT）的右键菜单：撤销 / 剪切 / 复制 / 粘贴 / 全选。
// 标准 EDIT 控件自己不带右键菜单（桌面上重命名输入框以前右键毫无反应，「右键复制粘贴文字」用不了）。
static volatile LONG g_editCtxMenuOpen = 0;   // 菜单展开中：重命名框的「点别处即提交 / 抢焦点」定时器暂停

void WmShowTextEditMenu(HWND edit, POINT screenPt)
{
    if (!edit || !IsWindow(edit)) return;
    DWORD selStart = 0, selEnd = 0;
    SendMessageW(edit, EM_GETSEL, (WPARAM)&selStart, (LPARAM)&selEnd);
    const bool hasSel   = selEnd > selStart;
    const bool canUndo  = SendMessageW(edit, EM_CANUNDO, 0, 0) != 0;
    const bool hasText  = GetWindowTextLengthW(edit) > 0;
    const bool canPaste = IsClipboardFormatAvailable(CF_UNICODETEXT) || IsClipboardFormatAvailable(CF_TEXT);

    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING | (canUndo ? 0 : MF_GRAYED), 1, Tr(L"撤销(&U)", L"Undo(&U)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (hasSel ? 0 : MF_GRAYED), 2, Tr(L"剪切(&T)", L"Cut(&T)"));
    AppendMenuW(m, MF_STRING | (hasSel ? 0 : MF_GRAYED), 3, Tr(L"复制(&C)", L"Copy(&C)"));
    AppendMenuW(m, MF_STRING | (canPaste ? 0 : MF_GRAYED), 4, Tr(L"粘贴(&P)", L"Paste(&P)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (hasText ? 0 : MF_GRAYED), 5, Tr(L"全选(&A)", L"Select All(&A)"));

    HWND owner = GetAncestor(edit, GA_ROOT);
    if (!owner) owner = edit;
    InterlockedExchange(&g_editCtxMenuOpen, 1);
    SetForegroundWindow(owner);
    const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, screenPt.x, screenPt.y, 0, owner, nullptr);
    PostMessageW(owner, WM_NULL, 0, 0);
    DestroyMenu(m);
    InterlockedExchange(&g_editCtxMenuOpen, 0);

    if (cmd == 1)      SendMessageW(edit, WM_UNDO, 0, 0);
    else if (cmd == 2) SendMessageW(edit, WM_CUT, 0, 0);
    else if (cmd == 3) SendMessageW(edit, WM_COPY, 0, 0);
    else if (cmd == 4) SendMessageW(edit, WM_PASTE, 0, 0);
    else if (cmd == 5) SendMessageW(edit, EM_SETSEL, 0, -1);
    if (IsWindow(edit)) SetFocus(edit);
    {
        char db[128];
        sprintf_s(db, sizeof(db), "edit ctx menu: cmd=%d len=%d", cmd, (int)GetWindowTextLengthW(edit));
        LogA(db);
    }
}

// 子类化 EDIT 的统一入口：右键（松开）或 WM_CONTEXTMENU → 弹 WmShowTextEditMenu
static bool HandleEditContextMenuMsg(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m != WM_RBUTTONUP && m != WM_CONTEXTMENU) return false;
    POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
    if (m == WM_CONTEXTMENU) {
        if (pt.x == -1 && pt.y == -1) {          // 键盘菜单键：贴着输入框底部弹
            RECT rc = {};
            GetWindowRect(h, &rc);
            pt.x = rc.left + 8;
            pt.y = rc.bottom - 2;
        }
    } else {
        ClientToScreen(h, &pt);                  // WM_RBUTTONUP 是客户区坐标
    }
    WmShowTextEditMenu(h, pt);
    return true;
}

static LRESULT CALLBACK RenameEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (HandleEditContextMenuMsg(h, m, w, l)) return 0;
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) { PostMessageW(GetParent(h), WM_COMMAND, 1, 0); return 0; }
        if (w == VK_ESCAPE) { PostMessageW(GetParent(h), WM_COMMAND, 2, 0); return 0; }
    }
    return CallWindowProcW(g_rnEditProc, h, m, w, l);
}

static void RnFillRound(HDC dc, int x0, int y0, int x1, int y1, int r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, x0, y0, x1, y1, r, r);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(b);
}

static void RnButton(HDC dc, const RECT& r, const wchar_t* text, bool primary,
                     bool hover, bool press, HFONT font)
{
    COLORREF fill, edge, txt;
    if (primary) {
        fill = press ? RGB(32, 136, 88) : (hover ? RGB(52, 176, 120) : RGB(40, 158, 104));
        edge = fill;
        txt  = RGB(255, 255, 255);
    } else {
        fill = press ? RGB(230, 236, 245) : (hover ? RGB(242, 246, 252) : RGB(255, 255, 255));
        edge = hover ? RGB(140, 176, 232) : RGB(206, 214, 226);
        txt  = RGB(48, 56, 70);
    }
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
    RECT tr = r;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, txt);
    HGDIOBJ of = SelectObject(dc, font);
    DrawTextW(dc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
}

static int RnHit(POINT p)
{
    if (PtInRect(&g_rnRcClose, p)) return 1;
    if (PtInRect(&g_rnRcOk, p)) return 2;
    if (PtInRect(&g_rnRcCancel, p)) return 3;
    return 0;
}

static void RnPaint(HWND hwnd)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, kRnW, kRnH);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    const COLORREF kBorder = RGB(214, 221, 232);
    const COLORREF kText   = RGB(28, 34, 46);
    const COLORREF kDim    = RGB(118, 128, 144);
    const COLORREF kAccent = RGB(40, 158, 104);

    // 圆角卡片底 + 1px 描边
    RnFillRound(mem, 0, 0, kRnW, kRnH, 16, kBorder);
    RnFillRound(mem, 1, 1, kRnW - 1, kRnH - 1, 15, RGB(250, 251, 253));

    // 标题
    RECT tr = { 26, 16, kRnW - 60, 46 };
    SelectObject(mem, g_rnFTitle);
    SetTextColor(mem, kText);
    DrawTextW(mem, g_rnTitle.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 关闭 ×
    if (g_rnHover == 1)
        RnFillRound(mem, g_rnRcClose.left - 2, g_rnRcClose.top - 2,
                    g_rnRcClose.right + 2, g_rnRcClose.bottom + 2, 8, RGB(236, 240, 247));
    SelectObject(mem, g_rnFBtn);
    SetTextColor(mem, g_rnHover == 1 ? kText : RGB(150, 160, 176));
    tr = g_rnRcClose;
    DrawTextW(mem, L"×", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 标签
    tr = { 26, 62, kRnW - 52, 82 };
    SelectObject(mem, g_rnFSmall);
    SetTextColor(mem, kDim);
    DrawTextW(mem, g_rnLabel.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 输入框外框（聚焦时绿色高亮）
    const bool focused = (GetFocus() == g_rnEdit);
    RnFillRound(mem, 24, 88, kRnW - 24, 128, 10, focused ? kAccent : RGB(206, 214, 226));
    RnFillRound(mem, 25, 89, kRnW - 25, 127, 9, RGB(255, 255, 255));

    // 提示
    tr = { 26, 138, kRnW - 52, 156 };
    SelectObject(mem, g_rnFSmall);
    SetTextColor(mem, RGB(150, 160, 176));
    DrawTextW(mem, Tr(L"按 Enter 确定 · Esc 取消", L"Press Enter to confirm · Esc to cancel"), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 主次按钮
    RnButton(mem, g_rnRcCancel, Tr(L"取消", L"Cancel"), false, g_rnHover == 3, g_rnPress == 3, g_rnFBtn);
    RnButton(mem, g_rnRcOk, Tr(L"确定", L"OK"), true, g_rnHover == 2, g_rnPress == 2, g_rnFBtnBold);

    BitBlt(dc, 0, 0, kRnW, kRnH, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static LRESULT CALLBACK RenameWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        g_rnHover = g_rnPress = 0;
        g_rnTrack = false;
        g_rnFTitle   = CreateFontW(-19, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_rnFEdit    = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_rnFBtn     = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_rnFBtnBold = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_rnFSmall   = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        g_rnFont = g_rnFEdit;
        g_rnRcClose  = { kRnW - 44, 10, kRnW - 14, 40 };
        g_rnRcOk     = { kRnW - 24 - 96, kRnH - 54, kRnW - 24, kRnH - 18 };
        g_rnRcCancel = { g_rnRcOk.left - 12 - 88, kRnH - 54, g_rnRcOk.left - 12, kRnH - 18 };
        g_rnEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                   36, 95, kRnW - 72, 26, h, (HMENU)100, g.inst, nullptr);
        if (g_rnEdit) {
            if (g_rnFEdit) SendMessageW(g_rnEdit, WM_SETFONT, (WPARAM)g_rnFEdit, TRUE);
            SendMessageW(g_rnEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
            SetWindowTextW(g_rnEdit, g_rnResult.c_str());
            SendMessageW(g_rnEdit, EM_SETSEL, 0, -1);
            g_rnEditProc = (WNDPROC)SetWindowLongPtrW(g_rnEdit, GWLP_WNDPROC, (LONG_PTR)RenameEditProc);
        }
        HRGN rgn = CreateRoundRectRgn(0, 0, kRnW + 1, kRnH + 1, 16, 16);
        SetWindowRgn(h, rgn, TRUE);
        SetTimer(h, 1, 80, nullptr);   // 刷新输入框聚焦描边
        SetFocus(g_rnEdit);
        return 0;
    }
    case WM_TIMER:
        if (w == 1) InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_PAINT:
        RnPaint(h);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetTextColor(dc, RGB(28, 34, 46));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (!g_rnTrack) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
            g_rnTrack = true;
        }
        const int hv = RnHit(p);
        if (hv != g_rnHover) { g_rnHover = hv; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_rnTrack = false;
        if (g_rnHover) { g_rnHover = 0; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        g_rnPress = RnHit(p);
        if (g_rnPress) InvalidateRect(h, nullptr, FALSE);
        SetFocus(g_rnEdit);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        const int id = RnHit(p);
        const int pressed = g_rnPress;
        g_rnPress = 0;
        if (id && id == pressed) {
            if (id == 2) {
                wchar_t buf[128] = {};
                if (g_rnEdit) GetWindowTextW(g_rnEdit, buf, 128);
                g_rnResult = buf;
                g_rnAccept = true;
                DestroyWindow(h);
            } else {
                g_rnAccept = false;
                DestroyWindow(h);
            }
        } else InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR: {
        POINT p = {};
        GetCursorPos(&p);
        ScreenToClient(h, &p);
        if (RnHit(p)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    }
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &p);
        if (p.y < 54 && !PtInRect(&g_rnRcClose, p)) return HTCAPTION;   // 顶部标题区可拖动
        return HTCLIENT;
    }
    case WM_COMMAND:
        if (LOWORD(w) == 1) {
            wchar_t buf[128] = {};
            if (g_rnEdit) GetWindowTextW(g_rnEdit, buf, 128);
            g_rnResult = buf;
            g_rnAccept = true;
            DestroyWindow(h);
        } else if (LOWORD(w) == 2) {
            g_rnAccept = false;
            DestroyWindow(h);
        }
        return 0;
    case WM_KEYDOWN:
        if (w == VK_ESCAPE) { g_rnAccept = false; DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE:
        g_rnAccept = false;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        if (g_rnFTitle)   DeleteObject(g_rnFTitle);
        if (g_rnFEdit)    DeleteObject(g_rnFEdit);
        if (g_rnFBtn)     DeleteObject(g_rnFBtn);
        if (g_rnFBtnBold) DeleteObject(g_rnFBtnBold);
        if (g_rnFSmall)   DeleteObject(g_rnFSmall);
        g_rnFTitle = g_rnFEdit = g_rnFBtn = g_rnFBtnBold = g_rnFSmall = nullptr;
        g_rnFont = nullptr;
        g_rnEdit = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool PromptText(HWND owner, const wchar_t* title, const wchar_t* label,
                       const std::wstring& initial, std::wstring& out, bool allowEmpty = false)
{
    static bool clsReg = false;
    if (!clsReg) {
        clsReg = true;
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc   = RenameWndProc;
        wc.hInstance     = g.inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"DynamicWallpaperRename";
        RegisterClassExW(&wc);
    }
    g_rnTitle = title;
    g_rnLabel = label;
    g_rnResult = initial;
    g_rnAccept = false;
    POINT pt = {};
    GetCursorPos(&pt);
    int x = pt.x - kRnW / 2, y = pt.y - kRnH / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"DynamicWallpaperRename", g_rnTitle.c_str(),
                             WS_POPUP | WS_VISIBLE, x, y, kRnW, kRnH, owner, nullptr, g.inst, nullptr);
    if (!h) return false;
    SetForegroundWindow(h);
    if (g_rnEdit) SetFocus(g_rnEdit);

    MSG msg;
    while (IsWindow(h) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (!g_rnAccept) return false;
    if (!allowEmpty && g_rnResult.empty()) return false;
    out = g_rnResult;
    return true;
}

static bool PromptFenceRename(HWND owner, const std::wstring& oldName, std::wstring& out)
{
    return PromptText(owner, Tr(L"重命名整理框", L"Rename Group"), Tr(L"整理框名称", L"Group Name"), oldName, out);
}

// ---------------------------------------------------------------- F2 桌面图标内联重命名
// 自绘桌面模式下图标不是 explorer 的真图标，按 F2 重命名要由本程序完成：
// 在图标标签位置弹出一个贴着图标的小输入框（真正的 EDIT 控件，中文输入法正常），
// 回车 / 失焦 / 点别处 = 确定，Esc = 取消。真桌面分层模式不接管（图标在 explorer，F2 用系统原生重命名）。
static HWND      g_irEdit = nullptr;
static WNDPROC   g_irEditProc = nullptr;
static bool      g_irAccept = false;
static bool      g_irDone = false;
static std::wstring g_irResult;
static std::wstring g_irInitial;
static int       g_irSelEnd = 0;
static int       g_irW = 200;
static int       g_irH = 20;
static bool      g_irLbPrev = false;
static HFONT     g_irFont = nullptr;

static void IrFinish(HWND h, bool accept)
{
    if (g_irDone) return;
    g_irDone = true;
    g_irAccept = accept;
    if (accept && g_irEdit) {
        wchar_t buf[512] = {};
        GetWindowTextW(g_irEdit, buf, 512);
        g_irResult = buf;
    }
    if (h && IsWindow(h)) DestroyWindow(h);
}

static LRESULT CALLBACK IrEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (HandleEditContextMenuMsg(h, m, w, l)) return 0;   // 右键：剪切/复制/粘贴/全选（重命名时改名字）
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) { IrFinish(GetParent(h), true); return 0; }
        if (w == VK_ESCAPE) { IrFinish(GetParent(h), false); return 0; }
    } else if (m == WM_KILLFOCUS) {
        // 焦点离开（点了别的地方）：和 Windows 一样按「确定」提交；延后一拍再销毁，避免在焦点切换途中拆窗口
        // 右键菜单展开期间（焦点可能临时离开输入框）不算「点了别处」，否则菜单还没选就把重命名框关掉了
        if (!InterlockedCompareExchange(&g_editCtxMenuOpen, 0, 0)) {
            HWND p = GetParent(h);
            if (p) PostMessageW(p, WM_APP + 3, 0, 0);
        }
    }
    return CallWindowProcW(g_irEditProc, h, m, w, l);
}

static void IrForceFocus(HWND h)
{
    if (!h || !IsWindow(h)) return;
    HWND fg = GetForegroundWindow();
    if (fg == h) {
        if (g_irEdit) SetFocus(g_irEdit);
        return;
    }
    const DWORD me = GetCurrentThreadId();
    const DWORD tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    if (tid && tid != me) AttachThreadInput(me, tid, TRUE);
    BringWindowToTop(h);
    SetForegroundWindow(h);
    SetActiveWindow(h);
    if (g_irEdit) SetFocus(g_irEdit);
    if (tid && tid != me) AttachThreadInput(me, tid, FALSE);
}

static LRESULT CALLBACK IrWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        // 字体 / 字号和桌面图标名称贴图一致（Microsoft YaHei UI 12px）：输入框里的字和原标签一样大
        g_irFont = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                               ANTIALIASED_QUALITY, 0, L"Microsoft YaHei UI");
        g_irEdit = CreateWindowExW(0, L"EDIT", g_irInitial.c_str(),
                                   WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                   1, 1, g_irW - 2, g_irH - 2, h, (HMENU)101, g.inst, nullptr);
        if (g_irEdit) {
            if (g_irFont) SendMessageW(g_irEdit, WM_SETFONT, (WPARAM)g_irFont, TRUE);
            SendMessageW(g_irEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELONG(2, 2));
            g_irEditProc = (WNDPROC)SetWindowLongPtrW(g_irEdit, GWLP_WNDPROC, (LONG_PTR)IrEditProc);
            const int len = (int)g_irInitial.size();
            const int se = (g_irSelEnd >= 0 && g_irSelEnd <= len) ? g_irSelEnd : len;
            SendMessageW(g_irEdit, EM_SETSEL, 0, se);
        }
        SetTimer(h, 1, 30, nullptr);
        return 0;
    }
    case WM_TIMER: {
        // 右键菜单展开中：既不算「点了别处提交」，也别抢焦点/把菜单顶掉
        if (InterlockedCompareExchange(&g_editCtxMenuOpen, 0, 0)) {
            g_irLbPrev = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
            return 0;
        }
        // 鼠标按到输入框外面 = 和 Windows 一样提交（我们的覆盖层是 NOACTIVATE，点桌面不会自动移走焦点）
        const bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (down && !g_irLbPrev) {
            POINT p = {};
            GetCursorPos(&p);
            RECT rc = {};
            GetWindowRect(h, &rc);
            if (!PtInRect(&rc, p)) { IrFinish(h, true); return 0; }
        }
        g_irLbPrev = down;
        // 万一窗口没抢到前台，焦点落不到输入框：持续尝试
        if (GetForegroundWindow() != h && g_irEdit && GetFocus() != g_irEdit) IrForceFocus(h);
        return 0;
    }
    case WM_APP + 3:
        IrFinish(h, true);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc = {};
        GetClientRect(h, &rc);
        // 原桌面重命名框：白底 + 1px 细灰边框（和 Windows 资源管理器在图标文字上的改名框一致）
        HBRUSH br = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &rc, br);
        DeleteObject(br);
        HPEN pen = CreatePen(PS_SOLID, 1, RGB(120, 130, 144));
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 0, 0, rc.right, rc.bottom);
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(pen);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetTextColor(dc, RGB(20, 24, 32));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    case WM_CLOSE:
        IrFinish(h, false);
        return 0;
    case WM_DESTROY:
        KillTimer(h, 1);
        if (g_irFont) { DeleteObject(g_irFont); g_irFont = nullptr; }
        g_irEdit = nullptr;
        g_irEditProc = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static bool PromptIconRename(HWND owner, const std::wstring& initial, int selEnd,
                             int x, int y, int w, int hgt, std::wstring& out)
{
    static bool clsReg = false;
    if (!clsReg) {
        clsReg = true;
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc   = IrWndProc;
        wc.hInstance     = g.inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_IBEAM);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"DynamicWallpaperInlineRename";
        RegisterClassExW(&wc);
    }
    g_irInitial = initial;
    g_irSelEnd = selEnd;
    g_irResult.clear();
    g_irAccept = false;
    g_irDone = false;
    g_irLbPrev = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;   // 打开前的按下不算「点别处」
    g_irW = w;
    g_irH = hgt;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (x < 2) x = 2;
    if (y < 2) y = 2;
    if (x + g_irW > sw - 2) x = sw - 2 - g_irW;
    if (y + g_irH > sh - 2) y = sh - 2 - g_irH;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"DynamicWallpaperInlineRename",
                             L"", WS_POPUP | WS_VISIBLE, x, y, g_irW, g_irH,
                             owner, nullptr, g.inst, nullptr);
    if (!h) return false;
    IrForceFocus(h);
    MSG msg;
    while (IsWindow(h) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (!g_irAccept) return false;
    out = g_irResult;
    return true;
}

// F2 / 单击已选中图标名称 / 右键菜单「重命名」：贴着图标标签弹出内联输入框，回车确定。
// ri < 0 时取当前键盘焦点项（在选中组内），否则首个选中项。
static void RenameSelectedDesktopIcon(int ri = -1)
{
    if (g.icons.NativeDesktop()) return;
    if (ri < 0 || ri >= g.icons.Count()) ri = g.icons.SelectedOrFocused();
    if (ri < 0 || ri >= g.icons.Count()) return;
    if (!g.icons.CanRenameItem(ri)) {
        LogA("desktop rename: system namespace icon cannot be renamed");
        MessageBeep(MB_OK);
        return;
    }
    const std::wstring oldDisplay = g.icons.ItemName(ri);
    // 选中基名（不含扩展名）：直接打字替换名字、扩展名留着 —— 和资源管理器一致
    int selEnd = (int)oldDisplay.size();
    if (!g.icons.ItemIsFolder(ri) && !g.icons.ItemIsShortcut(ri)) {
        const size_t dot = oldDisplay.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) selEnd = (int)dot;
    }

    const float ix = g.icons.ItemX(ri), iy = g.icons.ItemY(ri);
    const float cw = (float)g.icons.GridW();
    POINT origin = LayerOrigin();
    int bx, by, bw, bh;
    RECT lr = {};
    if (g.icons.ItemLabelRect(ri, lr)) {
        // 原桌面式：输入框直接盖在图标名称文字上 —— 和标签同位置、同宽、同字号，原地改字
        // （ItemLabelRect 是图层坐标，加图层原点到屏幕坐标；左右上下各多 1px 把标签贴图完整盖住）
        bw = (int)(lr.right - lr.left) + 2;
        bh = (int)(lr.bottom - lr.top) + 2;
        if (bw < 40) bw = 40;          // 太短的名字（如「1」）留出可用的输入宽度，仍居中对齐图标
        if (bh < 20) bh = 20;
        bx = (int)(origin.x + (lr.left + lr.right) * 0.5f - bw * 0.5f);
        by = (int)origin.y + (int)lr.top - 1;
    } else {
        bw = (int)cw + 96;
        if (bw < 160) bw = 160;
        if (bw > 280) bw = 280;
        bh = 22;
        bx = (int)(origin.x + ix + cw * 0.5f - bw * 0.5f);
        by = (int)(origin.y + iy + 60.0f);
    }

    std::wstring text = oldDisplay;
    for (;;) {
        std::wstring nm;
        g.icons.SetRenaming(ri);       // 期间不画该图标原标签（由白底输入框原地盖住）
        const bool ok = PromptIconRename(g.hwnd, text, selEnd, bx, by, bw, bh, nm);
        g.icons.SetRenaming(-1);
        if (!ok) return;
        if (nm == oldDisplay) return;
        std::wstring err;
        if (g.icons.RenameItem(ri, nm, err)) {
            LogA("desktop rename ok");
            g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
            return;
        }
        MessageBoxW(g.hwnd, err.c_str(), Tr(L"重命名失败", L"Rename Failed"), MB_OK | MB_ICONWARNING | MB_TOPMOST);
        text = nm;
        selEnd = (int)nm.size();
        if (g.icons.ItemLabelRect(ri, lr)) {     // 失败重试仍贴在文字上
            bw = (int)(lr.right - lr.left) + 2;
            bh = (int)(lr.bottom - lr.top) + 2;
            if (bw < 40) bw = 40;
            if (bh < 20) bh = 20;
            bx = (int)(origin.x + (lr.left + lr.right) * 0.5f - bw * 0.5f);
            by = (int)origin.y + (int)lr.top - 1;
        }
    }
}

// 自绘桌面：原生右键菜单里点「重命名」→ shell 菜单线程回调这里（icons.cpp），
// 投递回主线程弹内联重命名框（菜单线程不能直接跑模态输入框）
void DesktopUiRequestRename(int idx)
{
    if (g.trayHost) PostMessageW(g.trayHost, WM_APP + 84, (WPARAM)idx, 0);
}

// 右键“格子”（整理框）上的菜单：菜单在后台线程弹出（TrackPopupMenu 模态，不能在主线程阻塞），
// 选中项 PostMessage 回主线程执行。
static bool TidyRealDesktopIcons();

// ---------------------------------------------------------------- 方案 A：自动归类规则对话框 + 文件夹门户选择
enum { RULE_BTN_OK = 1, RULE_BTN_CANCEL = 2 };
struct RuleInput { std::wstring target, exts, keywords; long long minBytes = 0; int maxAgeDays = 0; };
static bool g_ruleAccept = false;
static std::wstring g_ruleInit[5];
static std::wstring g_ruleOut[5];
static WNDPROC g_ruleEditProc = nullptr;
static HWND g_ruleEdits[5] = {};
static HFONT g_ruleFont = nullptr;

static LRESULT CALLBACK RuleEditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_KEYDOWN) {
        if (w == VK_RETURN) { PostMessageW(GetParent(h), WM_COMMAND, RULE_BTN_OK, 0); return 0; }
        if (w == VK_ESCAPE) { PostMessageW(GetParent(h), WM_COMMAND, RULE_BTN_CANCEL, 0); return 0; }
    }
    return CallWindowProcW(g_ruleEditProc, h, m, w, l);
}

static LRESULT CALLBACK RuleWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        g_ruleFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                 CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        const wchar_t* kLabels[5] = {
            Tr(L"目标整理框名称（不存在会自动新建）", L"Target group name (created if missing)"),
            Tr(L"扩展名（分号分隔，如 jpg;png;psd；留空 = 不限）", L"Extensions (semicolon-separated, e.g. jpg;png;psd; empty = any)"),
            Tr(L"文件名关键词（分号或逗号分隔；留空 = 不限）", L"Filename keywords (semicolon or comma separated; empty = any)"),
            Tr(L"最小文件大小 MB（0 = 不限）", L"Minimum size in MB (0 = any)"),
            Tr(L"最近修改天数（0 = 不限）", L"Modified within N days (0 = any)")
        };
        for (int i = 0; i < 5; ++i) {
            const int y = 12 + i * 58;
            HWND lab = CreateWindowExW(0, L"STATIC", kLabels[i], WS_CHILD | WS_VISIBLE, 18, y, 432, 20, h, nullptr, nullptr, nullptr);
            g_ruleEdits[i] = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", g_ruleInit[i].c_str(),
                                             WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 18, y + 21, 432, 26, h,
                                             (HMENU)(INT_PTR)(300 + i), nullptr, nullptr);
            if (g_ruleFont) {
                SendMessageW(lab, WM_SETFONT, (WPARAM)g_ruleFont, TRUE);
                SendMessageW(g_ruleEdits[i], WM_SETFONT, (WPARAM)g_ruleFont, TRUE);
            }
        }
        HWND ok = CreateWindowExW(0, L"BUTTON", Tr(L"确定", L"OK"), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 292, 310, 74, 28, h, (HMENU)RULE_BTN_OK, nullptr, nullptr);
        HWND cancel = CreateWindowExW(0, L"BUTTON", Tr(L"取消", L"Cancel"), WS_CHILD | WS_VISIBLE, 376, 310, 74, 28, h, (HMENU)RULE_BTN_CANCEL, nullptr, nullptr);
        if (g_ruleFont) {
            SendMessageW(ok, WM_SETFONT, (WPARAM)g_ruleFont, TRUE);
            SendMessageW(cancel, WM_SETFONT, (WPARAM)g_ruleFont, TRUE);
        }
        g_ruleEditProc = (WNDPROC)SetWindowLongPtrW(g_ruleEdits[0], GWLP_WNDPROC, (LONG_PTR)RuleEditProc);
        for (int i = 1; i < 5; ++i)
            SetWindowLongPtrW(g_ruleEdits[i], GWLP_WNDPROC, (LONG_PTR)RuleEditProc);
        SetFocus(g_ruleEdits[0]);
        SendMessageW(g_ruleEdits[0], EM_SETSEL, 0, -1);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(w) == RULE_BTN_OK) {
            for (int i = 0; i < 5; ++i) {
                wchar_t buf[512] = {};
                GetWindowTextW(g_ruleEdits[i], buf, 512);
                g_ruleOut[i] = buf;
            }
            g_ruleAccept = true;
            DestroyWindow(h);
        } else if (LOWORD(w) == RULE_BTN_CANCEL) {
            g_ruleAccept = false;
            DestroyWindow(h);
        }
        return 0;
    case WM_CLOSE:
        g_ruleAccept = false;
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_ruleFont) { DeleteObject(g_ruleFont); g_ruleFont = nullptr; }
        for (int i = 0; i < 5; ++i) g_ruleEdits[i] = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static std::wstring FormatMB(long long bytes)
{
    if (bytes <= 0) return L"0";
    const double mb = (double)bytes / 1048576.0;
    wchar_t b[64] = {};
    if (mb >= 0.001) swprintf_s(b, L"%.4g", mb);
    else             swprintf_s(b, L"%.6f", mb);
    std::wstring r = b;
    if (r.find(L'.') != std::wstring::npos) {
        while (!r.empty() && r.back() == L'0') r.pop_back();
        if (!r.empty() && r.back() == L'.') r.pop_back();
    }
    return r;
}

static bool PromptRule(HWND owner, const RuleInput& init, RuleInput& out)
{
    static bool clsReg = false;
    if (!clsReg) {
        clsReg = true;
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc   = RuleWndProc;
        wc.hInstance     = g.inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"DynamicWallpaperRule";
        RegisterClassExW(&wc);
    }
    g_ruleInit[0] = init.target;
    g_ruleInit[1] = init.exts;
    g_ruleInit[2] = init.keywords;
    g_ruleInit[3] = FormatMB(init.minBytes);
    g_ruleInit[4] = std::to_wstring(init.maxAgeDays > 0 ? init.maxAgeDays : 0);
    g_ruleAccept = false;
    const int W = 466, H = 386;
    POINT pt = {};
    GetCursorPos(&pt);
    int x = pt.x - W / 2, y = pt.y - H / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"DynamicWallpaperRule", Tr(L"自动归类规则", L"Auto-Sort Rule"),
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, W, H, owner, nullptr, g.inst, nullptr);
    if (!h) return false;
    SetForegroundWindow(h);
    MSG msg;
    while (IsWindow(h) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (!g_ruleAccept) return false;
    out.target = g_ruleOut[0];
    out.exts = g_ruleOut[1];
    out.keywords = g_ruleOut[2];
    const double mb = wcstod(g_ruleOut[3].c_str(), nullptr);
    out.minBytes = (mb > 0.0) ? (long long)(mb * 1048576.0) : 0;
    const int age = _wtoi(g_ruleOut[4].c_str());
    out.maxAgeDays = age > 0 ? age : 0;
    return true;
}

static bool PickFolderDialog(HWND owner, const wchar_t* title, std::wstring& out)
{
    IFileOpenDialog* dlg = nullptr;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return false;
    DWORD opts = 0;
    if (SUCCEEDED(dlg->GetOptions(&opts)))
        dlg->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->SetTitle(title);
    bool ok = false;
    if (SUCCEEDED(dlg->Show(owner))) {
        IShellItem* si = nullptr;
        if (SUCCEEDED(dlg->GetResult(&si)) && si) {
            PWSTR p = nullptr;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) {
                out = p;
                CoTaskMemFree(p);
                ok = true;
            }
            si->Release();
        }
    }
    dlg->Release();
    return ok;
}

static void AddPortalByPicker(float px, float py, int convertFenceIdx)
{
    std::wstring path;
    if (!PickFolderDialog(g.trayHost, convertFenceIdx >= 0 ? Tr(L"选择要映射到此格子的文件夹", L"Choose a folder to map into this group") : Tr(L"选择要映射成桌面格子的文件夹", L"Choose a folder to map as a desktop group"), path))
        return;
    const bool ok = convertFenceIdx >= 0 ? g.icons.SetFencePortal(convertFenceIdx, path)
                                         : g.icons.AddPortalFence(path, px, py);
    LogA(ok ? "portal: folder mapped into fence" : "portal: folder map failed");
}

static void TrimRuleInput(RuleInput& in)
{
    while (!in.target.empty() && (in.target.back() == L' ' || in.target.back() == L'\t')) in.target.pop_back();
    while (!in.target.empty() && (in.target.front() == L' ' || in.target.front() == L'\t')) in.target.erase(in.target.begin());
}

static void AddRuleByDialog(HWND owner, const std::wstring& defaultTarget)
{
    RuleInput init;
    init.target = defaultTarget;
    RuleInput in;
    if (!PromptRule(owner, init, in)) return;
    TrimRuleInput(in);
    if (in.target.empty()) return;
    const bool ok = g.icons.AddRule(in.target, in.exts, in.keywords, in.minBytes, in.maxAgeDays);
    LogA(ok ? "rule: added from dialog" : "rule: add failed");
    if (ok && g.cfg.nativeDesk) TidyRealDesktopIcons();
}

// ---- 方案 A：归类规则管理窗口（查看 / 新增 / 编辑 / 删除） ----
enum { RL_LIST = 500, RL_ADD = 601, RL_EDIT, RL_DEL, RL_CLOSE, RL_UP, RL_DOWN, RL_PREVIEW };
static HWND g_rlList = nullptr;
static HFONT g_rlFont = nullptr;

static std::wstring DescribeRule(const AutoRule& r)
{
    std::wstring s = L"→ " + r.target + Tr(L"    ｜    ", L"    |    ");
    bool any = false;
    if (!r.exts.empty())      { s += Tr(L"扩展名: ", L"Ext: ") + r.exts + L"    "; any = true; }
    if (!r.keywords.empty())  { s += Tr(L"关键词: ", L"Keywords: ") + r.keywords + L"    "; any = true; }
    if (r.minBytes > 0) {
        if (UiIsEN()) s += L"≥ " + FormatMB(r.minBytes) + L" MB    ";
        else s += (r.minBytes >= 1048576 ? L"≥ " + FormatMB(r.minBytes) + L" MB    "
                                    : L"≥ " + std::to_wstring(r.minBytes) + L" 字节    ");
        any = true;
    }
    if (r.maxAgeDays > 0)     { s += UiIsEN() ? (L"Modified within " + std::to_wstring(r.maxAgeDays) + L" days    ") : (L"最近 " + std::to_wstring(r.maxAgeDays) + L" 天修改    "); any = true; }
    if (!any) s += Tr(L"（所有新文件）", L"(all new files)");
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

static void RuleListRefresh()
{
    if (!g_rlList) return;
    SendMessageW(g_rlList, LB_RESETCONTENT, 0, 0);
    const auto& rs = g.icons.Rules();
    for (const auto& r : rs) {
        const std::wstring d = DescribeRule(r);
        SendMessageW(g_rlList, LB_ADDSTRING, 0, (LPARAM)d.c_str());
    }
    if (rs.empty())
        SendMessageW(g_rlList, LB_ADDSTRING, 0, (LPARAM)Tr(L"（还没有自动归类规则，点「新增规则…」创建）", L"(No auto-sort rules yet. Click “New Rule…” to create one.)"));
}

static void RuleListAdd(HWND owner)
{
    RuleInput init, in;
    if (!PromptRule(owner, init, in)) return;
    TrimRuleInput(in);
    if (in.target.empty()) return;
    if (g.icons.AddRule(in.target, in.exts, in.keywords, in.minBytes, in.maxAgeDays)) {
        LogA("rule: added from manager");
        if (g.cfg.nativeDesk) TidyRealDesktopIcons();
    }
    RuleListRefresh();
}

static void RuleListEdit(HWND owner)
{
    if (!g_rlList) return;
    const int sel = (int)SendMessageW(g_rlList, LB_GETCURSEL, 0, 0);
    const auto& rs = g.icons.Rules();
    if (sel < 0 || sel >= (int)rs.size()) return;
    const AutoRule cur = rs[sel];
    RuleInput init;
    init.target = cur.target; init.exts = cur.exts; init.keywords = cur.keywords;
    init.minBytes = cur.minBytes; init.maxAgeDays = cur.maxAgeDays;
    RuleInput in;
    if (!PromptRule(owner, init, in)) return;
    TrimRuleInput(in);
    if (in.target.empty()) return;
    AutoRule nr;
    nr.target = in.target; nr.exts = in.exts; nr.keywords = in.keywords;
    nr.minBytes = in.minBytes; nr.maxAgeDays = in.maxAgeDays;
    if (g.icons.SetRule(sel, nr)) {
        LogA("rule: updated from manager");
        if (g.cfg.nativeDesk) TidyRealDesktopIcons();
    }
    RuleListRefresh();
    SendMessageW(g_rlList, LB_SETCURSEL, sel, 0);
}

static void RuleListDelete()
{
    if (!g_rlList) return;
    const int sel = (int)SendMessageW(g_rlList, LB_GETCURSEL, 0, 0);
    if (sel < 0 || sel >= g.icons.RuleCount()) return;
    if (g.icons.RemoveRule(sel)) LogA("rule: removed from manager");
    RuleListRefresh();
    if (g.icons.RuleCount() > 0)
        SendMessageW(g_rlList, LB_SETCURSEL, sel < g.icons.RuleCount() ? sel : g.icons.RuleCount() - 1, 0);
}

static void RuleListPreview(HWND h)
{
    const std::wstring t = g.icons.PreviewRules();
    MessageBoxW(h, t.c_str(), Tr(L"规则命中预览（只读）", L"Rule Match Preview (Read-only)"), MB_OK | MB_ICONINFORMATION);
}

static void RuleListMove(int dir)
{
    if (!g_rlList) return;
    const int sel = (int)SendMessageW(g_rlList, LB_GETCURSEL, 0, 0);
    const int n = g.icons.RuleCount();
    const int to = sel + dir;
    if (sel < 0 || sel >= n || to < 0 || to >= n) return;
    if (g.icons.MoveRule(sel, to)) LogA("rule: reordered from manager");
    RuleListRefresh();
    SendMessageW(g_rlList, LB_SETCURSEL, to, 0);
}

static LRESULT CALLBACK RuleListWndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        g_rlFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                               CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        HWND tip = CreateWindowExW(0, L"STATIC",
            Tr(L"规则按从上到下优先匹配；只决定显示归属，不改动磁盘文件。整理/改规则后可按 Ctrl+Z 撤销上一步。", L"Rules match from top to bottom; they only control display grouping and never touch files on disk."),
            WS_CHILD | WS_VISIBLE, 16, 12, 588, 20, h, nullptr, nullptr, nullptr);
        g_rlList = CreateWindowExW(WS_EX_CLIENTEDGE, L"LISTBOX", nullptr,
            WS_CHILD | WS_VISIBLE | WS_VSCROLL | LBS_NOTIFY | LBS_NOINTEGRALHEIGHT,
            16, 38, 588, 272, h, (HMENU)(INT_PTR)RL_LIST, nullptr, nullptr);
        HWND bAdd = CreateWindowExW(0, L"BUTTON", Tr(L"新增规则…", L"New Rule…"), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                                    16, 328, 86, 30, h, (HMENU)RL_ADD, nullptr, nullptr);
        HWND bEdit = CreateWindowExW(0, L"BUTTON", Tr(L"编辑选中…", L"Edit…"), WS_CHILD | WS_VISIBLE,
                                     106, 328, 86, 30, h, (HMENU)RL_EDIT, nullptr, nullptr);
        HWND bDel = CreateWindowExW(0, L"BUTTON", Tr(L"删除选中", L"Delete"), WS_CHILD | WS_VISIBLE,
                                    196, 328, 86, 30, h, (HMENU)RL_DEL, nullptr, nullptr);
        HWND bPrev = CreateWindowExW(0, L"BUTTON", Tr(L"预览命中", L"Preview"), WS_CHILD | WS_VISIBLE,
                                     286, 328, 92, 30, h, (HMENU)RL_PREVIEW, nullptr, nullptr);
        HWND bUp = CreateWindowExW(0, L"BUTTON", Tr(L"↑ 上移", L"↑ Up"), WS_CHILD | WS_VISIBLE,
                                   382, 328, 58, 30, h, (HMENU)RL_UP, nullptr, nullptr);
        HWND bDn = CreateWindowExW(0, L"BUTTON", Tr(L"↓ 下移", L"↓ Down"), WS_CHILD | WS_VISIBLE,
                                   444, 328, 58, 30, h, (HMENU)RL_DOWN, nullptr, nullptr);
        HWND bClose = CreateWindowExW(0, L"BUTTON", Tr(L"关闭", L"Close"), WS_CHILD | WS_VISIBLE,
                                      506, 328, 98, 30, h, (HMENU)RL_CLOSE, nullptr, nullptr);
        // 隐藏的取消按钮：注册 IDCANCEL，让 IsDialogMessage 把 Esc 转成 WM_COMMAND(IDCANCEL)
        CreateWindowExW(0, L"BUTTON", L"", WS_CHILD, 0, 0, 0, 0, h, (HMENU)IDCANCEL, nullptr, nullptr);
        if (g_rlFont) {
            HWND ws[] = { tip, g_rlList, bAdd, bEdit, bDel, bPrev, bUp, bDn, bClose };
            for (HWND c : ws) SendMessageW(c, WM_SETFONT, (WPARAM)g_rlFont, TRUE);
        }
        RuleListRefresh();
        if (g.icons.RuleCount() > 0) SendMessageW(g_rlList, LB_SETCURSEL, 0, 0);
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        const int ev = HIWORD(w);
        if (id == RL_LIST) {
            if (ev == LBN_DBLCLK) RuleListEdit(h);
            return 0;
        }
        if (id == RL_ADD)        RuleListAdd(h);
        else if (id == RL_EDIT)  RuleListEdit(h);
        else if (id == RL_DEL)   RuleListDelete();
        else if (id == RL_PREVIEW) RuleListPreview(h);
        else if (id == RL_UP)    RuleListMove(-1);
        else if (id == RL_DOWN)  RuleListMove(+1);
        else if (id == RL_CLOSE || id == IDCANCEL) DestroyWindow(h);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_rlFont) { DeleteObject(g_rlFont); g_rlFont = nullptr; }
        g_rlList = nullptr;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ManageRulesDialog(HWND owner)
{
    static bool clsReg = false;
    if (!clsReg) {
        clsReg = true;
        WNDCLASSEXW wc = { sizeof(wc) };
        wc.lpfnWndProc   = RuleListWndProc;
        wc.hInstance     = g.inst;
        wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
        wc.lpszClassName = L"DynamicWallpaperRuleList";
        RegisterClassExW(&wc);
    }
    const int W = 640, H = 412;
    const int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    int x = (sx - W) / 2, y = (sy - H) / 2;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, L"DynamicWallpaperRuleList", Tr(L"管理自动归类规则", L"Manage Auto-Sort Rules"),
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, W, H, owner, nullptr, g.inst, nullptr);
    if (!h) return;
    SetForegroundWindow(h);
    MSG msg;
    while (IsWindow(h) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (IsDialogMessageW(h, &msg)) continue;
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

static bool TidyRealDesktopIcons();
enum { FM_LOCK = 9101, FM_COLLAPSE, FM_RENAME, FM_VIEW_GRID, FM_VIEW_LIST, FM_TIDY, FM_DISSOLVE, FM_NEW_FENCE,
       FM_SORT_DEFAULT, FM_SORT_NAME, FM_SORT_TYPE, FM_SORT_SIZE, FM_SORT_TIME, FM_SORT_DESC,
       FM_RULE_ADD = 9121, FM_PORTAL_MAP, FM_PORTAL_BACK, FM_PORTAL_OPEN, FM_PORTAL_CLEAR, FM_RULE_MGR, FM_DRAWER_NEW };

static void HandleFenceMenuCommand(int idx, int cmd)
{
    if (cmd == FM_TIDY)                 g.icons.TidyFence(idx);
    else if (cmd == FM_DISSOLVE)        g.icons.DissolveFence(idx);
    else if (cmd == FM_NEW_FENCE)       g.icons.AddFenceAt((float)(g.mousePos.x + 40), (float)(g.mousePos.y + 40));
    else if (cmd == FM_LOCK)            g.icons.ToggleFenceLock(idx);
    else if (cmd == FM_COLLAPSE)        g.icons.ToggleFenceCollapse(idx);
    else if (cmd == FM_VIEW_GRID)       g.icons.SetFenceViewMode(idx, 0);
    else if (cmd == FM_VIEW_LIST)       g.icons.SetFenceViewMode(idx, 1);
    else if (cmd == FM_SORT_DEFAULT)    g.icons.SetFenceSort(idx, -1, 0);
    else if (cmd == FM_SORT_NAME)       g.icons.SetFenceSort(idx, 0, 0);
    else if (cmd == FM_SORT_SIZE)       g.icons.SetFenceSort(idx, 1, 0);
    else if (cmd == FM_SORT_TYPE)       g.icons.SetFenceSort(idx, 2, 0);
    else if (cmd == FM_SORT_TIME)       g.icons.SetFenceSort(idx, 3, 0);
    else if (cmd == FM_SORT_DESC)       g.icons.SetFenceSort(idx, g.icons.FenceSortKey(idx), 1);
    else if (cmd == FM_RENAME) {
        std::wstring nm;
        if (PromptFenceRename(g.trayHost, g.icons.FenceName(idx), nm))
            g.icons.RenameFence(idx, nm);
    }
    else if (cmd == FM_RULE_ADD)        AddRuleByDialog(g.trayHost, g.icons.FenceName(idx));
    else if (cmd == FM_RULE_MGR)        ManageRulesDialog(g.trayHost);
    else if (cmd == FM_PORTAL_MAP)      AddPortalByPicker(0.0f, 0.0f, idx);
    else if (cmd == FM_PORTAL_BACK)     { g.icons.PortalBack(idx); }
    else if (cmd == FM_PORTAL_OPEN)     g.icons.PortalOpenRoot(idx);
    else if (cmd == FM_PORTAL_CLEAR)    g.icons.ClearFencePortal(idx);
    else if (cmd == FM_DRAWER_NEW) {
        std::wstring nm, dir;
        const std::wstring init = g.icons.FenceName(idx);
        if (PromptText(g.trayHost, Tr(L"新建文件夹抽屉", L"New Folder Drawer"), Tr(L"抽屉文件夹名称（保存到 文档\\3A桌面抽屉）", L"Drawer folder name (saved under Documents\\3A Desktop Drawers)"), init, nm)) {
            const int nfiles = g.icons.FenceMoveableFileCount(idx);
            bool go = true;
            if (nfiles > 0) {
                wchar_t q[600] = {};
                if (UiIsEN()) swprintf(q, 600, L"Create folder drawer \"%ls\" and move %d files from this group into it?\n\nFiles are copied and verified first, then originals go to the Recycle Bin (restorable). Subfolders stay in place.", nm.c_str(), nfiles); else swprintf(q, 600, L"新建文件夹抽屉「%ls」，并把本格 %d 个文件收进抽屉？\n\n会先复制到抽屉并校验大小，再把原文件移入回收站（可还原）；子文件夹保持原位。", nm.c_str(), nfiles);
                go = MessageBoxW(g.trayHost, q, Tr(L"文件夹抽屉", L"Folder Drawer"), MB_YESNO | MB_ICONQUESTION) == IDYES;
            }
            if (go) {
                int moved = 0;
                if (g.icons.CreateDrawer(idx, nm, true, dir, moved)) {
                    LogA("drawer: created with folder-backed fence");
                    g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
                } else LogA("drawer: create failed");
            }
        }
    }
    else if (cmd == IDM_SEARCH)         dwsearch::OpenWindow(g.inst, nullptr);
    else if (cmd == IDM_RESET_LAYOUT)   g.icons.ResetLayout();
    else if (cmd == IDM_RESCAN)         g.icons.Refresh(g.renderer.Device(), g.width, g.height);

    if (g.cfg.nativeDesk) TidyRealDesktopIcons();   // 桌面分层：模型变了要把真图标重新摆一遍
}

struct FenceMenuJob { int idx; };

static DWORD WINAPI FenceMenuThread(LPVOID param)
{
    FenceMenuJob* job = (FenceMenuJob*)param;
    const int idx = job->idx;
    delete job;

    const bool locked    = g.icons.FenceLocked(idx);
    const bool collapsed = g.icons.FenceCollapsed(idx);
    const int  viewMode  = g.icons.FenceViewMode(idx);
    const int  sortKey   = g.icons.FenceSortKey(idx);
    const bool sortDesc  = g.icons.FenceSortDesc(idx);
    // 真桌面（native）模式：图标是 explorer 的真图标，藏不起来也压不成列表 →「缩小 / 显示方式」置灰
    const bool nativeMode = g.cfg.nativeDesk && g.icons.Style() == 0;

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, FM_NEW_FENCE, Tr(L"新建格子", L"New Fence"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (locked ? MF_CHECKED : 0), FM_LOCK, Tr(L"锁定位置", L"Lock Position"));
    AppendMenuW(m, MF_STRING | (collapsed ? MF_CHECKED : 0) | (nativeMode ? (MF_GRAYED | MF_DISABLED) : 0),
                FM_COLLAPSE, collapsed ? Tr(L"展开", L"Expand") : Tr(L"缩小", L"Collapse"));
    HMENU vm = CreatePopupMenu();
    AppendMenuW(vm, MF_STRING | (viewMode == 0 ? MF_CHECKED : 0) | (nativeMode ? MF_GRAYED : 0), FM_VIEW_GRID, Tr(L"大图标网格", L"Large Icon Grid"));
    AppendMenuW(vm, MF_STRING | (viewMode == 1 ? MF_CHECKED : 0) | (nativeMode ? MF_GRAYED : 0), FM_VIEW_LIST, Tr(L"紧凑列表", L"Compact List"));
    AppendMenuW(m, MF_POPUP | MF_STRING | (nativeMode ? MF_GRAYED : 0), (UINT_PTR)vm, Tr(L"显示方式", L"View Mode"));
    // 排序方式（Fences 语义）：只调本格内图标先后顺序；真桌面模式下会把本格的真图标按新顺序重新摆位
    HMENU sm = CreatePopupMenu();
    AppendMenuW(sm, MF_STRING | (sortKey < 0 ? MF_CHECKED : 0), FM_SORT_DEFAULT, Tr(L"跟随系统", L"System Default"));
    AppendMenuW(sm, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sm, MF_STRING | (sortKey == 0 ? MF_CHECKED : 0), FM_SORT_NAME, Tr(L"名称", L"Name"));
    AppendMenuW(sm, MF_STRING | (sortKey == 1 ? MF_CHECKED : 0), FM_SORT_SIZE, Tr(L"大小", L"Size"));
    AppendMenuW(sm, MF_STRING | (sortKey == 2 ? MF_CHECKED : 0), FM_SORT_TYPE, Tr(L"类型", L"Type"));
    AppendMenuW(sm, MF_STRING | (sortKey == 3 ? MF_CHECKED : 0), FM_SORT_TIME, Tr(L"修改时间", L"Date Modified"));
    AppendMenuW(sm, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(sm, MF_STRING | (sortDesc ? MF_CHECKED : 0) | (sortKey < 0 ? MF_GRAYED : 0), FM_SORT_DESC, Tr(L"降序排列", L"Descending"));
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)sm, Tr(L"排序方式", L"Sort By"));
    AppendMenuW(m, MF_STRING, FM_RENAME, Tr(L"重命名…", L"Rename…"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // 真实文件夹抽屉（绑定真实文件夹；可把本格文件复制校验后收纳进去）
    const bool isPortal = g.icons.FenceIsPortal(idx);
    if (isPortal) {
        const bool atRoot = g.icons.PortalView(idx) == g.icons.PortalPath(idx);
        HMENU pm = CreatePopupMenu();
        AppendMenuW(pm, MF_STRING | (atRoot ? (MF_GRAYED | MF_DISABLED) : 0), FM_PORTAL_BACK, Tr(L"返回上一级", L"Up One Level"));
        AppendMenuW(pm, MF_STRING, FM_PORTAL_OPEN, Tr(L"在资源管理器中打开", L"Open in File Explorer"));
        AppendMenuW(pm, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(pm, MF_STRING, FM_PORTAL_CLEAR, Tr(L"解除抽屉绑定（文件保留）", L"Unbind Drawer (keep files)"));
        AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)pm, Tr(L"文件夹抽屉", L"Folder Drawer"));
    } else {
        HMENU pm = CreatePopupMenu();
        AppendMenuW(pm, MF_STRING, FM_PORTAL_MAP, Tr(L"绑定已有文件夹（就地映射）…", L"Bind Existing Folder (in place)…"));
        AppendMenuW(pm, MF_STRING, FM_DRAWER_NEW, Tr(L"新建抽屉文件夹并收纳本格文件…", L"New Drawer Folder & Collect Files…"));
        AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)pm, Tr(L"文件夹抽屉", L"Folder Drawer"));
    }
    AppendMenuW(m, MF_STRING, FM_RULE_ADD, Tr(L"添加自动归类规则…", L"Add Auto-Sort Rule…"));
    AppendMenuW(m, MF_STRING, FM_RULE_MGR, Tr(L"管理自动归类规则…", L"Manage Sort Rules…"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, FM_TIDY, Tr(L"整理这个格子", L"Tidy This Fence"));
    AppendMenuW(m, MF_STRING, FM_DISSOLVE, Tr(L"解散格子（图标散放到桌面）", L"Dissolve Fence (spread icons)"));
    AppendMenuW(m, MF_STRING, IDM_RESET_LAYOUT, Tr(L"整理框复位", L"Reset Fences"));
    AppendMenuW(m, MF_STRING, IDM_RESCAN, Tr(L"重新扫描图标", L"Rescan Icons"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_SEARCH, Tr(L"本地搜索…", L"Local Search…"));

    int cmd = 0;
    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = MenuHostProc;
    wc.hInstance     = g.inst;
    wc.lpszClassName = L"WallMotionMenuHost";
    RegisterClassExW(&wc);       // 已注册也无妨（返回失败）
    HWND host = CreateWindowExW(WS_EX_TOOLWINDOW, L"WallMotionMenuHost", L"", WS_POPUP,
                                0, 0, 1, 1, nullptr, nullptr, g.inst, nullptr);
    if (host) {
        POINT pt = {};
        GetCursorPos(&pt);
        MenuHostState st = { false, GetTickCount() };
        SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&st);
        SetForegroundWindow(host);
        SetTimer(host, 1, 40, nullptr);
        cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, host, nullptr);
        KillTimer(host, 1);
        PostMessageW(host, WM_NULL, 0, 0);
        SetWindowLongPtrW(host, GWLP_USERDATA, 0);
        DestroyWindow(host);
    }
    DestroyMenu(m);
    if (cmd > 0 && g.trayHost)
        PostMessageW(g.trayHost, WM_APP + 79, (WPARAM)cmd, (LPARAM)idx);
    return 0;
}

static void ShowFenceMenu(int idx)
{
    FenceMenuJob* job = new FenceMenuJob{ idx };
    HANDLE th = CreateThread(nullptr, 0, FenceMenuThread, job, 0, nullptr);
    if (th) CloseHandle(th); else delete job;
}

// ---------------------------------------------------------------- 桌面空白处右键：新建文件夹 / 文本文档 / 整理 / 刷新 / 原生菜单
// （「新建格子」入口已取消：只保留托盘右键「桌面整理 ▸ 新建桌面格子」和格子右键）
enum { DM_NEW_FOLDER = 9202, DM_NEW_TXT, DM_TIDY, DM_RESCAN, DM_NATIVE, DM_PORTAL = 9210, DM_RULE, DM_RULE_MGR };

static void ShowDesktopMenu(POINT screenPt)
{
    struct Job { POINT pt; };
    Job* job = new Job{ screenPt };
    HANDLE th = CreateThread(nullptr, 0, [](LPVOID param) -> DWORD {
        Job* j = (Job*)param;
        POINT pt = j->pt;
        delete j;
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, DM_NEW_FOLDER, Tr(L"新建文件夹", L"New Folder"));
        AppendMenuW(m, MF_STRING, DM_NEW_TXT,    Tr(L"新建文本文档", L"New Text Document"));
        AppendMenuW(m, MF_STRING, DM_PORTAL,     Tr(L"新建文件夹抽屉（映射已有文件夹）…", L"New Folder Drawer (map existing folder)…"));
        AppendMenuW(m, MF_STRING, DM_RULE,       Tr(L"自动归类规则…", L"Auto-Sort Rules…"));
        AppendMenuW(m, MF_STRING, DM_RULE_MGR,   Tr(L"管理自动归类规则…", L"Manage Sort Rules…"));
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, DM_TIDY,       Tr(L"全部整理", L"Tidy All"));
        AppendMenuW(m, MF_STRING, DM_RESCAN,     Tr(L"刷新桌面图标", L"Refresh Desktop Icons"));
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, DM_NATIVE,     Tr(L"Windows 原生右键菜单…", L"Windows Native Menu…"));
        int cmd = 0;
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = MenuHostProc;
        wc.hInstance     = g.inst;
        wc.lpszClassName = L"WallMotionMenuHost";
        RegisterClassExW(&wc);
        HWND host = CreateWindowExW(WS_EX_TOOLWINDOW, L"WallMotionMenuHost", L"", WS_POPUP,
                                    0, 0, 1, 1, nullptr, nullptr, g.inst, nullptr);
        if (host) {
            MenuHostState st = { false, GetTickCount() };
            SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&st);
            SetForegroundWindow(host);
            SetTimer(host, 1, 40, nullptr);
            cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, host, nullptr);
            KillTimer(host, 1);
            PostMessageW(host, WM_NULL, 0, 0);
            SetWindowLongPtrW(host, GWLP_USERDATA, 0);
            DestroyWindow(host);
        }
        DestroyMenu(m);
        if (cmd > 0 && g.trayHost) PostMessageW(g.trayHost, WM_APP + 80, (WPARAM)cmd, 0);
        return 0;
    }, job, 0, nullptr);
    if (th) CloseHandle(th); else delete job;
}

// 菜单栏开着时把右下角托盘图标收起来：菜单栏右上角已经有同一枚图标。
// 否则同一个程序会在「右下角通知区」和「右上角菜单栏」各出现一次。
static void SyncTrayIconWithMacBar()
{
    if (!g.trayHost || !g.trayIcon) return;
    NOTIFYICONDATAW nid = {};
    nid.cbSize = sizeof(nid);
    nid.hWnd   = g.trayHost;
    nid.uID    = kTrayId;
    if (macbar::Visible()) {
        Shell_NotifyIconW(NIM_DELETE, &nid);
        LogA("tray icon hidden (menu bar has its own)");
    } else {
        nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
        nid.uCallbackMessage = WM_TRAYICON;
        nid.hIcon            = g.trayIcon;
        wcscpy(nid.szTip, Tr(L"3A动态桌面", L"3A Dynamic Desktop"));
        Shell_NotifyIconW(NIM_ADD, &nid);
        LogA("tray icon shown (notification area)");
    }
}

// 一键切换整套桌面风格：点击 Win / macOS 主选项即可，不用逐项开关
static bool TidyRealDesktopIcons();
static void ApplyDesktopPreset(bool mac)
{
    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();

    // 视频 / 图片壁纸是用户明确选的，切主模式时保留不覆盖
    const bool keepCustom = (g.sceneIndex == 2 && g_videoScene && g_videoScene->IsOpen()) ||
                            (g.sceneIndex == 3 && g_imageScene && g_imageScene->IsOpen()) ||
                            (g.sceneIndex == 8);

    if (mac) {
        // macOS：图标靠右无框 + Dock + 顶部菜单栏（隐藏任务栏）+ 菜单栏通知区图标；默认「星云磁场」
        macbar::SetTrayIconsOn(true);
        macbar::SetVisible(true);
        g.icons.SetStyle(1);          // 先加载 macOS 专属配置档（图标位置 / 搜索框 / Dock / 格子）
        g.icons.SetDockOn(true);
        if (!keepCustom) ApplyScene(1);
    } else {
        // Windows：保留原有桌面 + 文件整理框；显示任务栏、关掉 Dock 与顶部菜单栏；默认「海底世界」
        macbar::SetVisible(false);
        g.icons.SetStyle(0);          // 切回 Windows 专属配置档
        g.icons.SetDockOn(false);
        if (!keepCustom) ApplyScene(0);
    }
    g.cfg.scene = g.sceneIndex;
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    SyncTrayIconWithMacBar();
    g.icons.Relayout();
    // 切模式后 z 序和图标归属都要跟着变：macOS 是自绘壳（盖住桌面），Windows 可以走真图标分层
    g.icons.SetNativeDesktop(g.cfg.nativeDesk && g.icons.Style() == 0);
    EnterOverlay();
    if (g.icons.NativeDesktop()) TidyRealDesktopIcons();
    if (g.cfg.featWidgets) widgets::SetDesktopMode(mac);   // 两套桌面各自记住自己的小组件开关 / 位置 / 尺寸
    widgets::EnsureLayer();
}

// ---------------------------------------------------------------- 视频壁纸 / 图片壁纸
static std::wstring BaseNameOf(const std::wstring& path)
{
    const size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? path : path.substr(pos + 1);
}

static std::wstring ImageDisplayName()
{
    if (!g_imageScene || !g_imageScene->IsOpen()) return std::wstring();
    const std::wstring& f = g_imageScene->File();
    if (onlinephotos::IsOnlinePath(f)) {
        const std::wstring t = onlinephotos::TitleFor(f);
        return t.empty() ? std::wstring(Tr(L"在线美图", L"Online Photo")) : (Tr(L"在线美图 · ", L"Online Photo · ") + t);
    }
    return BaseNameOf(f);
}

static void ApplyVideoScene()
{
    ApplyScene(2);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
}

static void ApplyImageScene()
{
    ApplyScene(3);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
}

// 选择本地视频 → 打开并设为壁纸
static void ChooseVideoAndApply()
{
    if (!g_videoScene) return;

    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = g.trayHost ? g.trayHost : g.hwnd;
    of.lpstrFilter = UiIsEN() ? L"Video files\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp\0All files\0*.*\0" : L"视频文件\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp\0所有文件\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;

    const std::wstring path(file);
    if (!g_videoScene->Open(path)) {
        std::wstring msg = Tr(L"无法播放这个视频：\n", L"Cannot play this video:\n") + path + L"\n\n" + g_videoScene->Error() +
                           Tr(L"\n\n建议改用 MP4（H.264）或 WMV 格式的视频。", L"\n\nTry an MP4 (H.264) or WMV video instead.");
        ShowMessageAsync(msg, Tr(L"视频壁纸", L"Video Wallpaper"), MB_ICONERROR);
        return;
    }
    g.cfg.video = WideToUtf8(path);
    ApplyVideoScene();
    LogA("video wallpaper set");
}

// 选择本地图片 → 打开并设为壁纸（等比铺满，不拉伸）
static void ChooseImageAndApply()
{
    if (!g_imageScene) return;

    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = g.trayHost ? g.trayHost : g.hwnd;
    of.lpstrFilter = UiIsEN() ? L"Image files\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0All files\0*.*\0" : L"图片文件\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0所有文件\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;

    const std::wstring path(file);
    if (!g_imageScene->Open(g.renderer, path)) {
        OfferKantuDownload(of.hwndOwner, path);
        return;
    }
    g.cfg.image = WideToUtf8(path);
    g.cfg.autoPhoto.clear();       // 手动选了本地图片：不再恢复上次自动壁纸的在线图
    ApplyImageScene();
    LogA("image wallpaper set");
}

// ================================================================ 壁纸选择器（桌面弹出式壁纸画廊）
// 点击托盘 / 顶部菜单栏「壁纸」弹出居中毛玻璃面板：
//   · 动态壁纸：默认显示静态缩略图（首次打开时把 6 款内置动态壁纸各渲染一帧抓成图片），
//               鼠标在卡片上停留约 0.4 秒 → 面板收起、整屏实时预览动画；点击卡片 = 设为壁纸
//   · 在线壁纸：从必应每日壁纸历史下载缩略图列表（最多 15 张），点击卡片 = 后台下载原图并设为壁纸
//   · 本地壁纸：本机壁纸 / 图片壁纸 / 视频壁纸 / 选择本地文件 / 自动壁纸开关
//   · 壁纸 LOGO：设置文字 / 图片 Logo，九宫格位置与大小；画在壁纸之上、图标之下
static bool TidyRealDesktopIcons();
static void ApplyDesktopIconsHidden(bool hide);

namespace wpgal {

struct DynDef { int scene; const wchar_t* name; };
static const DynDef kDyn[] = {
    { 0, Tr(L"捕鱼达人", L"Fishing Frenzy") }, { 1, Tr(L"星云磁场", L"Nebula Field") }, { 4, Tr(L"极光雪原", L"Aurora Snowfield") },
    { 5, Tr(L"樱色黄昏", L"Sakura Dusk") }, { 6, Tr(L"赛博霓虹", L"Cyber Neon") }, { 7, Tr(L"萤火森林", L"Firefly Forest") },
    { 9, Tr(L"星球日出", L"Planet Sunrise") }, { 10, Tr(L"狼啸月", L"Wolf Moon") },
};
static const int kDynCount = (int)(sizeof(kDyn) / sizeof(kDyn[0]));
static const wchar_t* DynName(const wchar_t* zh) {
    if (!UiIsEN()) return zh;
    static const struct { const wchar_t* zh; const wchar_t* en; } kMap[] = {
        {L"捕鱼达人", L"Fishing Frenzy"}, {L"星云磁场", L"Nebula Field"}, {L"极光雪原", L"Aurora Snowfield"},
        {L"樱色黄昏", L"Sakura Dusk"}, {L"赛博霓虹", L"Cyber Neon"}, {L"萤火森林", L"Firefly Forest"},
        {L"星球日出", L"Planet Sunrise"}, {L"狼啸月", L"Wolf Moon"},
    };
    for (auto& m : kMap) if (wcscmp(zh, m.zh) == 0) return m.en;
    return zh;
}

enum { LC_DESKTOP = 0, LC_IMPORT, LC_COUNT };

struct GLayout {
    float px, py, pw, ph;       // 面板
    float cx, cy, cw, ch;       // 卡片内容区
    float cardW, cardH, imgH, gap;
    int   rows, per;
};

static bool   s_open = false;
static int    s_page = 0;            // 0 壁纸选择器；1 桌面整理；2 桌面宠物；3 小组件；4 暂停/播放动画；5 电脑工具
static int    s_tool = 0;            // 电脑工具二级导航当前项：0 新建便签 1 截图 2 屏幕录像 3 软件卸载 4 驱动安装 5 定时关机
static int    s_tab = 0;
// 弹窗窗口矩形（屏幕坐标）：像网址导航一样可拖动、可缩放，并记住上次位置和大小
static int    s_gx = 0, s_gy = 0, s_gw = 1180, s_gh = 760;
static bool   s_geoLoaded = false;
static bool   s_dragging = false, s_resizing = false;
static bool   s_opacityDrag = false;   // 小组件面板：正在拖动透明度滑杆
// 壁纸 LOGO 设置页：在预览区里按住 Logo 自由拖动摆放
static bool   s_logoDrag = false, s_logoDragMoved = false;
static float  s_logoDragOffX = 0.0f, s_logoDragOffY = 0.0f;
static float  s_logoDragCx = 0.0f, s_logoDragCy = 0.0f;
static int    s_dragOffX = 0, s_dragOffY = 0;
static int    s_rsW = 0, s_rsH = 0, s_rsX = 0, s_rsY = 0;
static const int kGalMinW = 980, kGalMinH = 720, kGalGrip = 24;
static bool   s_preview = false;
static int    s_previewScene = -1;
static int    s_savedScene = 0;
static Config s_savedCfg;
static bool   s_minimized = false;   // 最小化到桌面小浮条：面板不再自动隐藏，浮条一直留着直到点展开/关闭
static int    s_onlinePage = 0;
static std::vector<onlinephotos::GalleryItem> s_online;
static DWORD  s_onlineTick = 0;
static std::wstring s_dlFile;
static std::wstring s_msg;
static DWORD  s_msgUntil = 0;

static std::map<std::wstring, TextLayer> s_texts;
static std::map<std::wstring, ID3D11ShaderResourceView*> s_texs;
static std::map<std::wstring, ID3D11ShaderResourceView*> s_videoTexs;
static std::map<int, ID3D11ShaderResourceView*> s_dynThumb;
static bool   s_dynThumbTried = false;

// Logo 设置页弹出的输入框 / 文件选择框关闭后，拦截弹窗里的那次点击与 Esc，避免误触选择器
static DWORD  s_modalGuardClicks = 0;
static DWORD  s_modalGuardEsc = 0;
static bool ModalGuardClicks() { return (LONG)(GetTickCount() - s_modalGuardClicks) < 0; }
static bool ModalGuardEsc()    { return (LONG)(GetTickCount() - s_modalGuardEsc) < 0; }

static void Finish(bool applied);
void Open();
static void ImportWallpaperFromTab();

static bool InRect(float mx, float my, float x, float y, float w, float h)
{
    return mx >= x && mx <= x + w && my >= y && my <= y + h;
}

// ---------------------------------------------------------------- 布局
// ---------------------------------------------------------------- 弹窗位置 / 大小（像网址导航窗口一样可拖动缩放）
static void EnsurePanelGeo()
{
    if (s_geoLoaded) return;
    s_geoLoaded = true;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    const std::wstring ini = UserCfgFile(L"gallery.ini");
    s_gw = GetPrivateProfileIntW(L"gallery", L"w", 1180, ini.c_str());
    s_gh = GetPrivateProfileIntW(L"gallery", L"h", 760, ini.c_str());
    s_gx = GetPrivateProfileIntW(L"gallery", L"x", -99999, ini.c_str());
    s_gy = GetPrivateProfileIntW(L"gallery", L"y", -99999, ini.c_str());
    if (s_gw < kGalMinW) s_gw = kGalMinW;
    if (s_gh < kGalMinH) s_gh = kGalMinH;
    if (s_gw > sw - 20) s_gw = sw - 20;
    if (s_gh > sh - 60) s_gh = sh - 60;
    if (s_gx == -99999 || s_gy == -99999) {
        s_gx = (sw - s_gw) / 2;
        s_gy = (sh - s_gh) / 2;
    }
    if (s_gx < -(s_gw - 120)) s_gx = -(s_gw - 120);
    if (s_gx > sw - 120) s_gx = sw - 120;
    if (s_gy < 0) s_gy = 0;
    if (s_gy > sh - 80) s_gy = sh - 80;
}

static void SavePanelGeo()
{
    const std::wstring ini = UserCfgFile(L"gallery.ini");
    wchar_t buf[32];
    swprintf_s(buf, L"%d", s_gx); WritePrivateProfileStringW(L"gallery", L"x", buf, ini.c_str());
    swprintf_s(buf, L"%d", s_gy); WritePrivateProfileStringW(L"gallery", L"y", buf, ini.c_str());
    swprintf_s(buf, L"%d", s_gw); WritePrivateProfileStringW(L"gallery", L"w", buf, ini.c_str());
    swprintf_s(buf, L"%d", s_gh); WritePrivateProfileStringW(L"gallery", L"h", buf, ini.c_str());
}

static void ClampPanelGeo()
{
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (s_gw < kGalMinW) s_gw = kGalMinW;
    if (s_gh < kGalMinH) s_gh = kGalMinH;
    if (s_gw > sw - 20) s_gw = sw - 20;
    if (s_gh > sh - 60) s_gh = sh - 60;
    if (s_gx < -(s_gw - 120)) s_gx = -(s_gw - 120);
    if (s_gx > sw - 120) s_gx = sw - 120;
    if (s_gy < 0) s_gy = 0;
    if (s_gy > sh - 80) s_gy = sh - 80;
}

static GLayout CalcLayout(int W, int H)
{
    (void)W; (void)H;
    EnsurePanelGeo();
    GLayout L = {};
    L.px = (float)s_gx; L.py = (float)s_gy;
    L.pw = (float)s_gw; L.ph = (float)s_gh;
    L.cx = L.px + 28.0f;
    L.cy = L.py + 72.0f;
    L.cw = L.pw - 56.0f;
    L.ch = L.ph - 72.0f - 64.0f;
    L.gap = 16.0f;
    L.cardW = (L.cw - 3.0f * L.gap) / 4.0f;
    if (L.cardW < 80.0f) L.cardW = 80.0f;
    L.imgH = (L.cardW - 12.0f) * 9.0f / 16.0f;
    L.cardH = 6.0f + L.imgH + 4.0f + 24.0f;
    int rows = (int)((L.ch + L.gap) / (L.cardH + L.gap));
    if (rows < 1) rows = 1;
    if (rows > 3) rows = 3;
    L.rows = rows;
    L.per = rows * 4;
    return L;
}

static bool PanelGripAt(const GLayout& L, float mx, float my)
{
    return mx >= L.px + L.pw - (float)kGalGrip && mx <= L.px + L.pw &&
           my >= L.py + L.ph - (float)kGalGrip && my <= L.py + L.ph;
}

static void CardPos(const GLayout& L, int slot, float& x, float& y)
{
    const int col = slot % 4, row = slot / 4;
    x = L.cx + (float)col * (L.cardW + L.gap);
    y = L.cy + (float)row * (L.cardH + L.gap);
}

static int HitCard(const GLayout& L, float mx, float my)
{
    if (mx < L.cx || my < L.cy || mx >= L.cx + L.cw || my >= L.cy + L.ch) return -1;
    for (int i = 0; i < L.per; ++i) {
        float x = 0, y = 0;
        CardPos(L, i, x, y);
        if (mx >= x && mx <= x + L.cardW && my >= y && my <= y + L.cardH) return i;
    }
    return -1;
}

static const wchar_t* kTabNames[4] = { L"动态壁纸", L"在线壁纸", L"本地壁纸", L"壁纸 LOGO" };
static const wchar_t* kTabNamesEn[4] = { L"Dynamic", L"Online", L"Local", L"LOGO" };
static const wchar_t* TabName(int i) { return Tr(kTabNames[i], kTabNamesEn[i]); }
static const int kTabCount = 4;
static const float kTabW = 112.0f, kTabH = 34.0f;

static void TabRect(const GLayout& L, int i, float& x, float& y)
{
    x = L.px + 132.0f + (float)i * (kTabW + 8.0f);
    y = L.py + 16.0f;
}

static void CloseRect(const GLayout& L, float& x, float& y)
{
    x = L.px + L.pw - 52.0f;
    y = L.py + 16.0f;
}

static void PreviewBarRect(int W, int H, float& bx, float& by, float& bw, float& bh)
{
    bw = (float)W - 80.0f;
    if (bw > 1280.0f) bw = 1280.0f;
    bh = 108.0f;
    bx = ((float)W - bw) * 0.5f;
    by = (float)H - bh - 42.0f;
}

// 底部预览条里的缩略图：8 个全部排进条内，按条宽自适应，绝不超出圆角边框
static const float kMiniW = 84.0f, kMiniH = 47.25f, kMiniGap = 8.0f;

static void PreviewMiniSize(float bw, float& mw, float& mh, float& gap)
{
    gap = kMiniGap;
    const float leftReserve = 390.0f;   // 左侧留给标题、两行提示和「返回列表」
    float avail = bw - 24.0f - leftReserve - gap * (float)(kDynCount - 1);
    mw = avail / (float)kDynCount;
    if (mw > kMiniW) mw = kMiniW;
    if (mw < 36.0f)  mw = 36.0f;
    mh = mw * 9.0f / 16.0f;
}

static void PreviewMiniRect(float bx, float by, float bw, float bh, int i, float& x, float& y)
{
    float mw = 0, mh = 0, gap = 0;
    PreviewMiniSize(bw, mw, mh, gap);
    const float total = (float)kDynCount * mw + (float)(kDynCount - 1) * gap;
    x = bx + bw - 20.0f - total + (float)i * (mw + gap);
    y = by + (bh - mh) * 0.5f;
}

// 预览条里的「返回列表」按钮
static void PreviewBackRect(float bx, float by, float& x, float& y)
{
    x = bx + 150.0f;
    y = by + 16.0f;
}

// 预览画面右上角的「退出预览」按钮（始终浮在桌面预览画面上，显眼红色胶囊）
static void PreviewExitRect(int W, int H, float& x, float& y, float& w, float& h)
{
    w = 196.0f;
    h = 50.0f;
    x = (float)W - w - 28.0f;
    y = 46.0f;
    if (x < 24.0f) x = 24.0f;
    if (y > (float)H - h - 24.0f) y = (float)H - h - 24.0f;
    if (y < 24.0f) y = 24.0f;
}

// 面板右上角的最小化按钮（放在关闭按钮左边）
static void MinimizeRect(const GLayout& L, float& x, float& y)
{
    x = L.px + L.pw - 94.0f;
    y = L.py + 16.0f;
}

// 标题栏右侧「自动壁纸」开关按钮（紧挨最小化按钮左边）
static const float kAutoBtnW = 156.0f, kAutoBtnH = 34.0f;
static void AutoBtnRect(const GLayout& L, float& x, float& y)
{
    x = L.px + L.pw - 94.0f - 12.0f - kAutoBtnW;
    y = L.py + 16.0f;
}
static bool AutoBtnFits(const GLayout& L)
{
    // 窄窗口时别压住标签页
    return L.px + L.pw - 94.0f - 12.0f - kAutoBtnW >= L.px + 132.0f + (float)kTabCount * (kTabW + 8.0f) + 10.0f;
}

// 动态壁纸页底部的「壁纸密度」调节条（− / 数值 / + / 复位）
static const float kDensBtnW = 32.0f, kDensBtnH = 26.0f, kDensResetW = 56.0f;
static float DensityBarY(const GLayout& L) { return L.py + L.ph - 60.0f; }
static void DensityMinusRect(const GLayout& L, float& x, float& y) { x = L.cx + 112.0f; y = DensityBarY(L); }
static void DensityPlusRect(const GLayout& L, float& x, float& y)  { x = L.cx + 188.0f; y = DensityBarY(L); }
static void DensityResetRect(const GLayout& L, float& x, float& y) { x = L.cx + 232.0f; y = DensityBarY(L); }

// ---- 壁纸 Logo 设置页（第 4 个标签）
static const wchar_t* kLogoPosNames[9] = {
    L"左上角", L"顶部居中", L"右上角",
    L"左侧居中", L"屏幕居中", L"右侧居中",
    L"左下角", L"底部居中", L"右下角"
};
static const wchar_t* kLogoPosNamesEn[9] = {
    L"Top Left", L"Top Center", L"Top Right",
    L"Middle Left", L"Center", L"Middle Right",
    L"Bottom Left", L"Bottom Center", L"Bottom Right"
};
static const wchar_t* LogoPosName(int i) { return Tr(kLogoPosNames[i], kLogoPosNamesEn[i]); }
static const float kLogoClearW = 74.0f;
static const float kLogoPosBtnW = 46.0f, kLogoPosBtnH = 32.0f, kLogoPosGapX = 6.0f, kLogoPosGapY = 6.0f;
static const float kLogoBtnW = 32.0f, kLogoBtnH = 26.0f, kLogoResetW = 56.0f;

static float LogoFormW(const GLayout& L)
{
    float w = L.cw * 0.58f;
    if (w > 660.0f) w = 660.0f;
    if (w < 320.0f) w = L.cw;
    return w;
}
static void LogoTextInputRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx + 96.0f;
    y = L.cy + 8.0f;
    w = LogoFormW(L) - 96.0f - kLogoClearW - 10.0f;
    if (w < 100.0f) w = 100.0f;
    h = 42.0f;
}
static void LogoTextClearRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    float ix = 0, iy = 0, iw = 0, ih = 0;
    LogoTextInputRect(L, ix, iy, iw, ih);
    x = ix + iw + 10.0f; y = iy; w = kLogoClearW; h = ih;
}
static void LogoImgThumbRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx + 96.0f; y = L.cy + 74.0f; w = 148.0f; h = 84.0f;
}
static void LogoImgPickRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx + 96.0f + 148.0f + 14.0f; y = L.cy + 82.0f; w = 128.0f; h = 36.0f;
}
static void LogoImgClearRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    float px = 0, py = 0, pw = 0, ph = 0;
    LogoImgPickRect(L, px, py, pw, ph);
    x = px + pw + 10.0f; y = py; w = 96.0f; h = ph;
}
static void LogoPosBtnRect(const GLayout& L, int i, float& x, float& y)
{
    x = L.cx + 96.0f + (float)(i % 3) * (kLogoPosBtnW + kLogoPosGapX);
    y = L.cy + 190.0f + (float)(i / 3) * (kLogoPosBtnH + kLogoPosGapY);
}
static float LogoSizeBarY(const GLayout& L) { return L.cy + 336.0f; }
static void LogoSizeMinusRect(const GLayout& L, float& x, float& y) { x = L.cx + 96.0f; y = LogoSizeBarY(L); }
static void LogoSizePlusRect(const GLayout& L, float& x, float& y)  { x = L.cx + 96.0f + 88.0f; y = LogoSizeBarY(L); }
static void LogoSizeResetRect(const GLayout& L, float& x, float& y) { x = L.cx + 96.0f + 128.0f; y = LogoSizeBarY(L); }
static void LogoPreviewRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx + LogoFormW(L) + 28.0f;
    w = (L.cx + L.cw) - x;
    if (w > 420.0f) w = 420.0f;
    if (w < 160.0f) w = 160.0f;
    y = L.cy + 14.0f;
    h = w * 9.0f / 16.0f;
}

// 动态壁纸卡片悬停时左上角的「预览」按钮
static void PreviewBtnRect(const GLayout& L, int slot, float& x, float& y, float& w, float& h)
{
    float cx = 0, cy = 0;
    CardPos(L, slot, cx, cy);
    w = 82.0f; h = 26.0f;
    x = cx + 16.0f; y = cy + 16.0f;
}

// 最小化后停在任务栏上方的常驻小浮条（不会自动隐藏）
static void ChipRect(int W, int H, float& x, float& y, float& w, float& h)
{
    w = 360.0f; h = 56.0f;
    x = ((float)W - w) * 0.5f;
    y = (float)H - 48.0f - 24.0f - h;
}

// 面板真正处于「展开/预览」态时才独占桌面输入；最小化成浮条后桌面必须照常可用
// （否则鼠标点图标/空白、右键菜单、滚轮全被吃掉，看起来就像卡死）。
static bool IsPanelActive()
{
    return s_open && !s_minimized;
}

static bool IsMinimized()
{
    return s_open && s_minimized;
}

static bool ChipBounds(float& x, float& y, float& w, float& h)
{
    if (!IsMinimized()) return false;
    ChipRect(g.width, g.height, x, y, w, h);
    return true;
}

static bool IsChipAt(float mx, float my)
{
    float x = 0, y = 0, w = 0, h = 0;
    return ChipBounds(x, y, w, h) && InRect(mx, my, x, y, w, h);
}

// 面板展开时，右键点在面板外：关闭面板并交还给桌面原生右键菜单（返回 true 表示本帧已关闭）
static bool CloseIfOutside(float mx, float my)
{
    if (!s_open || s_minimized || s_preview) return false;
    const GLayout L = CalcLayout(g.width, g.height);
    if (mx >= L.px && mx <= L.px + L.pw && my >= L.py && my <= L.py + L.ph) return false;
    Finish(false);
    return true;
}

// ---------------------------------------------------------------- 文本贴图缓存（白色文字；透明度在绘制时给）
static void ReleaseTextCache()
{
    for (auto& kv : s_texts) kv.second.Release();
    s_texts.clear();
}

static TextLayer* GetText(Renderer& r, const std::wstring& text, int px, bool bold = false)
{
    if (text.empty() || !r.Device()) return nullptr;
    wchar_t suffix[48] = {};
    swprintf_s(suffix, L"#%d#%d", px, bold ? 1 : 0);
    const std::wstring key = text + suffix;
    auto it = s_texts.find(key);
    if (it == s_texts.end()) {
        TextLayer tl;
        if (!tl.Build(r.Device(), text.c_str(), px, 1200, 0, 1.0f, 1.0f, 1.0f, bold, false)) return nullptr;
        it = s_texts.emplace(key, tl).first;
    }
    return &it->second;
}

static void TextAt(Renderer& r, const std::wstring& text, int px, float x, float y, float alpha, bool bold = false)
{
    if (TextLayer* t = GetText(r, text, px, bold)) r.DrawText(*t, x, y, alpha);
}

// 彩色文字（用于小组件样式预览里的浅色卡片：深色字）
static TextLayer* GetTextTint(Renderer& r, const std::wstring& text, int px, bool bold, int tr, int tg, int tb)
{
    if (text.empty() || !r.Device()) return nullptr;
    wchar_t suffix[64] = {};
    swprintf_s(suffix, L"#%d#%d#c%d_%d_%d", px, bold ? 1 : 0, tr, tg, tb);
    const std::wstring key = text + suffix;
    auto it = s_texts.find(key);
    if (it == s_texts.end()) {
        TextLayer tl;
        if (!tl.Build(r.Device(), text.c_str(), px, 1200, 0, tr / 255.0f, tg / 255.0f, tb / 255.0f, bold, false)) return nullptr;
        it = s_texts.emplace(key, tl).first;
    }
    return &it->second;
}

static void TextAtTint(Renderer& r, const std::wstring& text, int px, float x, float y, float alpha,
                       int tr, int tg, int tb, bool bold = false)
{
    if (TextLayer* t = GetTextTint(r, text, px, bold, tr, tg, tb)) r.DrawText(*t, x, y, alpha);
}

static void TextRightTint(Renderer& r, const std::wstring& text, int px, float rightX, float y, float alpha,
                          int tr, int tg, int tb, bool bold = false)
{
    if (TextLayer* t = GetTextTint(r, text, px, bold, tr, tg, tb))
        r.DrawText(*t, rightX - (float)t->w, y, alpha);
}

static void TextCenterTint(Renderer& r, const std::wstring& text, int px, float cx, float cy, float alpha,
                           int tr, int tg, int tb, bool bold = false)
{
    if (TextLayer* t = GetTextTint(r, text, px, bold, tr, tg, tb))
        r.DrawText(*t, cx - (float)t->w * 0.5f, cy - (float)t->h * 0.5f, alpha);
}

static void TextCenterAt(Renderer& r, const std::wstring& text, int px, float centerX, float centerY, float alpha, bool bold = false)
{
    if (TextLayer* t = GetText(r, text, px, bold))
        r.DrawText(*t, centerX - (float)t->w * 0.5f, centerY - (float)t->h * 0.5f, alpha);
}

static void TextCenter(Renderer& r, const std::wstring& text, int px, float centerX, float y, float alpha, bool bold = false)
{
    if (TextLayer* t = GetText(r, text, px, bold))
        r.DrawText(*t, centerX - (float)t->w * 0.5f, y, alpha);
}

static std::wstring Cut(const std::wstring& s, size_t maxChars)
{
    if (s.size() <= maxChars) return s;
    return s.substr(0, maxChars) + L"…";
}

// ---------------------------------------------------------------- 缩略图纹理与在线列表
static ID3D11ShaderResourceView* FileTex(const std::wstring& path)
{
    if (path.empty()) return nullptr;
    auto it = s_texs.find(path);
    if (it != s_texs.end()) return it->second;
    ID3D11ShaderResourceView* srv = g.renderer.LoadFileTexture(path.c_str(), nullptr, nullptr);
    if (srv) s_texs[path] = srv;
    return srv;
}

// 视频壁纸缩略图：解码首帧 → 居中裁切 16:9 → 区域平均缩到 384x216 → 纹理（按路径缓存）
static ID3D11ShaderResourceView* VideoThumbTex(const std::wstring& path)
{
    if (path.empty()) return nullptr;
    auto it = s_videoTexs.find(path);
    if (it != s_videoTexs.end()) return it->second;
    s_videoTexs[path] = nullptr;               // 先占位：失败也不每帧重试
    VideoPlayer vp;
    if (!vp.Open(path) || !vp.HasFrame()) return nullptr;
    const int sw = vp.FrameWidth(), sh = vp.FrameHeight();
    const BYTE* src = vp.FrameData();
    if (sw <= 0 || sh <= 0 || !src) return nullptr;

    const int dw = 384, dh = 216;
    std::vector<BYTE> dst((size_t)dw * dh * 4);
    const double srcAR = (double)sw / (double)sh, dstAR = (double)dw / (double)dh;
    int cw = sw, ch = sh, ox = 0, oy = 0;
    if (srcAR > dstAR) { cw = (int)(sh * dstAR + 0.5); ox = (sw - cw) / 2; }
    else               { ch = (int)(sw / dstAR + 0.5); oy = (sh - ch) / 2; }
    if (cw < 1) cw = 1;
    if (ch < 1) ch = 1;
    for (int y = 0; y < dh; ++y) {
        const int y0 = oy + y * ch / dh;
        int y1 = oy + (y + 1) * ch / dh;
        if (y1 <= y0) y1 = y0 + 1;
        if (y1 > oy + ch) y1 = oy + ch;
        for (int x = 0; x < dw; ++x) {
            const int x0 = ox + x * cw / dw;
            int x1 = ox + (x + 1) * cw / dw;
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > ox + cw) x1 = ox + cw;
            unsigned sr = 0, sg = 0, sb = 0, n = 0;
            for (int sy = y0; sy < y1; ++sy) {
                const BYTE* row = src + (size_t)sy * (size_t)sw * 4;
                for (int sx = x0; sx < x1; ++sx) {
                    const BYTE* p = row + (size_t)sx * 4;
                    sb += p[0]; sg += p[1]; sr += p[2]; ++n;
                }
            }
            if (!n) n = 1;
            BYTE* q = dst.data() + ((size_t)y * dw + x) * 4;
            q[0] = (BYTE)(sb / n); q[1] = (BYTE)(sg / n);
            q[2] = (BYTE)(sr / n); q[3] = 255;   // 视频帧 alpha 可能是 0，缩略图统一按不透明绘制
        }
    }
    ID3D11ShaderResourceView* srv = g.renderer.CreateTextureFromBGRA(dst.data(), dw, dh, dw * 4);
    if (srv) s_videoTexs[path] = srv;
    return srv;
}

static void RefreshOnline()
{
    s_online = onlinephotos::GalleryList();
    s_onlineTick = GetTickCount();
    if (s_online.empty()) s_onlineTick = 0;   // 还没拿到列表：保持 0 让刷新更勤快一点（但别每帧刷）
}

static int OnlinePages(const GLayout& L)
{
    const int n = (int)s_online.size();
    if (n <= 0) return 1;
    return (n + L.per - 1) / L.per;
}

// 内置动态壁纸的静态封面：把每个场景渲染一帧到后缓冲后读回缩小成 384x216 纹理（只做一次）
static void EnsureDynamicThumbs()
{
    if (s_dynThumbTried) return;
    if (!g.renderer.Ready() || g.scenes.empty()) return;
    s_dynThumbTried = true;
    const int saveIdx = g.sceneIndex;
    for (int i = 0; i < kDynCount; ++i) {
        const int sceneIdx = kDyn[i].scene;
        if (sceneIdx < 0 || sceneIdx >= (int)g.scenes.size()) continue;
        g.sceneIndex = sceneIdx;
        SceneInput in;
        in.dt = 0.016f;
        in.time = (sceneIdx == 9) ? 14.2f : (sceneIdx == 10) ? 14.0f : 8.0f;   // 星球日出取太阳升起一刻；狼啸月取对月狂啸姿态做封面
        in.mx = (float)g.width * 0.55f;
        in.my = (float)g.height * 0.45f;
        in.inside = false;
        in.held = false;
        in.clicked = false;
        in.width = g.width;
        in.height = g.height;
        Scene* sc = g.scenes[sceneIdx];
        sc->Update(in);
        sc->Render(g.renderer, in);
        ID3D11ShaderResourceView* srv = g.renderer.CaptureCurrentThumb(384, 216);
        if (srv) s_dynThumb[sceneIdx] = srv;
    }
    g.sceneIndex = saveIdx;
    LogA("wallgallery: dynamic thumbnail covers built");
}

// ---------------------------------------------------------------- 本地壁纸辅助
static std::wstring OsWallpaperPath()
{
    wchar_t buf[MAX_PATH * 2] = {};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, MAX_PATH * 2, buf, 0) && buf[0]) {
        const DWORD a = GetFileAttributesW(buf);
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) return buf;
    }
    return L"";
}

static void SetMsg(const std::wstring& m, DWORD ms = 3500)
{
    s_msg = m;
    s_msgUntil = GetTickCount() + ms;
}

// ---------------------------------------------------------------- 应用 / 关闭 / 预览
static void Finish(bool applied)
{
    if (!s_open) return;
    if (!applied && s_preview) {
        ApplyScene(s_savedScene);
        g.cfg = s_savedCfg;
        LogA("wallgallery: preview cancelled");
    }
    LogA(applied ? "wallgallery: applied & closed" : "wallgallery: closed (cancel)");
    components::HideEmbeddedTools();
    s_open = false;
    s_page = 0;
    s_preview = false;
    s_previewScene = -1;
    s_minimized = false;
    s_dlFile.clear();
    s_msg.clear();
    s_opacityDrag = false;
    s_logoDrag = false;
    s_logoDragMoved = false;
    ReleaseTextCache();
    nav::SetModalOpen(false);
    chrome::SetFloating(false);
}

// 退出全屏实时预览，回到选择器列表（不改配置）
static void CancelPreview()
{
    if (!s_preview) return;
    s_preview = false;
    s_previewScene = -1;
    ApplyScene(s_savedScene);
    g.cfg = s_savedCfg;
    LogA("wallgallery: preview cancelled");
}

// 显式进入整屏实时预览（只有点卡片上的「预览」按钮才会进，不再悬停自动藏起面板）
static void StartPreview(int scene)
{
    if (scene < 0 || scene >= (int)g.scenes.size()) return;
    s_preview = true;
    s_previewScene = scene;
    ApplyScene(scene);          // 只临时切换，不写配置
    LogA("wallgallery: preview start");
}

static void ApplyDynamic(int scene)
{
    if (scene < 0 || scene >= (int)g.scenes.size()) return;
    ApplyScene(scene);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    Finish(true);
}

static bool ApplyOnlineFile(const std::wstring& path)
{
    if (!g_imageScene || path.empty()) return false;
    if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    if (!g_imageScene->Open(g.renderer, path)) return false;
    g.cfg.autoPhoto = WideToUtf8(path);
    ApplyScene(3);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    return true;
}

// 本地页卡片当前应展示的图片 / 视频路径（选择后用于缩略图）
static std::wstring LocalImageThumbPath()
{
    const bool imgOpen = g_imageScene && g_imageScene->IsOpen();
    const bool onlineCur = imgOpen && onlinephotos::IsOnlinePath(g_imageScene->File());
    if (imgOpen && !onlineCur) return g_imageScene->File();
    if (!g.cfg.image.empty()) return Utf8ToWide(g.cfg.image);
    return L"";
}

static std::wstring LocalVideoThumbPath()
{
    if (!g.cfg.video.empty()) {
        const std::wstring p = Utf8ToWide(g.cfg.video);
        if (GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    if (g_videoScene && g_videoScene->IsOpen()) return g_videoScene->File();
    return L"";
}

// 点本地页「导入壁纸」：统一文件框同时接受图片、视频和动态壁纸（本地 HTML / Wallpaper Engine 工程）
static void ImportWallpaperFromTab()
{
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = g.trayHost ? g.trayHost : g.hwnd;
    of.lpstrFilter = UiIsEN()
        ? L"All Wallpapers (Image / Video / Interactive)\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp;*.html;*.htm;*.json\0Images\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0Videos\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp\0Interactive (HTML / project.json)\0*.html;*.htm;*.json\0All Files\0*.*\0"
        : L"所有壁纸（图片 / 视频 / 动态壁纸）\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp;*.html;*.htm;*.json\0图片壁纸\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0视频壁纸\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp\0交互壁纸（HTML / project.json）\0*.html;*.htm;*.json\0所有文件\0*.*\0";
    of.lpstrTitle = Tr(L"导入壁纸（图片 / 视频 / 动态壁纸）",
                       L"Import Wallpaper (Image / Video / Dynamic Wallpaper)");
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    Finish(false);
    const BOOL picked = GetOpenFileNameW(&of);
    s_modalGuardClicks = GetTickCount() + 450;
    s_modalGuardEsc = GetTickCount() + 450;
    if (!picked) { Open(); s_tab = 2; return; }

    const std::wstring path(file);
    std::wstring ext;
    {
        const size_t d = path.find_last_of(L'.');
        const size_t sl = path.find_last_of(L"\\/");
        if (d != std::wstring::npos && (sl == std::wstring::npos || d > sl)) {
            ext = path.substr(d);
            for (wchar_t& c : ext) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
        }
    }
    if (ext == L".html" || ext == L".htm" || ext == L".json") {
        std::wstring html, err;
        if (!webwall::ResolveEntry(path, html, &err)) {
            Open(); s_tab = 2;
            SetMsg(Tr(L"无法导入交互壁纸：", L"Cannot import interactive wallpaper: ") + err, 5000);
            return;
        }
        g.cfg.interactive = WideToUtf8(html);
        ApplyScene(kInteractiveScene);
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        Finish(true);
        return;
    }
    const bool isImage = (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".bmp" ||
                          ext == L".gif" || ext == L".tif" || ext == L".tiff");
    if (isImage) {
        if (!g_imageScene || !g_imageScene->Open(g.renderer, path)) {
            Open(); s_tab = 2;
            SetMsg(Tr(L"无法打开这张图片，请更换 PNG / JPG / BMP 等格式", L"Cannot open this image. Try PNG / JPG / BMP."), 5000);
            return;
        }
        g.cfg.image = WideToUtf8(path);
        g.cfg.autoPhoto.clear();
        ApplyScene(3);
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        Finish(true);
        return;
    }
    if (!g_videoScene || !g_videoScene->Open(path)) {
        const std::wstring why = (g_videoScene && !g_videoScene->Error().empty())
            ? g_videoScene->Error() : Tr(L"不支持的壁纸格式", L"Unsupported wallpaper format");
        Open(); s_tab = 2;
        SetMsg(Tr(L"导入失败：", L"Import failed: ") + why, 5000);
        return;
    }
    g.cfg.video = WideToUtf8(path);
    ApplyScene(2);
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    Finish(true);
}

static void LocalClick(int kind)
{
    switch (kind) {
    case LC_DESKTOP:
        ApplyScene(8);
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        Finish(true);
        break;
    case LC_IMPORT:
        ImportWallpaperFromTab();   // 唯一导入框：图片 / 视频 / 动态壁纸（含交互壁纸）
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- 壁纸 Logo 设置页逻辑
// 预览区里的整屏壁纸映射（与 walllogo::DrawPreview 的内部矩形一致，供 LOGO 拖动坐标换算）
static bool LogoPreviewMap(const GLayout& L, int W, int H,
                           float& px, float& py, float& pw, float& ph,
                           float& k, float& ox, float& oy)
{
    if (W <= 0 || H <= 0) return false;
    LogoPreviewRect(L, px, py, pw, ph);
    const float ix = px + 1.0f, iy = py + 1.0f, iw = pw - 2.0f, ih = ph - 2.0f;
    k = std::min(iw / (float)W, ih / (float)H);
    if (k <= 0.0f) return false;
    ox = ix + (iw - (float)W * k) * 0.5f;
    oy = iy + (ih - (float)H * k) * 0.5f;
    return true;
}

static void LogoCommit()
{
    // 同步「预览取消」用的快照，避免退出实时预览时把 Logo 设置一并回滚
    s_savedCfg.logoText = g.cfg.logoText;
    s_savedCfg.logoImage = g.cfg.logoImage;
    s_savedCfg.logoPos = g.cfg.logoPos;
    s_savedCfg.logoSize = g.cfg.logoSize;
    s_savedCfg.logoX = g.cfg.logoX;
    s_savedCfg.logoY = g.cfg.logoY;
    SaveConfig(g.cfgPath, g.cfg);
    LogA("logo: config updated");
}

static void LogoEditText()
{
    std::wstring out;
    const std::wstring cur = Utf8ToWide(g.cfg.logoText);
    const bool ok = PromptText(g.trayHost ? g.trayHost : g.hwnd, Tr(L"壁纸 Logo 文字", L"Wallpaper Logo Text"),
                               Tr(L"输入显示在壁纸上的 Logo 文字（支持中文；留空确定 = 不显示文字）", L"Enter the Logo text shown on the wallpaper (leave empty for no text)"),
                               cur, out, true);
    s_modalGuardClicks = GetTickCount() + 450;   // 弹窗里的点击别当成选择器点击
    s_modalGuardEsc = GetTickCount() + 450;      // 弹窗里按 Esc 关掉弹窗，不应连带关掉选择器
    if (!ok) return;
    std::wstring t;
    for (wchar_t c : out) { if (c != L'\r' && c != L'\n' && c != L'\t') t.push_back(c); }
    size_t a = 0, b = t.size();
    while (a < b && t[a] == L' ') ++a;
    while (b > a && t[b - 1] == L' ') --b;
    t = t.substr(a, b - a);
    if (t.size() > 60) t.resize(60);
    g.cfg.logoText = WideToUtf8(t);
    LogoCommit();
    SetMsg(t.empty() ? Tr(L"已清空 Logo 文字", L"Logo text cleared") : Tr(L"Logo 文字已保存，已显示在壁纸上", L"Logo text saved and shown on the wallpaper"));
}

static void LogoChooseImage()
{
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = g.trayHost ? g.trayHost : g.hwnd;
    of.lpstrFilter = UiIsEN() ? L"Images\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.ico\0All files\0*.*\0" : L"图片文件\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff;*.ico\0所有文件\0*.*\0";
    of.lpstrTitle = Tr(L"选择壁纸 Logo 图片（推荐透明底 PNG）", L"Choose Wallpaper Logo Image (transparent PNG recommended)");
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    const BOOL picked = GetOpenFileNameW(&of);
    s_modalGuardClicks = GetTickCount() + 450;
    s_modalGuardEsc = GetTickCount() + 450;
    if (!picked) return;
    const std::wstring path(file);
    if (!walllogo::LoadImage(g.renderer, path)) {
        SetMsg(Tr(L"无法读取这张图片，请换 PNG / JPG / BMP 试试", L"Cannot read this image. Try PNG / JPG / BMP."));
        return;
    }
    g.cfg.logoImage = WideToUtf8(path);
    LogoCommit();
    SetMsg(Tr(L"Logo 图片已保存，已显示在壁纸上", L"Logo image saved and shown on the wallpaper"));
}

static void LogoTabClick(const GLayout& L, float mx, float my)
{
    // 文字输入 / 清空
    {
        float x = 0, y = 0, w = 0, h = 0;
        LogoTextInputRect(L, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) { LogoEditText(); return; }
        LogoTextClearRect(L, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) {
            if (!g.cfg.logoText.empty()) { g.cfg.logoText.clear(); LogoCommit(); SetMsg(Tr(L"已清空 Logo 文字", L"Logo text cleared")); }
            return;
        }
    }
    // 图片：点缩略图或「选择图片…」都能选，「清除」清掉
    {
        float x = 0, y = 0, w = 0, h = 0;
        LogoImgThumbRect(L, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) { LogoChooseImage(); return; }
        LogoImgPickRect(L, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) { LogoChooseImage(); return; }
        LogoImgClearRect(L, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) {
            if (!g.cfg.logoImage.empty()) { g.cfg.logoImage.clear(); LogoCommit(); SetMsg(Tr(L"已清除 Logo 图片", L"Logo image cleared")); }
            return;
        }
    }
    // 九宫格位置（点任意宫格 = 回到预设位置；手动摆放状态自动取消）
    for (int i = 0; i < 9; ++i) {
        float x = 0, y = 0;
        LogoPosBtnRect(L, i, x, y);
        if (InRect(mx, my, x, y, kLogoPosBtnW, kLogoPosBtnH)) {
            s_logoDrag = false;
            if (g.cfg.logoPos != i || g.cfg.logoX >= 0.0f || g.cfg.logoY >= 0.0f) {
                g.cfg.logoPos = i;
                g.cfg.logoX = -1.0f;
                g.cfg.logoY = -1.0f;
                LogoCommit();
                SetMsg(std::wstring(Tr(L"Logo 位置：", L"Logo position: ")) + LogoPosName(i));
            }
            return;
        }
    }
    // 右侧预览区：按住 Logo 直接拖动，自由调整位置（松手后保存）
    if (walllogo::HasLogo(g.cfg)) {
        float px = 0, py = 0, pw = 0, ph = 0, k = 1.0f, ox = 0, oy = 0;
        if (LogoPreviewMap(L, g.width, g.height, px, py, pw, ph, k, ox, oy) &&
            InRect(mx, my, px, py, pw, ph)) {
            float bx = 0, by = 0, bw = 0, bh = 0;
            if (walllogo::Bounds(g.renderer, g.width, g.height, g.cfg, bx, by, bw, bh)) {
                const float lx = ox + bx * k, ly = oy + by * k;
                const float lw = bw * k, lh = bh * k;
                const float tol = 16.0f;   // 小 Logo 也容易按住
                if (InRect(mx, my, lx - tol, ly - tol, lw + tol * 2.0f, lh + tol * 2.0f)) {
                    const float sx = (mx - ox) / k, sy = (my - oy) / k;
                    s_logoDrag = true;
                    s_logoDragMoved = false;
                    s_logoDragOffX = (bx + bw * 0.5f) - sx;
                    s_logoDragOffY = (by + bh * 0.5f) - sy;
                    s_logoDragCx = bx + bw * 0.5f;
                    s_logoDragCy = by + bh * 0.5f;
                    return;
                }
            }
        }
    }
    // 大小 − / + / 复位
    {
        float x1 = 0, y1 = 0, x2 = 0, y2 = 0, rx = 0, ry = 0;
        LogoSizeMinusRect(L, x1, y1);
        LogoSizePlusRect(L, x2, y2);
        LogoSizeResetRect(L, rx, ry);
        if (InRect(mx, my, x1, y1, kLogoBtnW, kLogoBtnH)) {
            if (g.cfg.logoSize > 50) {
                g.cfg.logoSize -= 10; if (g.cfg.logoSize < 50) g.cfg.logoSize = 50;
                LogoCommit(); SetMsg(Tr(L"Logo 大小 ", L"Logo size ") + std::to_wstring(g.cfg.logoSize) + L"%");
            }
            return;
        }
        if (InRect(mx, my, x2, y2, kLogoBtnW, kLogoBtnH)) {
            if (g.cfg.logoSize < 200) {
                g.cfg.logoSize += 10; if (g.cfg.logoSize > 200) g.cfg.logoSize = 200;
                LogoCommit(); SetMsg(Tr(L"Logo 大小 ", L"Logo size ") + std::to_wstring(g.cfg.logoSize) + L"%");
            }
            return;
        }
        if (InRect(mx, my, rx, ry, kLogoResetW, kLogoBtnH)) {
            g.cfg.logoSize = 100;
            LogoCommit();
            SetMsg(Tr(L"Logo 大小已复位 100%", L"Logo size reset to 100%"));
            return;
        }
    }
}

static bool LogoHandAt(const GLayout& L, float mx, float my)
{
    float x = 0, y = 0, w = 0, h = 0;
    LogoTextInputRect(L, x, y, w, h);
    if (InRect(mx, my, x, y, w, h)) return true;
    LogoTextClearRect(L, x, y, w, h);
    if (InRect(mx, my, x, y, w, h)) return true;
    LogoImgThumbRect(L, x, y, w, h);
    if (InRect(mx, my, x, y, w, h)) return true;
    LogoImgPickRect(L, x, y, w, h);
    if (InRect(mx, my, x, y, w, h)) return true;
    LogoImgClearRect(L, x, y, w, h);
    if (InRect(mx, my, x, y, w, h)) return true;
    for (int i = 0; i < 9; ++i) {
        LogoPosBtnRect(L, i, x, y);
        if (InRect(mx, my, x, y, kLogoPosBtnW, kLogoPosBtnH)) return true;
    }
    LogoSizeMinusRect(L, x, y); if (InRect(mx, my, x, y, kLogoBtnW, kLogoBtnH)) return true;
    LogoSizePlusRect(L, x, y);  if (InRect(mx, my, x, y, kLogoBtnW, kLogoBtnH)) return true;
    LogoSizeResetRect(L, x, y); if (InRect(mx, my, x, y, kLogoResetW, kLogoBtnH)) return true;
    return false;
}

// ---------------------------------------------------------------- 绘制
static void DrawPillBtn(Renderer& r, float x, float y, float w, float h,
                        const std::wstring& label, int px, bool hover, bool enabled)
{
    const float ba = !enabled ? 0.04f : (hover ? 0.20f : 0.10f);
    r.DrawRoundRect(x, y, w, h, 8.0f, 1, 1, 1, ba, 1, 1, 1, ba, 1.0f, 1, 1, 1, enabled ? 0.18f : 0.06f);
    if (TextLayer* t = GetText(r, label, px, false))
        r.DrawText(*t, x + (w - (float)t->w) * 0.5f, y + (h - (float)t->h) * 0.5f, enabled ? 0.92f : 0.36f);
}

static void DrawCard(Renderer& r, const GLayout& L, float x, float y,
                     ID3D11ShaderResourceView* srv, const std::wstring& title,
                     const std::wstring& ph, const std::wstring& badge,
                     bool hover, bool current)
{
    const float w = L.cardW, h = L.cardH, rad = 12.0f;
    // 卡片底
    r.DrawRoundRect(x, y, w, h, rad,
                    1, 1, 1, hover ? 0.16f : 0.07f,
                    1, 1, 1, hover ? 0.10f : 0.04f,
                    1.0f, 1, 1, 1, hover ? 0.30f : 0.10f);
    const float ix = x + 6.0f, iy = y + 6.0f, iw = w - 12.0f, ih = L.imgH;
    if (srv) {
        r.DrawTexture(srv, ix, iy, iw, ih, 1.0f);
    } else {
        r.DrawRoundRect(ix, iy, iw, ih, 8.0f,
                        0.22f, 0.25f, 0.36f, 0.95f,
                        0.11f, 0.13f, 0.20f, 0.95f);
        TextCenterAt(r, ph, 16, ix + iw * 0.5f, iy + ih * 0.5f, 0.72f, true);
    }
    // 名称
    TextCenter(r, title, 14, x + w * 0.5f, y + 6.0f + ih + 4.0f, hover ? 1.0f : 0.86f);
    // 右上角小标签
    if (!badge.empty()) {
        if (TextLayer* t = GetText(r, badge, 11, false)) {
            const float bw = (float)t->w + 12.0f, bh = (float)t->h + 4.0f;
            const float bx = x + w - bw - 10.0f, by = y + 12.0f;
            r.DrawRoundRect(bx, by, bw, bh, bh * 0.5f, 0.04f, 0.05f, 0.08f, 0.78f, 0.04f, 0.05f, 0.08f, 0.78f);
            r.DrawText(*t, bx + 6.0f, by + 2.0f, 0.95f);
        }
    }
    // 高亮描边：当前使用（浅蓝）/ 鼠标悬停（白）
    if (current || hover) {
        r.DrawRoundRect(x, y, w, h, rad, 0, 0, 0, 0.0f, 0, 0, 0, 0.0f,
                        current ? 2.0f : 1.5f,
                        current ? 0.55f : 1.0f,
                        current ? 0.82f : 1.0f,
                        current ? 1.00f : 1.0f,
                        current ? 0.95f : 0.55f);
    }
}

// ---------------------------------------------------------------- 功能弹窗页面（桌面整理 / 桌面宠物 / 小组件 / 暂停与播放）
static const wchar_t* PageTitleText(int page)
{
    switch (page) {
    case 1: return Tr(L"桌面整理", L"Desktop Organizer");
    case 2: return Tr(L"桌面宠物", L"Desktop Pet");
    case 3: return Tr(L"小组件", L"Widgets");
    case 4: return Tr(L"壁纸动画", L"Wallpaper Animation");
    case 5: return Tr(L"电脑工具", L"PC Tools");
    default: return Tr(L"壁纸", L"Wallpaper");
    }
}

static const wchar_t* PageSubtitleText(int page)
{
    switch (page) {
    case 1: return Tr(L"桌面格子、图标归类与搜索框", L"Desktop groups, icon sorting and search box");
    case 2: return Tr(L"宠物形象、状态与互动", L"Pet skins, status and interaction");
    case 3: return Tr(L"小组件开关、搜索框与桌面组件", L"Widget switches, search box and desktop widgets");
    case 4: return Tr(L"暂停或继续动态壁纸", L"Pause or resume dynamic wallpaper");
    case 5: return Tr(L"常用动作与系统工具 · 二级导航", L"Quick actions and system tools");
    default: return L"";
    }
}

static const wchar_t* PageChipTitleText(int page)
{
    switch (page) {
    case 1: return Tr(L"桌面整理", L"Desktop Organizer");
    case 2: return Tr(L"桌面宠物", L"Desktop Pet");
    case 3: return Tr(L"小组件", L"Widgets");
    case 4: return Tr(L"壁纸动画", L"Wallpaper Animation");
    case 5: return Tr(L"电脑工具", L"PC Tools");
    default: return Tr(L"壁纸选择器", L"Wallpaper Gallery");
    }
}

static const wchar_t* PageChipGlyphText(int page)
{
    switch (page) {
    case 1: return Tr(L"整", L"O");
    case 2: return Tr(L"宠", L"P");
    case 3: return Tr(L"件", L"W");
    case 4: return Tr(L"播", L"P");
    case 5: return Tr(L"具", L"L");
    default: return Tr(L"壁", L"W");
    }
}

static const wchar_t* PageHintText(int page)
{
    switch (page) {
    case 1: return Tr(L"点击卡片执行操作 · 开关即时生效 · Esc 或右上角 × 关闭", L"Click a card to run it · Switches apply instantly · Esc or × to close");
    case 2: return Tr(L"切换宠物形象 / 启停宠物 / 调节鲸鱼娘动画 · Esc 或右上角 × 关闭", L"Switch pet skin / start or stop pet / tune Whale Girl animation · Esc or × to close");
    case 3: return Tr(L"点击卡片开关小组件 · 修改立即保存 · Esc 或右上角 × 关闭", L"Click cards to toggle widgets · Changes save instantly · Esc or × to close");
    case 4: return Tr(L"点击卡片切换动画状态 · Esc 或右上角 × 关闭", L"Click a card to toggle animation · Esc or × to close");
    case 5: return Tr(L"左侧选择工具，右侧直接操作 · Esc 或右上角 × 关闭", L"Pick a tool on the left, operate on the right · Esc or × to close");
    default: return L"";
    }
}

static const float kTidyTilesOff = 26.0f, kTidyTileH = 118.0f;
static const float kTidyRulesOff = 190.0f, kTidyRuleH = 72.0f;
static const float kTidyTogglesOff = 308.0f, kTidyToggleH = 72.0f;
static const float kTidyBtnsOff = 428.0f, kTidyBtnH = 42.0f;
static const float kPetStatusOff = 2.0f, kPetStatusH = 128.0f;
static const float kPetActionsOff = 150.0f, kPetActionH = 108.0f;
static const float kPetSkinOff = 302.0f, kPetSkinH = 118.0f;
static const float kPetAnimOff = 432.0f, kPetAnimH = 124.0f;   // 鲸鱼娘动画调节卡片
enum PetAnimCtl {
    PAC_SPD_MINUS = 0, PAC_SPD_PLUS, PAC_AMP_MINUS, PAC_AMP_PLUS,
    PAC_RESET, PAC_PRE_SLOW, PAC_PRE_STD, PAC_PRE_FAST,
    PAC_TOGGLES_BASE = 10,       // 10..18：播放/暂停、自动表演、头发、尾巴、眨眼、鱼鳍、气泡、全屏溜达、无聊捣蛋
    PAC_COUNT = 19
};
static void PetAnimRect(const GLayout& L, int ctl, float& x, float& y, float& w, float& h);
static void PetAnimClick(const GLayout& L, float mx, float my);
static const float kWidgetCardsOff = 24.0f, kWidgetCardH = 98.0f;
static const int kWidgetCols = 4;   // 小组件面板：一排 4 个横向卡片（共 17 个卡片，5 行排布，尺寸用下拉菜单）
static const int kWidgetCardCount = 17;
static const float kPauseCardsOff = 128.0f, kPauseCardH = 280.0f, kPauseCardW = 440.0f, kPauseGap = 28.0f;

// 小组件页自适应网格：面板高度较小时自动压缩卡片高度和行距，避免与透明度条重叠
struct WidgetGridMetrics {
    float off = 20.0f;
    int cols = kWidgetCols;
    int rows = (kWidgetCardCount + kWidgetCols - 1) / kWidgetCols;
    float cardH = kWidgetCardH;
    float gap = 16.0f;
    float opacityH = 52.0f;
    float hintH = 36.0f;
};

static WidgetGridMetrics WidgetGrid(const GLayout& L)
{
    WidgetGridMetrics m;
    const float reserve = m.off + 4.0f + m.opacityH + 8.0f + m.hintH + 8.0f;
    float avail = L.ch - reserve;
    if (avail < 0.0f) avail = 0.0f;
    m.gap = (avail < 440.0f) ? 8.0f : L.gap;
    float h = (avail - (float)(m.rows - 1) * m.gap) / (float)m.rows;
    if (h > kWidgetCardH) h = kWidgetCardH;
    if (h < 95.0f) h = 95.0f;
    m.cardH = h;
    return m;
}

static void WidgetCellRect(const GLayout& L, const WidgetGridMetrics& M, int idx,
                           float& x, float& y, float& w)
{
    w = (L.cw - M.gap * (float)(M.cols - 1)) / (float)M.cols;
    x = L.cx + (float)(idx % M.cols) * (w + M.gap);
    y = L.cy + M.off + (float)(idx / M.cols) * (M.cardH + M.gap);
}

static void GridCellRect(const GLayout& L, float top, int cols, int idx, float h,
                         float& x, float& y, float& w)
{
    const float gap = L.gap;
    w = (L.cw - gap * (float)(cols - 1)) / (float)cols;
    x = L.cx + (float)(idx % cols) * (w + gap);
    y = top + (float)(idx / cols) * (h + gap);
}

static void DrawTileBg(Renderer& r, float x, float y, float w, float h, bool hot,
                       bool current, bool enabled, float rad = 14.0f)
{
    const float a1 = !enabled ? 0.04f : (current ? 0.18f : (hot ? 0.16f : 0.07f));
    const float a2 = !enabled ? 0.02f : (current ? 0.12f : (hot ? 0.10f : 0.04f));
    const float br = current ? 0.55f : 1.0f;
    const float bg = current ? 0.82f : 1.0f;
    const float ba = !enabled ? 0.08f : (current ? 0.95f : (hot ? 0.34f : 0.12f));
    r.DrawRoundRect(x, y, w, h, rad, 1, 1, 1, a1, 1, 1, 1, a2,
                    current ? 2.0f : 1.0f, br, bg, 1.0f, ba);
}

static void DrawGlyphSquare(Renderer& r, float x, float y, float s, const std::wstring& glyph,
                            bool enabled = true, int tone = 0)
{
    const float a = enabled ? 0.94f : 0.36f;
    if (tone == 1)
        r.DrawRoundRect(x, y, s, s, s * 0.28f, 0.20f, 0.62f, 0.46f, a, 0.12f, 0.46f, 0.36f, a);
    else if (tone == 2)
        r.DrawRoundRect(x, y, s, s, s * 0.28f, 0.62f, 0.42f, 0.88f, a, 0.44f, 0.28f, 0.70f, a);
    else
        r.DrawRoundRect(x, y, s, s, s * 0.28f, 0.34f, 0.54f, 0.95f, a, 0.16f, 0.30f, 0.78f, a);
    TextCenterAt(r, glyph, (int)(s * 0.48f), x + s * 0.5f, y + s * 0.5f, enabled ? 0.98f : 0.5f, true);
}

static void DrawTogglePill(Renderer& r, float x, float y, bool on, bool enabled = true)
{
    const float w = 54.0f, h = 26.0f;
    const float a = enabled ? 1.0f : 0.45f;
    if (on)
        r.DrawRoundRect(x, y, w, h, h * 0.5f,
                        0.30f, 0.70f, 0.44f, a, 0.18f, 0.54f, 0.34f, a,
                        1.0f, 0.55f, 0.95f, 0.78f, 0.45f * a);
    else
        r.DrawRoundRect(x, y, w, h, h * 0.5f,
                        1, 1, 1, 0.14f * a, 1, 1, 1, 0.14f * a,
                        1.0f, 1, 1, 1, 0.20f * a);
    const float kx = on ? (x + w - 13.0f) : (x + 13.0f);
    r.DrawRoundRect(kx - 9.0f, y + h * 0.5f - 9.0f, 18.0f, 18.0f, 9.0f,
                    1, 1, 1, 0.96f * a, 0.86f, 0.89f, 0.93f, 0.96f * a);
}

static void DrawWideActionTile(Renderer& r, float x, float y, float w, float h,
                               const std::wstring& glyph, const std::wstring& title,
                               const std::wstring& desc, bool hot, bool enabled = true)
{
    DrawTileBg(r, x, y, w, h, hot, false, enabled);
    const float gs = 34.0f;
    DrawGlyphSquare(r, x + 12.0f, y + (h - gs) * 0.5f, gs, glyph, enabled, 0);
    const float ty = y + (h - 45.0f) * 0.5f;
    TextAt(r, title, 15, x + 56.0f, ty, enabled ? (hot ? 1.0f : 0.92f) : 0.38f, true);
    TextAt(r, Cut(desc, 26), 12, x + 56.0f, ty + 23.0f, enabled ? 0.58f : 0.28f);
    TextAt(r, L"›", 19, x + w - 24.0f, y + h * 0.5f - 13.0f, enabled ? (hot ? 0.95f : 0.42f) : 0.20f);
}

static void DrawWideToggleTile(Renderer& r, float x, float y, float w, float h,
                               const std::wstring& glyph, const std::wstring& title,
                               const std::wstring& desc, bool on, bool hot, bool enabled = true)
{
    DrawTileBg(r, x, y, w, h, hot, false, enabled);
    const float gs = 34.0f;
    DrawGlyphSquare(r, x + 12.0f, y + (h - gs) * 0.5f, gs, glyph, enabled, 1);
    const float ty = y + (h - 45.0f) * 0.5f;
    TextAt(r, title, 15, x + 56.0f, ty, enabled ? (hot ? 1.0f : 0.92f) : 0.38f, true);
    TextAt(r, Cut(desc, 20), 12, x + 56.0f, ty + 23.0f, enabled ? 0.58f : 0.28f);
    DrawTogglePill(r, x + w - 16.0f - 54.0f, y + (h - 26.0f) * 0.5f, on, enabled);
}

// ---- 桌面整理页
static void DrawTidyPage(Renderer& r, const GLayout& L, float mx, float my)
{
    struct TDef { const wchar_t* glyph; const wchar_t* title; const wchar_t* desc; };
    static const TDef kTiles[] = {
        { L"＋", Tr(L"新建桌面格子", L"New Desktop Group"), Tr(L"在桌面圈出一块区域，把图标归拢进来", L"Draw an area on the desktop to group icons into it") },
        { Tr(L"夹", L"D"), Tr(L"新建文件夹抽屉", L"New Folder Drawer"), Tr(L"映射已有文件夹，在桌面直接查看内容", L"Map an existing folder and view its contents on the desktop") },
        { Tr(L"整", L"O"), Tr(L"整理桌面图标", L"Organize Desktop Icons"), Tr(L"按格子规则自动整理一次桌面图标", L"Run the folder rules once to organize desktop icons") },
        { Tr(L"刷", L"R"), Tr(L"刷新桌面图标", L"Refresh Desktop Icons"), Tr(L"重新扫描桌面图标并刷新格子内容", L"Rescan desktop icons and refresh groups") },
    };
    TextAt(r, Tr(L"常用操作", L"Common Actions"), 13, L.cx, L.cy, 0.66f, true);
    for (int i = 0; i < 4; ++i) {
        float x = 0, y = 0, w = 0;
        GridCellRect(L, L.cy + kTidyTilesOff, 4, i, kTidyTileH, x, y, w);
        const bool hot = InRect(mx, my, x, y, w, kTidyTileH);
        DrawTileBg(r, x, y, w, kTidyTileH, hot, false, true);
        DrawGlyphSquare(r, x + 16.0f, y + 14.0f, 40.0f, kTiles[i].glyph, true, i % 3);
        TextAt(r, kTiles[i].title, 16, x + 68.0f, y + 22.0f, hot ? 1.0f : 0.92f, true);
        TextAt(r, Cut(kTiles[i].desc, 18), 12, x + 16.0f, y + 74.0f, 0.58f);
    }

    TextAt(r, Tr(L"自动归类", L"Auto-Sort"), 13, L.cx, L.cy + 164.0f, 0.66f, true);
    struct RDef { const wchar_t* glyph; const wchar_t* title; const wchar_t* desc; };
    static const RDef kRules[] = {
        { Tr(L"规", L"A"), Tr(L"自动归类规则…", L"Auto-Sort Rules…"), Tr(L"按名称 / 扩展名 / 来源，把新图标自动放进对应格子", L"Auto-place new icons into matching groups by name / extension / source") },
        { Tr(L"管", L"R"), Tr(L"管理自动归类规则…", L"Manage Auto-Sort Rules…"), Tr(L"查看、修改或删除已有的自动归类规则", L"View, edit or delete existing auto-sort rules") },
    };
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0, w = 0;
        GridCellRect(L, L.cy + kTidyRulesOff, 2, i, kTidyRuleH, x, y, w);
        DrawWideActionTile(r, x, y, w, kTidyRuleH, kRules[i].glyph, kRules[i].title, kRules[i].desc,
                           InRect(mx, my, x, y, w, kTidyRuleH));
    }

    TextAt(r, Tr(L"桌面显示", L"Desktop Display"), 13, L.cx, L.cy + 284.0f, 0.66f, true);
    struct GDef { const wchar_t* glyph; const wchar_t* title; const wchar_t* desc; };
    static const GDef kToggles[] = {
        { Tr(L"隐", L"H"), Tr(L"隐藏桌面图标", L"Hide Desktop Icons"), Tr(L"隐藏 Windows 原生桌面图标，只保留格子与壁纸", L"Hide native Windows desktop icons, keeping groups and wallpaper") },
        { Tr(L"搜", L"S"), Tr(L"桌面搜索框", L"Desktop Search Box"), Tr(L"在桌面显示搜索框，快速搜索本地文件与云文件", L"Show a search box on the desktop to find local and cloud files") },
    };
    const bool tgOn[2] = { g.icons.IconsHidden(), g.icons.SearchBoxOn() };
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0, w = 0;
        GridCellRect(L, L.cy + kTidyTogglesOff, 2, i, kTidyToggleH, x, y, w);
        DrawWideToggleTile(r, x, y, w, kTidyToggleH, kToggles[i].glyph, kToggles[i].title,
                           kToggles[i].desc, tgOn[i], InRect(mx, my, x, y, w, kTidyToggleH));
    }

    TextAt(r, Tr(L"桌面搜索框调节", L"Desktop Search Box"), 13, L.cx, L.cy + 406.0f, 0.66f, true);
    {
        const float by = L.cy + kTidyBtnsOff;
        float bx = L.cx;
        DrawPillBtn(r, bx, by, 120.0f, kTidyBtnH, Tr(L"位置复位", L"Reset Position"), 14, InRect(mx, my, bx, by, 120.0f, kTidyBtnH), true);
        bx += 132.0f;
        DrawPillBtn(r, bx, by, 96.0f, kTidyBtnH, Tr(L"放大", L"Larger"), 14, InRect(mx, my, bx, by, 96.0f, kTidyBtnH), true);
        bx += 108.0f;
        DrawPillBtn(r, bx, by, 96.0f, kTidyBtnH, Tr(L"缩小", L"Smaller"), 14, InRect(mx, my, bx, by, 96.0f, kTidyBtnH), true);
        bx += 108.0f;
        DrawPillBtn(r, bx, by, 132.0f, kTidyBtnH, Tr(L"本地搜索", L"Local Search"), 14, InRect(mx, my, bx, by, 132.0f, kTidyBtnH), true);
        TextAt(r, Tr(L"搜索框可拖动、可缩放；本地搜索支持按文件名快速查找", L"The search box is draggable and resizable; local search finds files by name"), 12, bx + 150.0f, by + 13.0f, 0.50f);
    }
}

static bool TidyHandAt(const GLayout& L, float mx, float my)
{
    float x = 0, y = 0, w = 0;
    for (int i = 0; i < 4; ++i) {
        GridCellRect(L, L.cy + kTidyTilesOff, 4, i, kTidyTileH, x, y, w);
        if (InRect(mx, my, x, y, w, kTidyTileH)) return true;
    }
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kTidyRulesOff, 2, i, kTidyRuleH, x, y, w);
        if (InRect(mx, my, x, y, w, kTidyRuleH)) return true;
    }
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kTidyTogglesOff, 2, i, kTidyToggleH, x, y, w);
        if (InRect(mx, my, x, y, w, kTidyToggleH)) return true;
    }
    const float by = L.cy + kTidyBtnsOff;
    float bx = L.cx;
    if (InRect(mx, my, bx, by, 120.0f, kTidyBtnH)) return true;
    bx += 132.0f;
    if (InRect(mx, my, bx, by, 96.0f, kTidyBtnH)) return true;
    bx += 108.0f;
    if (InRect(mx, my, bx, by, 96.0f, kTidyBtnH)) return true;
    bx += 108.0f;
    if (InRect(mx, my, bx, by, 132.0f, kTidyBtnH)) return true;
    return false;
}

static void TidyClick(const GLayout& L, float mx, float my)
{
    float x = 0, y = 0, w = 0;
    for (int i = 0; i < 4; ++i) {
        GridCellRect(L, L.cy + kTidyTilesOff, 4, i, kTidyTileH, x, y, w);
        if (!InRect(mx, my, x, y, w, kTidyTileH)) continue;
        const POINT mp = g.mousePos;
        switch (i) {
        case 0:
            Finish(false);
            g.icons.AddFenceAt((float)mp.x + 40.0f, (float)mp.y + 40.0f);
            break;
        case 1:
            Finish(false);
            AddPortalByPicker((float)mp.x + 40.0f, (float)mp.y + 40.0f, -1);
            break;
        case 2:
            g.icons.Organize(); g.icons.ReflowLoose(); g.icons.SaveMap(); TidyRealDesktopIcons();
            SetMsg(Tr(L"已整理桌面图标", L"Desktop icons organized"));
            break;
        default:
            g.icons.Refresh(g.renderer.Device(), g.width, g.height);
            TidyRealDesktopIcons();
            SetMsg(Tr(L"已刷新并重排桌面图标", L"Desktop icons refreshed and rearranged"));
            break;
        }
        return;
    }
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kTidyRulesOff, 2, i, kTidyRuleH, x, y, w);
        if (!InRect(mx, my, x, y, w, kTidyRuleH)) continue;
        Finish(false);
        if (i == 0) AddRuleByDialog(g.trayHost, std::wstring());
        else        ManageRulesDialog(g.trayHost);
        return;
    }
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kTidyTogglesOff, 2, i, kTidyToggleH, x, y, w);
        if (!InRect(mx, my, x, y, w, kTidyToggleH)) continue;
        if (i == 0) {
            ApplyDesktopIconsHidden(!g.icons.IconsHidden());
            SetMsg(g.icons.IconsHidden() ? Tr(L"已隐藏桌面图标", L"Desktop icons hidden") : Tr(L"已显示桌面图标", L"Desktop icons shown"));
        } else {
            g.icons.SetSearchBoxOn(!g.icons.SearchBoxOn());
            SetMsg(g.icons.SearchBoxOn() ? Tr(L"桌面搜索框已开启", L"Desktop search box turned on") : Tr(L"桌面搜索框已关闭", L"Desktop search box turned off"));
        }
        return;
    }
    const float by = L.cy + kTidyBtnsOff;
    float bx = L.cx;
    if (InRect(mx, my, bx, by, 120.0f, kTidyBtnH)) { g.icons.ResetSearchBoxPos(); SetMsg(Tr(L"搜索框位置已复位", L"Search box position reset")); return; }
    bx += 132.0f;
    if (InRect(mx, my, bx, by, 96.0f, kTidyBtnH)) { g.icons.NudgeSearchBoxSize(32.0f, 4.0f); SetMsg(Tr(L"搜索框已放大", L"Search box enlarged")); return; }
    bx += 108.0f;
    if (InRect(mx, my, bx, by, 96.0f, kTidyBtnH)) { g.icons.NudgeSearchBoxSize(-32.0f, -4.0f); SetMsg(Tr(L"搜索框已缩小", L"Search box shrunk")); return; }
    bx += 108.0f;
    if (InRect(mx, my, bx, by, 132.0f, kTidyBtnH)) { Finish(false); dwsearch::OpenWindow(g.inst, nullptr); return; }
}

// ---- 桌面宠物页
static void DrawPetPage(Renderer& r, const GLayout& L, float mx, float my)
{
    (void)mx; (void)my;
    const bool running = pet::IsRunning();
    const float sx = L.cx, sy = L.cy + kPetStatusOff, sw = L.cw, sh = kPetStatusH;
    DrawTileBg(r, sx, sy, sw, sh, false, false, true, 16.0f);
    DrawGlyphSquare(r, sx + 22.0f, sy + 26.0f, 76.0f, Tr(L"宠", L"P"), true, 1);
    TextAt(r, Tr(L"桌面宠物", L"Desktop Pet"), 22, sx + 120.0f, sy + 24.0f, 0.98f, true);
    TextAt(r, running ? Tr(L"运行中 · 会跟着你打字、移动鼠标、看视频，还会自己跳舞", L"Running · reacts to typing, mouse and videos, and dances on its own")
                      : Tr(L"未启动 · 点击下方「启动桌面宠物」把它叫出来", L"Stopped · Click “Start Desktop Pet” below to bring it out"),
           14, sx + 120.0f, sy + 62.0f, 0.70f);
    {
        const float pw = 96.0f, ph = 32.0f;
        const float px = sx + sw - pw - 24.0f, py = sy + 26.0f;
        if (running)
            r.DrawRoundRect(px, py, pw, ph, ph * 0.5f, 0.20f, 0.62f, 0.42f, 0.82f, 0.12f, 0.46f, 0.32f, 0.86f,
                            1.0f, 0.55f, 0.95f, 0.78f, 0.45f);
        else
            r.DrawRoundRect(px, py, pw, ph, ph * 0.5f, 1, 1, 1, 0.10f, 1, 1, 1, 0.10f,
                            1.0f, 1, 1, 1, 0.18f);
        TextCenterAt(r, running ? Tr(L"运行中", L"Running") : Tr(L"未启动", L"Stopped"), 13, px + pw * 0.5f, py + ph * 0.5f, 0.95f, true);
    }

    {
        float x = 0, y = 0, w = 0;
        GridCellRect(L, L.cy + kPetActionsOff, 2, 0, kPetActionH, x, y, w);
        DrawWideActionTile(r, x, y, w, kPetActionH, running ? Tr(L"前", L"F") : Tr(L"启", L"S"),
                           running ? Tr(L"前置桌面宠物", L"Bring Pet to Front") : Tr(L"启动桌面宠物", L"Start Desktop Pet"),
                           running ? Tr(L"把宠物窗口提到最前，和它互动", L"Bring the pet window to front and interact with it") : Tr(L"启动当前形象的宠物，让它出现在桌面上", L"Start the pet with the current skin and show it on the desktop"),
                           InRect(mx, my, x, y, w, kPetActionH));
        GridCellRect(L, L.cy + kPetActionsOff, 2, 1, kPetActionH, x, y, w);
        DrawWideActionTile(r, x, y, w, kPetActionH, Tr(L"退", L"Q"), Tr(L"退出桌面宠物", L"Exit Desktop Pet"),
                           running ? Tr(L"关闭宠物窗口，下次可在本面板重新启动", L"Close the pet window; you can restart it from this panel") : Tr(L"宠物当前未运行", L"Pet is not running"),
                           InRect(mx, my, x, y, w, kPetActionH), running);
    }

    const int curSkin = pet::Skin();
    TextAt(r, Tr(L"宠物形象", L"Pet Skins"), 13, L.cx, L.cy + 278.0f, 0.66f, true);
    struct SkinDef { const wchar_t* glyph; const wchar_t* title; const wchar_t* desc; int tone; };
    static const SkinDef kSkins[] = {
        { Tr(L"猫", L"C"), Tr(L"小橘猫", L"Orange Cat"), Tr(L"橘猫与电脑桌 · 敲键盘 / 推鼠标 / 陪看视频", L"Orange cat at a desk · types / pushes mouse / watches videos"), 1 },
        { Tr(L"鲸", L"W"), Tr(L"鲸鱼娘", L"Whale Girl"), Tr(L"蓝发 Q 版鲸鱼娘 · 全屏溜达 / 跳舞 / 无聊去踢图标", L"Blue-haired chibi whale girl · roams / dances / kicks icons"), 2 },
    };
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0, w = 0;
        GridCellRect(L, L.cy + kPetSkinOff, 2, i, kPetSkinH, x, y, w);
        const bool hot = InRect(mx, my, x, y, w, kPetSkinH);
        const bool cur = (curSkin == i);
        DrawTileBg(r, x, y, w, kPetSkinH, hot, cur, true, 16.0f);
        DrawGlyphSquare(r, x + 20.0f, y + 30.0f, 58.0f, kSkins[i].glyph, true, kSkins[i].tone);
        TextAt(r, kSkins[i].title, 18, x + 94.0f, y + 26.0f, cur ? 1.0f : 0.94f, true);
        TextAt(r, Cut(kSkins[i].desc, 26), 12, x + 94.0f, y + 62.0f, 0.60f);
        const float bw = 76.0f, bh = 26.0f;
        const float bx = x + w - bw - 16.0f, by = y + 16.0f;
        if (cur) {
            r.DrawRoundRect(bx, by, bw, bh, bh * 0.5f, 0.20f, 0.62f, 0.42f, 0.85f,
                            0.12f, 0.46f, 0.32f, 0.88f, 1.0f, 0.55f, 0.95f, 0.78f, 0.45f);
            TextCenterAt(r, Tr(L"使用中", L"In Use"), 12, bx + bw * 0.5f, by + bh * 0.5f, 0.96f, true);
        } else {
            r.DrawRoundRect(bx, by, bw, bh, bh * 0.5f, 1, 1, 1, hot ? 0.18f : 0.08f,
                            1, 1, 1, hot ? 0.18f : 0.08f, 1.0f, 1, 1, 1, hot ? 0.34f : 0.18f);
            TextCenterAt(r, Tr(L"点击选择", L"Click to Select"), 12, bx + bw * 0.5f, by + bh * 0.5f, hot ? 0.95f : 0.66f, true);
        }
    }

    // ---- 动画调节（鲸鱼娘的矢量动画：速度 / 幅度 / 暂停 / 自动表演 / 分部件开关）
    {
        const pet::AnimCfg ac = pet::Anim();
        const float ax = L.cx, ay = L.cy + kPetAnimOff, aw = L.cw, ah = kPetAnimH;
        DrawTileBg(r, ax, ay, aw, ah, false, curSkin == 1, true, 16.0f);
        TextAt(r, Tr(L"动画调节", L"Animation Settings"), 15, ax + 20.0f, ay + 9.0f, 0.94f, true);
        TextAt(r, curSkin == 1 ? Tr(L"鲸鱼娘（代码矢量绘制）· 改动实时生效，自动记住", L"Whale Girl (vector drawn) · Changes apply live and are saved")
                               : Tr(L"鲸鱼娘专属动画 · 切换到该形象后生效", L"Whale Girl animation · Applies when this skin is active"), 12, ax + 96.0f, ay + 12.0f, 0.56f);

        auto drawBtn = [&](int ctl, const wchar_t* text, int fs, bool active, bool enabled) {
            float bx = 0, by = 0, bw = 0, bh = 0;
            PetAnimRect(L, ctl, bx, by, bw, bh);
            const bool hot = enabled && InRect(mx, my, bx, by, bw, bh);
            if (active)
                r.DrawRoundRect(bx, by, bw, bh, 8.0f,
                                0.20f, 0.62f, 0.42f, hot ? 0.95f : 0.82f,
                                0.12f, 0.46f, 0.32f, hot ? 0.95f : 0.86f,
                                1.0f, 0.55f, 0.95f, 0.78f, hot ? 0.70f : 0.45f);
            else
                r.DrawRoundRect(bx, by, bw, bh, 8.0f,
                                1, 1, 1, !enabled ? 0.03f : (hot ? 0.20f : 0.10f),
                                1, 1, 1, !enabled ? 0.03f : (hot ? 0.20f : 0.10f),
                                1.0f, 1, 1, 1, !enabled ? 0.06f : (hot ? 0.36f : 0.18f));
            TextCenterAt(r, text, fs, bx + bw * 0.5f, by + bh * 0.5f - 1.0f,
                         !enabled ? 0.34f : (active ? 0.98f : (hot ? 0.96f : 0.80f)), active);
        };
        auto centerY = [&](int ctl) { float bx = 0, by = 0, bw = 0, bh = 0; PetAnimRect(L, ctl, bx, by, bw, bh); return by + bh * 0.5f; };

        wchar_t vbuf[32];
        // 速度
        TextAt(r, Tr(L"速度", L"Speed"), 13, ax + 22.0f, ay + 45.0f, 0.66f);
        drawBtn(PAC_SPD_MINUS, L"−", 16, false, ac.speed > 0.31f);
        drawBtn(PAC_SPD_PLUS, L"+", 16, false, ac.speed < 2.49f);
        swprintf_s(vbuf, L"%.1f×", (double)ac.speed);
        TextCenterAt(r, vbuf, 14, ax + 128.0f, centerY(PAC_SPD_MINUS) - 1.0f, 0.94f, true);
        // 幅度
        TextAt(r, Tr(L"幅度", L"Amplitude"), 13, ax + 206.0f, ay + 45.0f, 0.66f);
        drawBtn(PAC_AMP_MINUS, L"−", 16, false, ac.amp > 0.31f);
        drawBtn(PAC_AMP_PLUS, L"+", 16, false, ac.amp < 1.99f);
        swprintf_s(vbuf, L"%d%%", (int)(ac.amp * 100.0f + 0.5f));
        TextCenterAt(r, vbuf, 14, ax + 317.0f, centerY(PAC_AMP_MINUS) - 1.0f, 0.94f, true);
        // 重置 + 速度预设
        drawBtn(PAC_RESET, Tr(L"重置默认", L"Reset Defaults"), 12, false, true);
        drawBtn(PAC_PRE_SLOW, Tr(L"慢 0.6×", L"Slow 0.6×"), 12, std::fabs(ac.speed - 0.6f) < 0.05f, true);
        drawBtn(PAC_PRE_STD, Tr(L"标准 1.0×", L"Normal 1.0×"), 12, std::fabs(ac.speed - 1.0f) < 0.05f, true);
        drawBtn(PAC_PRE_FAST, Tr(L"快 1.6×", L"Fast 1.6×"), 12, std::fabs(ac.speed - 1.6f) < 0.05f, true);

        // 分部件 / 播放开关
        struct TogDef { const wchar_t* onText; const wchar_t* offText; bool on; };
        const TogDef togs[9] = {
            { Tr(L"● 播放中", L"● Playing"), Tr(L"○ 已暂停", L"○ Paused"), !ac.paused },
            { Tr(L"● 自动表演", L"● Auto Act"), Tr(L"○ 自动表演", L"○ Auto Act"), ac.autoAct },
            { Tr(L"● 头发飘动", L"● Hair Flow"), Tr(L"○ 头发飘动", L"○ Hair Flow"), ac.hair },
            { Tr(L"● 尾巴摆动", L"● Tail Sway"), Tr(L"○ 尾巴摆动", L"○ Tail Sway"), ac.tail },
            { Tr(L"● 自动眨眼", L"● Blink"), Tr(L"○ 自动眨眼", L"○ Blink"), ac.blink },
            { Tr(L"● 鱼鳍扇动", L"● Fins"), Tr(L"○ 鱼鳍扇动", L"○ Fins"), ac.fin },
            { Tr(L"● 海洋气泡", L"● Bubbles"), Tr(L"○ 海洋气泡", L"○ Bubbles"), ac.steam },
            { Tr(L"● 全屏溜达", L"● Roam"), Tr(L"○ 全屏溜达", L"○ Roam"), ac.roam },
            { Tr(L"● 会捣蛋", L"● Mischief"), Tr(L"○ 会捣蛋", L"○ Mischief"), ac.prank },
        };
        for (int i = 0; i < 9; ++i)
            drawBtn(PAC_TOGGLES_BASE + i, togs[i].on ? togs[i].onText : togs[i].offText, 11, togs[i].on, true);
    }
}

// 动画调节卡片的控件几何（绘制 / 命中 / 点击共用一套坐标）
static void PetAnimRect(const GLayout& L, int ctl, float& x, float& y, float& w, float& h)
{
    const float x0 = L.cx, y0 = L.cy + kPetAnimOff;
    h = 30.0f;
    y = y0 + 38.0f;
    if (ctl == PAC_SPD_MINUS)      { x = x0 + 66.0f;  w = 30.0f; }
    else if (ctl == PAC_SPD_PLUS)  { x = x0 + 160.0f; w = 30.0f; }
    else if (ctl == PAC_AMP_MINUS) { x = x0 + 252.0f; w = 30.0f; }
    else if (ctl == PAC_AMP_PLUS)  { x = x0 + 352.0f; w = 30.0f; }
    else if (ctl == PAC_RESET)     { x = x0 + 402.0f; w = 70.0f; }
    else if (ctl == PAC_PRE_SLOW)  { x = x0 + 492.0f; w = 68.0f; }
    else if (ctl == PAC_PRE_STD)   { x = x0 + 566.0f; w = 78.0f; }
    else if (ctl == PAC_PRE_FAST)  { x = x0 + 650.0f; w = 68.0f; }
    else {
        const int i = ctl - PAC_TOGGLES_BASE;
        const float gap = 5.0f;
        w = (L.cw - 40.0f - gap * 8.0f) / 9.0f;
        x = x0 + 20.0f + (float)i * (w + gap);
        y = y0 + 84.0f;
    }
}

static void PetAnimClick(const GLayout& L, float mx, float my)
{
    pet::AnimCfg c = pet::Anim();
    bool changed = false;
    std::wstring msg;
    wchar_t buf[64];
    float x = 0, y = 0, w = 0, h = 0;
    auto hit = [&](int ctl) {
        PetAnimRect(L, ctl, x, y, w, h);
        return InRect(mx, my, x, y, w, h);
    };
    if (hit(PAC_SPD_MINUS)) {
        c.speed = std::max(0.3f, std::min(2.5f, c.speed - 0.1f)); changed = true;
        if (UiIsEN()) swprintf_s(buf, L"Animation speed %.1f×", (double)c.speed); else swprintf_s(buf, L"动画速度 %.1f×", (double)c.speed); msg = buf;
    } else if (hit(PAC_SPD_PLUS)) {
        c.speed = std::max(0.3f, std::min(2.5f, c.speed + 0.1f)); changed = true;
        if (UiIsEN()) swprintf_s(buf, L"Animation speed %.1f×", (double)c.speed); else swprintf_s(buf, L"动画速度 %.1f×", (double)c.speed); msg = buf;
    } else if (hit(PAC_AMP_MINUS)) {
        c.amp = std::max(0.3f, std::min(2.0f, c.amp - 0.1f)); changed = true;
        if (UiIsEN()) swprintf_s(buf, L"Animation amplitude %d%%", (int)(c.amp * 100.0f + 0.5f)); else swprintf_s(buf, L"动作幅度 %d%%", (int)(c.amp * 100.0f + 0.5f)); msg = buf;
    } else if (hit(PAC_AMP_PLUS)) {
        c.amp = std::max(0.3f, std::min(2.0f, c.amp + 0.1f)); changed = true;
        if (UiIsEN()) swprintf_s(buf, L"Animation amplitude %d%%", (int)(c.amp * 100.0f + 0.5f)); else swprintf_s(buf, L"动作幅度 %d%%", (int)(c.amp * 100.0f + 0.5f)); msg = buf;
    } else if (hit(PAC_RESET)) {
        c = pet::AnimCfg(); changed = true;
        msg = Tr(L"已重置为默认动画（标准速度 · 100% 幅度）", L"Animation reset to defaults (normal speed · 100% amplitude)");
    } else if (hit(PAC_PRE_SLOW)) {
        c.speed = 0.6f; changed = true; msg = Tr(L"动画速度 0.6×（慢）", L"Animation speed 0.6× (Slow)");
    } else if (hit(PAC_PRE_STD)) {
        c.speed = 1.0f; changed = true; msg = Tr(L"动画速度 1.0×（标准）", L"Animation speed 1.0× (Normal)");
    } else if (hit(PAC_PRE_FAST)) {
        c.speed = 1.6f; changed = true; msg = Tr(L"动画速度 1.6×（快）", L"Animation speed 1.6× (Fast)");
    } else if (hit(PAC_TOGGLES_BASE + 0)) {
        c.paused = !c.paused; changed = true; msg = c.paused ? Tr(L"动画已暂停（定格）", L"Animation paused (frozen)") : Tr(L"动画继续播放", L"Animation resumed");
    } else if (hit(PAC_TOGGLES_BASE + 1)) {
        c.autoAct = !c.autoAct; changed = true; msg = c.autoAct ? Tr(L"已开启待机自动表演", L"Idle auto-act turned on") : Tr(L"已关闭待机自动表演（点击仍会表演）", L"Idle auto-act turned off (click still triggers actions)");
    } else if (hit(PAC_TOGGLES_BASE + 2)) {
        c.hair = !c.hair; changed = true; msg = c.hair ? Tr(L"头发飘动：开", L"Hair flow: On") : Tr(L"头发飘动：关", L"Hair flow: Off");
    } else if (hit(PAC_TOGGLES_BASE + 3)) {
        c.tail = !c.tail; changed = true; msg = c.tail ? Tr(L"尾巴摆动：开", L"Tail sway: On") : Tr(L"尾巴摆动：关", L"Tail sway: Off");
    } else if (hit(PAC_TOGGLES_BASE + 4)) {
        c.blink = !c.blink; changed = true; msg = c.blink ? Tr(L"自动眨眼：开", L"Auto blink: On") : Tr(L"自动眨眼：关", L"Auto blink: Off");
    } else if (hit(PAC_TOGGLES_BASE + 5)) {
        c.fin = !c.fin; changed = true; msg = c.fin ? Tr(L"鱼鳍扇动：开", L"Fins: On") : Tr(L"鱼鳍扇动：关", L"Fins: Off");
    } else if (hit(PAC_TOGGLES_BASE + 6)) {
        c.steam = !c.steam; changed = true; msg = c.steam ? Tr(L"海洋气泡：开", L"Ocean bubbles: On") : Tr(L"海洋气泡：关", L"Ocean bubbles: Off");
    } else if (hit(PAC_TOGGLES_BASE + 7)) {
        c.roam = !c.roam; changed = true;
        msg = c.roam ? Tr(L"全屏溜达：开（平时会在桌面上四处溜达）", L"Roam: On (she wanders around the desktop)")
                     : Tr(L"全屏溜达：关（乖乖待在一个地方，也不会跑去踢图标）", L"Roam: Off (she stays in one place and will not kick icons)");
    } else if (hit(PAC_TOGGLES_BASE + 8)) {
        c.prank = !c.prank; changed = true;
        msg = c.prank ? Tr(L"会捣蛋：开（约 45 秒不陪她玩，就溜达到一个图标面前把它踢飞；喂小鱼干或摸摸头就摆回去）", L"Mischief: On (after ~45s idle she kicks a desktop icon; feed or pet her to restore it)")
                      : Tr(L"会捣蛋：关（她会乖乖待着，不再动桌面图标）", L"Mischief: Off (she will stay put and not touch desktop icons)");
    }
    if (changed) {
        pet::SetAnim(c);
        if (!msg.empty()) SetMsg(msg);
    }
}

static bool PetHandAt(const GLayout& L, float mx, float my)
{
    float x = 0, y = 0, w = 0;
    GridCellRect(L, L.cy + kPetActionsOff, 2, 0, kPetActionH, x, y, w);
    if (InRect(mx, my, x, y, w, kPetActionH)) return true;
    GridCellRect(L, L.cy + kPetActionsOff, 2, 1, kPetActionH, x, y, w);
    if (InRect(mx, my, x, y, w, kPetActionH) && pet::IsRunning()) return true;
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kPetSkinOff, 2, i, kPetSkinH, x, y, w);
        if (InRect(mx, my, x, y, w, kPetSkinH)) return true;
    }
    for (int ctl = 0; ctl < PAC_COUNT; ++ctl) {
        float bh = 0;
        PetAnimRect(L, ctl, x, y, w, bh);
        if (InRect(mx, my, x, y, w, bh)) return true;
    }
    return false;
}

static void PetClick(const GLayout& L, float mx, float my)
{
    float x = 0, y = 0, w = 0;
    GridCellRect(L, L.cy + kPetActionsOff, 2, 0, kPetActionH, x, y, w);
    if (InRect(mx, my, x, y, w, kPetActionH)) {
        const bool wasRunning = pet::IsRunning();
        StartDesktopPet();
        SetMsg(wasRunning ? Tr(L"已前置桌面宠物", L"Desktop pet brought to front") : (pet::IsRunning() ? Tr(L"桌面宠物已启动", L"Desktop pet started") : Tr(L"桌面宠物启动失败", L"Failed to start desktop pet")));
        return;
    }
    GridCellRect(L, L.cy + kPetActionsOff, 2, 1, kPetActionH, x, y, w);
    if (InRect(mx, my, x, y, w, kPetActionH)) {
        if (pet::IsRunning()) { StopDesktopPet(); SetMsg(Tr(L"桌面宠物已退出", L"Desktop pet stopped")); }
        else SetMsg(Tr(L"宠物当前未运行", L"Pet is not running"));
        return;
    }
    for (int i = 0; i < 2; ++i) {
        GridCellRect(L, L.cy + kPetSkinOff, 2, i, kPetSkinH, x, y, w);
        if (InRect(mx, my, x, y, w, kPetSkinH)) {
            if (pet::Skin() == i) { SetMsg(i == 1 ? Tr(L"当前已是鲸鱼娘", L"Already using Whale Girl") : Tr(L"当前已是小橘猫", L"Already using Orange Cat")); return; }
            pet::SetSkin(i);
            SetMsg(i == 1 ? Tr(L"已切换为鲸鱼娘", L"Switched to Whale Girl") : Tr(L"已切换为小橘猫", L"Switched to Orange Cat"));
            return;
        }
    }
    PetAnimClick(L, mx, my);
}

// ---- 小组件页
// ---- 小组件面板里的「小组件样式」缩略预览（按桌面上真实小组件的外观绘制）
static void MiniCircle(Renderer& r, float cx, float cy, float rad, float cr, float cg, float cb, float ca)
{
    r.DrawRoundRect(cx - rad, cy - rad, rad * 2.0f, rad * 2.0f, rad, cr, cg, cb, ca);
}

static void DrawWidgetPreview(Renderer& r, int id, float x, float y, float w, float h, bool on)
{
    // 紧凑缩略图：统一按约 76×70 设计，只保留核心信息，避免小尺寸下文字重叠
    // 缩略图不透明度跟随「小组件透明度」滑杆：0% 时完全不透明，100% 时完全透明
    const float dim = (on ? 1.0f : 0.70f) * ((float)widgets::Opacity() / 100.0f);
    auto base = [&](float r1, float g1, float b1, float r2, float g2, float b2, float br, float bg, float bb, float ba) {
        r.DrawRoundRect(x, y, w, h, 10.0f, r1, g1, b1, 1.0f * dim, r2, g2, b2, 1.0f * dim, br, bg, bb, ba * dim, 0.45f);
    };
    const float xr = x + w;
    const float yb = y + h;
    if (id == widgets::kWeather) {
        base(0.99f, 0.995f, 1.0f, 0.86f, 0.92f, 1.0f, 1, 1, 1, 0.30f);
        widgets::Preview pv;
        widgets::GetPreview(widgets::kWeather, pv);
        TextAtTint(r, Tr(L"天气", L"Weather"), 8, x + 6.0f, y + 4.0f, 0.85f * dim, 36, 76, 172, true);
        TextRightTint(r, Cut(pv.city.empty() ? Tr(L"当前位置", L"Here") : pv.city, 4), 7, xr - 6.0f, y + 5.0f, 0.72f * dim, 48, 64, 92, true);
        const std::wstring tempStr = pv.weatherOk ? (std::to_wstring(pv.temp) + L"°") : L"—°";
        TextAtTint(r, tempStr, 17, x + 6.0f, y + 16.0f, 0.95f * dim, 24, 34, 56, true);
        TextAtTint(r, pv.weatherOk ? Cut(pv.cond, 3) : Tr(L"实时天气", L"Live"), 8, x + 7.0f, y + 41.0f, 0.80f * dim, 48, 62, 92, true);
        // 太阳 + 云朵
        const float ix = xr - 19.0f, iy = y + 30.0f;
        MiniCircle(r, ix + 5.0f, iy - 4.0f, 6.0f, 1.0f, 0.84f, 0.48f, 0.92f * dim);
        r.DrawRoundRect(ix - 12.0f, iy + 4.0f, 26.0f, 9.0f, 4.5f, 0.76f, 0.83f, 0.93f, 0.95f * dim);
        MiniCircle(r, ix - 4.0f, iy + 5.0f, 6.0f, 0.82f, 0.88f, 0.96f, 0.96f * dim);
        MiniCircle(r, ix + 4.0f, iy + 2.0f, 7.0f, 0.88f, 0.92f, 0.98f, 0.96f * dim);
        wchar_t info[48] = {};
        if (pv.weatherOk) swprintf_s(info, L"%d%%", (int)pv.hum);
        TextAtTint(r, info, 7, x + 7.0f, yb - 13.0f, 0.68f * dim, 52, 68, 100, false);
    } else if (id == widgets::kCalendar) {
        base(1.0f, 0.995f, 0.98f, 1.0f, 0.88f, 0.80f, 1, 1, 1, 0.30f);
        SYSTEMTIME st = {};
        GetLocalTime(&st);
        wchar_t mb[20] = {};
        if (UiIsEN()) swprintf_s(mb, L"%d/%d", (int)st.wMonth, (int)st.wDay); else swprintf_s(mb, L"%d月", (int)st.wMonth);
        TextAtTint(r, mb, 10, x + 6.0f, y + 3.0f, 0.95f * dim, 70, 42, 28, true);
        wchar_t yb2[16] = {};
        swprintf_s(yb2, L"%d", (int)st.wYear);
        TextRightTint(r, yb2, 8, xr - 6.0f, y + 5.0f, 0.68f * dim, 120, 76, 56, true);
        SYSTEMTIME f = {};
        f.wYear = st.wYear; f.wMonth = st.wMonth; f.wDay = 1;
        FILETIME ft = {};
        SYSTEMTIME lf = {};
        SystemTimeToFileTime(&f, &ft); FileTimeToSystemTime(&ft, &lf);
        const int first = ((int)lf.wDayOfWeek + 6) % 7;
        static const int md[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
        int days = md[st.wMonth - 1];
        if (st.wMonth == 2 && ((st.wYear % 4 == 0 && st.wYear % 100 != 0) || st.wYear % 400 == 0)) days = 29;
        const float x0 = x + 6.0f, cw = (w - 12.0f) / 7.0f, rowH = 8.8f, y0 = y + 21.0f;
        for (int d = 1; d <= days; ++d) {
            const int idx = first + d - 1;
            const int row = idx / 7, col = idx % 7;
            if (row > 4) break;
            const float ccx = x0 + col * cw + cw * 0.5f;
            const float ccy = y0 + row * rowH + rowH * 0.5f;
            const bool today = (d == st.wDay);
            if (today) MiniCircle(r, ccx, ccy, 4.6f, 0.96f, 0.55f, 0.34f, 0.96f * dim);
            wchar_t db[8] = {};
            swprintf_s(db, L"%d", d);
            TextCenterTint(r, db, 6, ccx, ccy, (today ? 0.98f : 0.74f) * dim, today ? 255 : 88, today ? 255 : 62, today ? 255 : 46, today);
        }
    } else if (id == widgets::kCalculator) {
        base(0.205f, 0.215f, 0.245f, 0.13f, 0.14f, 0.165f, 1, 1, 1, 0.22f);
        r.DrawRoundRect(x + 6.0f, y + 5.0f, w - 12.0f, 15.0f, 5.0f, 0.135f, 0.145f, 0.175f, 0.96f * dim, 0.115f, 0.125f, 0.155f, 0.96f * dim, 1, 1, 1, 0.14f, 0.4f);
        TextRightTint(r, L"0", 9, xr - 10.0f, y + 7.0f, 0.95f * dim, 240, 242, 248, true);
        static const wchar_t* kLab[12] = { L"C", L"%", L"÷", L"7", L"8", L"×", L"4", L"5", L"+", L"1", L"2", L"=" };
        const float gx = x + 6.0f, gy = y + 24.0f, gww = w - 12.0f, gch = h - 30.0f;
        const float kg = 2.0f, kw = (gww - 2.0f * kg) / 3.0f, kh = (gch - 3.0f * kg) / 4.0f;
        for (int rr = 0; rr < 4; ++rr) for (int cc = 0; cc < 3; ++cc) {
            const int idx = rr * 3 + cc;
            const bool isOp = (cc == 2);
            float kx = gx + cc * (kw + kg), ky = gy + rr * (kh + kg);
            if (isOp) r.DrawRoundRect(kx, ky, kw, kh, 3.0f, 0.94f, 0.55f, 0.25f, 0.96f * dim, 0.86f, 0.45f, 0.17f, 0.96f * dim);
            else r.DrawRoundRect(kx, ky, kw, kh, 3.0f, 0.25f, 0.26f, 0.30f, 0.95f * dim, 0.20f, 0.21f, 0.25f, 0.95f * dim);
            TextCenterTint(r, kLab[idx], 6, kx + kw * 0.5f, ky + kh * 0.5f, 0.92f * dim, isOp ? 255 : 236, isOp ? 196 : 238, isOp ? 120 : 244, true);
        }
    } else if (id == widgets::kNote) {
        base(1.0f, 1.0f, 1.0f, 0.94f, 0.965f, 1.0f, 1, 1, 1, 0.30f);
        r.DrawRoundRect(x + 7.0f, y + 9.0f, 20.0f, 20.0f, 6.0f, 0.42f, 0.59f, 0.97f, 0.96f * dim, 0.24f, 0.43f, 0.90f, 0.96f * dim);
        TextCenterTint(r, L"✓", 9, x + 17.0f, y + 19.0f, 0.95f * dim, 255, 255, 255, true);
        TextAtTint(r, L"To do", 10, x + 32.0f, y + 6.0f, 0.92f * dim, 64, 108, 222, true);
        TextAtTint(r, Tr(L"待办清单", L"To-Do"), 7, x + 32.0f, y + 20.0f, 0.72f * dim, 112, 146, 236, false);
        r.DrawRoundRect(x + 8.0f, y + 40.0f, 3.0f, 8.0f, 1.5f, 0.96f, 0.67f, 0.25f, 0.94f * dim, 0.90f, 0.56f, 0.18f, 0.94f * dim);
        TextAtTint(r, L"1111", 8, x + 16.0f, y + 40.0f, 0.82f * dim, 70, 74, 84, false);
        r.DrawRoundRect(x + 8.0f, y + 55.0f, 3.0f, 8.0f, 1.5f, 0.96f, 0.67f, 0.25f, 0.90f * dim, 0.90f, 0.56f, 0.18f, 0.90f * dim);
        TextAtTint(r, Tr(L"添加待办", L"Add task"), 8, x + 16.0f, y + 55.0f, 0.62f * dim, 130, 140, 152, false);
    } else if (id == widgets::kNav) {
        base(0.98f, 0.99f, 1.0f, 0.88f, 0.93f, 1.0f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"网址导航", L"Links"), 8, x + 6.0f, y + 4.0f, 0.94f * dim, 28, 46, 86, true);
        static const float tc[8][3] = {
            {0.31f,0.53f,0.98f},{0.98f,0.60f,0.25f},{0.95f,0.35f,0.37f},{0.95f,0.46f,0.66f},
            {0.27f,0.58f,0.98f},{0.96f,0.56f,0.28f},{0.20f,0.72f,0.64f},{0.62f,0.42f,0.95f}
        };
        const float tw = (w - 12.0f - 3.0f * 3.0f) / 4.0f;
        for (int i = 0; i < 8; ++i) {
            const int rr = i / 4, cc = i % 4;
            r.DrawRoundRect(x + 6.0f + cc * (tw + 3.0f), y + 19.0f + rr * (tw + 3.0f), tw, tw, 4.0f,
                            tc[i][0], tc[i][1], tc[i][2], 0.95f * dim);
        }
    } else if (id == widgets::kTranslate) {
        base(0.995f, 0.995f, 1.0f, 0.92f, 0.94f, 1.0f, 1, 1, 1, 0.30f);
        MiniCircle(r, x + 15.0f, y + 17.0f, 10.0f, 0.42f, 0.49f, 1.0f, 0.96f * dim);
        TextCenterTint(r, L"文", 9, x + 15.0f, y + 17.0f, 0.96f * dim, 255, 255, 255, true);
        TextAtTint(r, Tr(L"AI 翻译", L"AI Translate"), 8, x + 29.0f, y + 7.0f, 0.92f * dim, 44, 52, 92, true);
        TextAtTint(r, Tr(L"中英互译", L"ZH-EN"), 7, x + 29.0f, y + 20.0f, 0.70f * dim, 104, 112, 150, false);
        r.DrawRoundRect(x + 7.0f, y + 46.0f, 29.0f, 17.0f, 6.0f, 0.89f, 0.93f, 1.0f, 0.96f * dim, 0.80f, 0.87f, 1.0f, 0.96f * dim);
        TextCenterTint(r, L"中文", 7, x + 21.5f, y + 54.5f, 0.90f * dim, 56, 84, 218, true);
        r.DrawRoundRect(x + 40.0f, y + 46.0f, 29.0f, 17.0f, 6.0f, 0.96f, 0.92f, 1.0f, 0.96f * dim, 0.92f, 0.86f, 1.0f, 0.96f * dim);
        TextCenterTint(r, L"EN", 7, x + 54.5f, y + 54.5f, 0.90f * dim, 116, 78, 214, true);
    } else if (id == widgets::kChecklist) {
        base(0.995f, 1.0f, 0.995f, 0.89f, 0.97f, 0.94f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"清单", L"Checklist"), 8, x + 6.0f, y + 5.0f, 0.90f * dim, 34, 72, 58, true);
        for (int i = 0; i < 3; ++i) {
            const float ry = y + 20.0f + i * 14.0f;
            MiniCircle(r, x + 13.0f, ry + 5.0f, 4.0f, i < 2 ? 0.30f : 0.85f, i < 2 ? 0.72f : 0.88f, i < 2 ? 0.54f : 0.86f, 0.95f * dim);
            r.DrawRoundRect(x + 22.0f, ry + 2.0f, w - 30.0f, 5.0f, 2.5f, 0.82f, 0.88f, 0.86f, 0.85f * dim, 0.82f, 0.88f, 0.86f, 0.85f * dim);
        }
    } else if (id == widgets::kStatus) {
        base(0.16f, 0.17f, 0.21f, 0.10f, 0.11f, 0.14f, 1, 1, 1, 0.22f);
        r.DrawRoundRect(x + 5.0f, y + 10.0f, 31.0f, 46.0f, 6.0f, 0.25f, 0.26f, 0.31f, 0.95f * dim, 0.21f, 0.22f, 0.27f, 0.95f * dim, 1, 1, 1, 0.12f, 0.4f);
        TextAtTint(r, L"CPU", 6, x + 10.0f, y + 14.0f, 0.68f * dim, 255, 255, 255, false);
        TextAtTint(r, L"5.1%", 11, x + 9.0f, y + 24.0f, 0.98f * dim, 255, 255, 255, true);
        r.DrawRoundRect(x + 10.0f, y + 47.0f, 21.0f, 3.0f, 1.5f, 0.20f, 0.50f, 0.98f, 0.95f * dim);
        r.DrawRoundRect(x + 40.0f, y + 10.0f, 31.0f, 20.0f, 5.0f, 0.25f, 0.26f, 0.31f, 0.95f * dim, 0.21f, 0.22f, 0.27f, 0.95f * dim, 1, 1, 1, 0.12f, 0.4f);
        TextAtTint(r, L"RAM", 7, x + 44.0f, y + 12.0f, 0.86f * dim, 255, 255, 255, false);
        TextAtTint(r, L"43%", 7, x + 44.0f, y + 21.0f, 0.92f * dim, 132, 226, 246, true);
        r.DrawRoundRect(x + 40.0f, y + 34.0f, 31.0f, 20.0f, 5.0f, 0.25f, 0.26f, 0.31f, 0.95f * dim, 0.21f, 0.22f, 0.27f, 0.95f * dim, 1, 1, 1, 0.12f, 0.4f);
        TextAtTint(r, L"GPU", 7, x + 44.0f, y + 36.0f, 0.86f * dim, 255, 255, 255, false);
        TextAtTint(r, L"18%", 7, x + 44.0f, y + 45.0f, 0.92f * dim, 176, 158, 250, true);
    } else if (id == widgets::kAnni) {
        base(1.0f, 0.97f, 0.98f, 1.0f, 0.90f, 0.94f, 1, 1, 1, 0.30f);
        MiniCircle(r, x + 11.0f, y + 11.0f, 4.5f, 0.92f, 0.42f, 0.58f, 0.95f * dim);
        TextAtTint(r, Tr(L"纪念日", L"Anniversary"), 8, x + 18.0f, y + 5.0f, 0.86f * dim, 70, 48, 76, true);
        TextAtTint(r, L"12", 20, x + 6.0f, y + 22.0f, 0.96f * dim, 226, 82, 128, true);
        TextAtTint(r, Tr(L"天", L"days"), 8, x + 34.0f, y + 34.0f, 0.78f * dim, 120, 100, 120, false);
        TextAtTint(r, Tr(L"5 月 20 日", L"May 20"), 7, x + 6.0f, yb - 13.0f, 0.70f * dim, 140, 128, 146, false);
    } else if (id == widgets::kFestival) {
        base(1.0f, 0.96f, 0.87f, 1.0f, 0.90f, 0.82f, 1, 0.65f, 0.40f, 0.25f);
        TextAtTint(r, Tr(L"春节", L"Spring Festival"), 12, x + 6.0f, y + 6.0f, 0.95f * dim, 228, 75, 62, true);
        TextAtTint(r, Tr(L"2 月 17 日", L"Feb 17"), 7, x + 7.0f, y + 28.0f, 0.72f * dim, 150, 104, 90, false);
        TextAtTint(r, std::wstring(Tr(L"还有 ", L"in ")) + L"23" + Tr(L" 天", L" days"), 7, x + 7.0f, yb - 18.0f, 0.86f * dim, 204, 86, 62, true);
        MiniCircle(r, xr - 17.0f, yb - 21.0f, 11.0f, 0.95f, 0.42f, 0.34f, 0.95f * dim);
        TextCenterTint(r, L"春", 9, xr - 17.0f, yb - 21.0f, 0.98f * dim, 255, 255, 255, true);
    } else if (id == widgets::kStock) {
        base(1.0f, 1.0f, 1.0f, 0.92f, 0.94f, 1.0f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"股票", L"Stocks"), 8, x + 6.0f, y + 4.0f, 0.90f * dim, 44, 52, 88, true);
        static const wchar_t* sn[3] = { L"上证", L"深证", L"茅台" };
        static const wchar_t* sp[3] = { L"+0.25%", L"+0.42%", L"-0.26%" };
        for (int i = 0; i < 3; ++i) {
            const float ry = y + 20.0f + i * 15.0f;
            const bool up = (i != 2);
            MiniCircle(r, x + 9.0f, ry + 4.5f, 2.0f, up ? 0.90f : 0.16f, up ? 0.30f : 0.68f, up ? 0.30f : 0.50f, 0.95f * dim);
            TextAtTint(r, sn[i], 7, x + 14.0f, ry, 0.86f * dim, 48, 56, 82, false);
            TextRightTint(r, sp[i], 7, xr - 6.0f, ry, 0.95f * dim, up ? 226 : 32, up ? 68 : 168, up ? 68 : 120, true);
        }
    } else if (id == widgets::kForex) {
        base(1.0f, 1.0f, 1.0f, 0.90f, 0.97f, 0.95f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"汇率", L"Exchange Rate"), 8, x + 6.0f, y + 4.0f, 0.90f * dim, 32, 70, 70, true);
        TextAtTint(r, L"7.2500", 15, x + 6.0f, y + 22.0f, 0.96f * dim, 32, 154, 136, true);
        TextAtTint(r, L"USD / CNY", 7, x + 6.0f, y + 43.0f, 0.68f * dim, 100, 120, 124, false);
        TextAtTint(r, L"EUR 7.85  GBP 9.15", 6, x + 6.0f, yb - 13.0f, 0.74f * dim, 48, 96, 92, false);
    } else if (id == widgets::kHabit) {
        base(0.99f, 1.0f, 0.995f, 0.88f, 0.97f, 0.93f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"习惯养成", L"Habits"), 8, x + 6.0f, y + 4.0f, 0.90f * dim, 36, 78, 60, true);
        static const wchar_t* hn[3] = { L"早起", L"喝水", L"阅读" };
        static const wchar_t* hd[3] = { L"5天", L"12天", L"3天" };
        for (int i = 0; i < 3; ++i) {
            const float ry = y + 19.0f + i * 15.0f;
            r.DrawRoundRect(x + 6.0f, ry, w - 12.0f, 13.0f, 4.0f, 0.93f, 0.985f, 0.96f, 0.96f * dim, 0.90f, 0.97f, 0.94f, 0.96f * dim);
            MiniCircle(r, x + 13.0f, ry + 6.5f, 3.2f, i < 2 ? 0.23f : 1.0f, i < 2 ? 0.67f : 1.0f, i < 2 ? 0.47f : 1.0f, 0.95f * dim);
            TextAtTint(r, hn[i], 7, x + 19.0f, ry + 2.0f, 0.86f * dim, 40, 68, 60, false);
            TextRightTint(r, hd[i], 6, xr - 10.0f, ry + 3.0f, 0.78f * dim, 40, 140, 104, false);
        }
    } else if (id == widgets::kMuyu) {
        base(0.17f, 0.15f, 0.16f, 0.08f, 0.075f, 0.08f, 1.0f, 0.78f, 0.42f, 0.35f);
        MiniCircle(r, x + 20.0f, y + 39.0f, 16.0f, 0.64f, 0.40f, 0.22f, 0.96f * dim);
        MiniCircle(r, x + 20.0f, y + 39.0f, 11.0f, 0.74f, 0.50f, 0.30f, 0.95f * dim);
        TextAtTint(r, Tr(L"赛博木鱼", L"Cyber Muyu"), 8, x + 39.0f, y + 10.0f, 0.94f * dim, 244, 202, 120, true);
        TextAtTint(r, Tr(L"功德", L"Merit"), 7, x + 39.0f, y + 26.0f, 0.66f * dim, 190, 176, 160, false);
        TextAtTint(r, L"12,345", 10, x + 39.0f, y + 37.0f, 0.95f * dim, 255, 244, 220, true);
    } else if (id == widgets::kBook) {
        base(1.0f, 0.98f, 0.94f, 1.0f, 0.92f, 0.86f, 1, 1, 1, 0.30f);
        TextAtTint(r, Tr(L"记账", L"Expenses"), 8, x + 6.0f, y + 4.0f, 0.90f * dim, 82, 62, 44, true);
        TextAtTint(r, Tr(L"支出", L"Spent"), 7, x + 6.0f, y + 20.0f, 0.66f * dim, 140, 112, 90, false);
        TextAtTint(r, L"¥3,286", 12, x + 6.0f, y + 31.0f, 0.96f * dim, 214, 134, 54, true);
        TextAtTint(r, std::wstring(Tr(L"收入 ", L"In ")) + L"¥8,000", 7, x + 6.0f, yb - 14.0f, 0.74f * dim, 70, 140, 100, false);
    } else if (id == widgets::kPomo) {
        base(1.0f, 0.97f, 0.96f, 1.0f, 0.91f, 0.90f, 1, 1, 1, 0.30f);
        const float cx = x + 21.0f, cy = y + 36.0f;
        MiniCircle(r, cx, cy, 16.0f, 0.92f, 0.36f, 0.32f, 0.92f * dim);
        MiniCircle(r, cx, cy, 12.0f, 1.0f, 0.975f, 0.97f, 0.98f * dim);
        TextCenterTint(r, L"24:36", 7, cx, cy, 0.95f * dim, 56, 44, 48, true);
        TextAtTint(r, Tr(L"番茄时钟", L"Pomodoro"), 8, x + 41.0f, y + 9.0f, 0.90f * dim, 82, 54, 50, true);
        TextAtTint(r, Tr(L"专注", L"Focus"), 8, x + 41.0f, y + 26.0f, 0.72f * dim, 150, 104, 96, false);
        r.DrawRoundRect(x + 41.0f, y + 43.0f, 28.0f, 14.0f, 5.0f, 0.90f, 0.34f, 0.30f, 0.95f * dim, 0.82f, 0.26f, 0.24f, 0.95f * dim);
        TextCenterTint(r, Tr(L"开始", L"Start"), 7, x + 55.0f, y + 50.0f, 0.96f * dim, 255, 255, 255, true);
    } else if (id == widgets::kMusic) {
        base(0.96f, 0.97f, 1.0f, 0.91f, 0.92f, 0.99f, 1, 1, 1, 0.30f);
        const float cx = x + 21.0f, cy = y + 36.0f;
        MiniCircle(r, cx, cy, 16.0f, 0.39f, 0.41f, 0.89f, 0.90f * dim);
        MiniCircle(r, cx, cy, 11.0f, 0.99f, 0.99f, 1.0f, 0.98f * dim);
        MiniCircle(r, cx, cy, 3.5f, 0.39f, 0.41f, 0.89f, 0.95f * dim);
        TextAtTint(r, Tr(L"音乐播放", L"Music Player"), 8, x + 41.0f, y + 8.0f, 0.90f * dim, 48, 52, 84, true);
        TextAtTint(r, Tr(L"正在播放", L"Now playing"), 7, x + 41.0f, y + 24.0f, 0.72f * dim, 110, 114, 160, false);
        r.DrawRoundRect(x + 41.0f, y + 40.0f, 28.0f, 14.0f, 5.0f, 0.39f, 0.41f, 0.89f, 0.95f * dim, 0.32f, 0.34f, 0.82f, 0.95f * dim);
        TextCenterTint(r, L"▶", 7, x + 55.0f, y + 47.0f, 0.98f * dim, 255, 255, 255, true);
    } else {
        // 倒计时：深色卡片
        base(0.20f, 0.26f, 0.20f, 0.08f, 0.12f, 0.10f, 1, 1, 1, 0.25f);
        MiniCircle(r, x + 15.0f, y + 15.0f, 7.0f, 0.26f, 0.77f, 0.46f, 0.96f * dim);
        TextCenterTint(r, L"+", 9, x + 15.0f, y + 15.0f, 0.96f * dim, 255, 255, 255, true);
        TextAtTint(r, Tr(L"发工资", L"Payday"), 8, x + 26.0f, y + 6.0f, 0.95f * dim, 255, 255, 255, true);
        TextAtTint(r, L"14", 17, x + 12.0f, y + 27.0f, 0.97f * dim, 255, 255, 255, true);
        TextAtTint(r, Tr(L"天", L"d"), 8, x + 38.0f, y + 36.0f, 0.90f * dim, 255, 255, 255, false);
        TextAtTint(r, L"2027-01-10", 6, x + 8.0f, yb - 12.0f, 0.78f * dim, 255, 255, 255, false);
    }
}
// 小组件卡片右侧的尺寸下拉按钮（替代原来挤在一起的 小/中/大 三个按钮）
static int s_widgetSizeOpen = -1;   // 当前展开下拉的卡片序号，-1 表示未展开

static void WidgetSizeComboRect(float x, float y, float w, float cardH, float& sx, float& sy, float& sw, float& sh)
{
    const float rx = x + 93.0f;
    const float rw = w - 101.0f;
    sw = rw - 58.0f;
    if (sw > 104.0f) sw = 104.0f;
    if (sw < 52.0f) sw = 52.0f;
    sx = rx + 58.0f;
    const float ctrlY = y + 9.0f + 22.0f + std::max(2.0f, (cardH - 56.0f) * 0.32f);
    sy = ctrlY + 1.0f;
    sh = 24.0f;
}

static void WidgetSizeMenuRect(const GLayout& L, int idx, int opt, float& ox, float& oy, float& ow, float& oh)
{
    const WidgetGridMetrics M = WidgetGrid(L);
    float x = 0, y = 0, w = 0;
    WidgetCellRect(L, M, idx, x, y, w);
    float sx = 0, sy = 0, sw = 0, sh = 0;
    WidgetSizeComboRect(x, y, w, M.cardH, sx, sy, sw, sh);
    const float ih = 26.0f;
    const int row = idx / M.cols;
    const float baseY = (row >= M.rows - 1) ? (sy - ih * 3.0f - 2.0f) : (sy + sh + 2.0f);
    ox = sx; oy = baseY + ih * (float)opt; ow = sw; oh = ih;
}

// 小组件透明度设置条：位于卡片下方、提示条上方
static void WidgetOpacityBarRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    const WidgetGridMetrics M = WidgetGrid(L);
    x = L.cx;
    y = L.cy + M.off + (float)M.rows * M.cardH + (float)(M.rows - 1) * M.gap + 4.0f;
    w = L.cw;
    h = M.opacityH;
}

static void WidgetOpacityTrackRect(const GLayout& L, float& x, float& y, float& w)
{
    float bx = 0, by = 0, bw = 0, bh = 0;
    WidgetOpacityBarRect(L, bx, by, bw, bh);
    x = bx + 200.0f;
    y = by + 26.0f;
    w = bw - 200.0f - 170.0f;
    if (w < 120.0f) w = 120.0f;
}

static void WidgetOpacityResetRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    float bx = 0, by = 0, bw = 0, bh = 0;
    WidgetOpacityBarRect(L, bx, by, bw, bh);
    w = 96.0f;
    h = 30.0f;
    x = bx + bw - w - 16.0f;
    y = by + (bh - h) * 0.5f;
}

static int OpacityFromX(const GLayout& L, float mx, bool transparentPct = true)
{
    float tx = 0, ty = 0, tw = 0;
    WidgetOpacityTrackRect(L, tx, ty, tw);
    float rel = (mx - tx) / tw;
    if (rel < 0.0f) rel = 0.0f;
    if (rel > 1.0f) rel = 1.0f;
    return transparentPct ? (int)(rel * 100.0f + 0.5f) : 100 - (int)(rel * 100.0f + 0.5f);
}

static void DrawWidgetsPage(Renderer& r, const GLayout& L, float mx, float my)
{
    struct WDef { int id; const wchar_t* glyph; const wchar_t* title; };
    static const WDef kW[] = {
        { widgets::kWeather,    Tr(L"天", L"d"), Tr(L"天气", L"Weather") },
        { widgets::kCalendar,   Tr(L"历", L"C"), Tr(L"日历", L"Calendar") },
        { widgets::kCalculator, Tr(L"算", L"F"), Tr(L"换算器", L"Converter") },
        { widgets::kNote,       Tr(L"待", L"T"), Tr(L"待办", L"To-Do") },
        { widgets::kCountdown,  Tr(L"时", L"D"), Tr(L"倒计时", L"Countdown") },
        { widgets::kNav,        Tr(L"导", L"L"), Tr(L"网址导航", L"Quick Links") },
        { widgets::kTranslate,  Tr(L"译", L"A"), Tr(L"AI 翻译", L"AI Translate") },
        { widgets::kStatus,     Tr(L"态", L"S"), Tr(L"系统状态", L"System Status") },
        { widgets::kAnni,       Tr(L"念", L"A"), Tr(L"纪念日", L"Anniversary") },
        { widgets::kFestival,   Tr(L"节", L"F"), Tr(L"节日", L"Festivals") },
        { widgets::kStock,      Tr(L"股", L"K"), Tr(L"股票", L"Stocks") },
        { widgets::kForex,      Tr(L"汇", L"X"), Tr(L"汇率", L"Exchange Rate") },
        { widgets::kHabit,      Tr(L"习", L"H"), Tr(L"习惯养成", L"Habits") },
        { widgets::kMuyu,       Tr(L"鱼", L"M"), Tr(L"赛博木鱼", L"Cyber Muyu") },
        { widgets::kBook,       Tr(L"账", L"B"), Tr(L"记账", L"Expenses") },
        { widgets::kPomo,       Tr(L"茄", L"P"), Tr(L"番茄时钟", L"Pomodoro") },
        { widgets::kMusic,      Tr(L"乐", L"M"), Tr(L"音乐播放", L"Music Player") },
    };
    const int kWCount = (int)(sizeof(kW) / sizeof(kW[0]));
    const WidgetGridMetrics M = WidgetGrid(L);
    TextAt(r, Tr(L"小组件开关", L"Widget Switches"), 13, L.cx, L.cy, 0.66f, true);
    for (int i = 0; i < kWCount; ++i) {
        float x = 0, y = 0, w = 0;
        WidgetCellRect(L, M, i, x, y, w);
        const bool on = widgets::IsEnabled(kW[i].id);
        const bool hot = InRect(mx, my, x, y, w, M.cardH);
        DrawTileBg(r, x, y, w, M.cardH, hot, on, true);
        // 左侧：真实小组件样式缩略预览（随卡片高度自适应）
        const float pH = std::min(72.0f, M.cardH - 16.0f);
        DrawWidgetPreview(r, kW[i].id, x + 9.0f, y + (M.cardH - pH) * 0.5f, 76.0f, pH, on);
        // 右侧：名称 / 开关 + 尺寸下拉（同一行，避免拥挤）
        const float rx = x + 93.0f;
        TextAt(r, kW[i].title, 12.5f, rx, y + 8.0f, on ? (hot ? 1.0f : 0.92f) : 0.70f, true);
        const float ctrlY = y + 9.0f + 22.0f + std::max(2.0f, (M.cardH - 56.0f) * 0.32f);
        DrawTogglePill(r, rx, ctrlY, on, true);
        const int curLv = widgets::GetLevel(kW[i].id);
        const int selLv = (curLv < 0) ? 2 : curLv;
        static const wchar_t* kLvShortZh[3] = { L"小", L"中", L"大" };
        static const wchar_t* kLvShortEn[3] = { L"S", L"M", L"L" };
        float sx = 0, sy = 0, sw = 0, sh = 0;
        WidgetSizeComboRect(x, y, w, M.cardH, sx, sy, sw, sh);
        const bool open = (s_widgetSizeOpen == i);
        const bool shv = InRect(mx, my, sx, sy, sw, sh);
        if (open) {
            r.DrawRoundRect(sx, sy, sw, sh, 7.0f,
                            0.24f, 0.50f, 0.94f, 0.96f, 0.16f, 0.38f, 0.86f, 0.96f,
                            0.60f, 0.78f, 1.0f, 0.80f, 0.45f);
        } else {
            r.DrawRoundRect(sx, sy, sw, sh, 7.0f,
                            1.0f, 1.0f, 1.0f, shv ? 0.20f : 0.10f,
                            1.0f, 1.0f, 1.0f, shv ? 0.16f : 0.06f,
                            1.0f, 1.0f, 1.0f, 1.0f, shv ? 0.36f : 0.16f);
        }
        const std::wstring comboText = std::wstring(Tr(kLvShortZh[selLv], kLvShortEn[selLv])) + L"  ▾";
        TextCenterAt(r, comboText, 11, sx + sw * 0.5f, sy + sh * 0.5f,
                     open ? 1.0f : (shv ? 0.95f : 0.80f), true);
    }

    // 透明度调节条：整组桌面小组件共用同一个不透明度
    {
        float ox = 0, oy = 0, ow = 0, oh = 0;
        WidgetOpacityBarRect(L, ox, oy, ow, oh);
        DrawTileBg(r, ox, oy, ow, oh, false, false, true, 12.0f);
        TextAt(r, Tr(L"小组件透明度", L"Widget Opacity"), 14, ox + 20.0f, oy + 19.0f, 0.90f, true);
        const int op = 100 - widgets::Opacity();   // 透明度：0% 完全不透明，100% 完全透明
        float tx = 0, ty = 0, tw = 0;
        WidgetOpacityTrackRect(L, tx, ty, tw);
        const float ky = ty + 3.0f;
        const bool trackHot = InRect(mx, my, tx - 10.0f, oy + 8.0f, tw + 20.0f, oh - 16.0f);
        r.DrawRoundRect(tx, ty, tw, 6.0f, 3.0f,
                        1.0f, 1.0f, 1.0f, 0.14f, 1.0f, 1.0f, 1.0f, 0.10f,
                        1.0f, 1.0f, 1.0f, 1.0f, 0.10f);
        const float frac = (float)op / 100.0f;
        if (frac > 0.001f)
            r.DrawRoundRect(tx, ty, std::max(6.0f, tw * frac), 6.0f, 3.0f,
                            0.34f, 0.62f, 0.98f, 0.96f, 0.20f, 0.44f, 0.90f, 0.96f);
        const float kx = tx + tw * frac;
        r.DrawRoundRect(kx - 9.0f, ky - 9.0f, 18.0f, 18.0f, 9.0f,
                        1.0f, 1.0f, 1.0f, 0.98f, 0.94f, 0.96f, 1.0f, 0.98f,
                        1.0f, 0.55f, 0.78f, 1.0f, trackHot ? 0.95f : 0.70f);
        r.DrawRoundRect(kx - 4.5f, ky - 4.5f, 9.0f, 9.0f, 4.5f,
                        0.30f, 0.58f, 0.98f, 1.0f, 0.18f, 0.42f, 0.90f, 1.0f);
        wchar_t pb[16];
        swprintf(pb, 16, L"%d%%", op);
        TextAt(r, pb, 13, tx + tw + 16.0f, oy + 20.0f, 0.92f, true);
        float rx = 0, ry = 0, rw = 0, rh = 0;
        WidgetOpacityResetRect(L, rx, ry, rw, rh);
        const bool rhot = InRect(mx, my, rx, ry, rw, rh);
        r.DrawRoundRect(rx, ry, rw, rh, 15.0f,
                        1.0f, 1.0f, 1.0f, rhot ? 0.22f : 0.08f,
                        1.0f, 1.0f, 1.0f, rhot ? 0.18f : 0.05f,
                        1.0f, 1.0f, 1.0f, 1.0f, rhot ? 0.38f : 0.14f);
        TextCenterAt(r, Tr(L"恢复 0%", L"Reset 0%"), 12, rx + rw * 0.5f, ry + rh * 0.5f,
                     rhot ? 0.98f : 0.84f, true);
    }

    {
        const float barY = L.cy + M.off + (float)M.rows * M.cardH + (float)(M.rows - 1) * M.gap + 4.0f;
        const float ty = barY + M.opacityH + 8.0f;
        DrawTileBg(r, L.cx, ty, L.cw, M.hintH, false, false, true);
        TextAt(r, Tr(L"提示", L"Tip"), 13, L.cx + 18.0f, ty + (M.hintH - 16.0f) * 0.5f, 0.70f, true);
        TextAt(r, Tr(L"卡片右侧下拉菜单可选择 小 / 中 / 大 尺寸；透明度与开关会立即生效并自动保存。",
                     L"Use the dropdown on each card to pick S / M / L; opacity and switches apply and save instantly."), 13,
               L.cx + 70.0f, ty + (M.hintH - 16.0f) * 0.5f, 0.58f);
    }

    // 尺寸下拉菜单：绘制在最上层，避免被下一行卡片遮挡
    if (s_widgetSizeOpen >= 0 && s_widgetSizeOpen < kWCount) {
        const int idx = s_widgetSizeOpen;
        const int curLv = widgets::GetLevel(kW[idx].id);
        const int selLv = (curLv < 0) ? 2 : curLv;
        static const wchar_t* kLvFullZh[3] = { L"小尺寸", L"中尺寸", L"大尺寸" };
        static const wchar_t* kLvFullEn[3] = { L"Small", L"Medium", L"Large" };
        // 菜单底板
        float o0x = 0, o0y = 0, ow = 0, oh = 0;
        WidgetSizeMenuRect(L, idx, 0, o0x, o0y, ow, oh);
        const float mh = oh * 3.0f + 6.0f;
        r.DrawShadow(o0x, o0y - 3.0f, ow, mh, 10.0f, 12.0f, 0.35f);
        r.DrawRoundRect(o0x, o0y - 3.0f, ow, mh, 10.0f,
                        0.16f, 0.17f, 0.21f, 0.98f, 0.11f, 0.12f, 0.16f, 0.98f,
                        1.0f, 1.0f, 1.0f, 0.24f, 0.50f);
        for (int lv = 0; lv < 3; ++lv) {
            float ox = 0, oy = 0, ow1 = 0, oh1 = 0;
            WidgetSizeMenuRect(L, idx, lv, ox, oy, ow1, oh1);
            const bool hov = InRect(mx, my, ox, oy, ow1, oh1);
            const bool sel = (lv == selLv);
            if (sel || hov) {
                r.DrawRoundRect(ox + 3.0f, oy + 1.0f, ow1 - 6.0f, oh1 - 2.0f, 6.0f,
                                0.26f, 0.50f, 0.96f, hov ? 0.95f : 0.75f,
                                0.18f, 0.38f, 0.88f, hov ? 0.95f : 0.75f);
            }
            TextAt(r, Tr(kLvFullZh[lv], kLvFullEn[lv]), 12, ox + 12.0f, oy + 6.0f,
                   hov ? 1.0f : (sel ? 0.96f : 0.82f), sel);
            if (sel) {
                // 右侧对勾
                TextAt(r, L"✓", 12, ox + ow1 - 20.0f, oy + 6.0f, hov ? 1.0f : 0.90f, true);
            }
        }
    }
}

static bool WidgetsHandAt(const GLayout& L, float mx, float my)
{
    const int kWCount = kWidgetCardCount;
    if (s_widgetSizeOpen >= 0) {
        for (int lv = 0; lv < 3; ++lv) {
            float ox = 0, oy = 0, ow = 0, oh = 0;
            WidgetSizeMenuRect(L, s_widgetSizeOpen, lv, ox, oy, ow, oh);
            if (InRect(mx, my, ox, oy, ow, oh)) return true;
        }
    }
    const WidgetGridMetrics M = WidgetGrid(L);
    float x = 0, y = 0, w = 0;
    for (int i = 0; i < kWCount; ++i) {
        WidgetCellRect(L, M, i, x, y, w);
        if (InRect(mx, my, x, y, w, M.cardH)) return true;
    }
    float ox = 0, oy = 0, ow = 0, oh = 0;
    WidgetOpacityBarRect(L, ox, oy, ow, oh);
    if (InRect(mx, my, ox, oy, ow, oh)) return true;
    return false;
}

static void WidgetsClick(const GLayout& L, float mx, float my)
{
    const int kWCount = kWidgetCardCount;
    const WidgetGridMetrics M = WidgetGrid(L);
    float x = 0, y = 0, w = 0;
    static const int kW[] = {
        widgets::kWeather, widgets::kCalendar, widgets::kCalculator, widgets::kNote, widgets::kCountdown, widgets::kNav,
        widgets::kTranslate, widgets::kStatus, widgets::kAnni, widgets::kFestival, widgets::kStock, widgets::kForex,
        widgets::kHabit, widgets::kMuyu, widgets::kBook, widgets::kPomo, widgets::kMusic,
    };
    static const wchar_t* kNames[] = {
        L"天气", L"日历", L"换算器", L"待办", L"倒计时", L"网址导航",
        L"AI 翻译", L"系统状态", L"纪念日", L"节日", L"股票", L"汇率",
        L"习惯养成", L"赛博木鱼", L"记账", L"番茄时钟", L"音乐播放",
    };
    static const wchar_t* kNamesEn[] = {
        L"Weather", L"Calendar", L"Converter", L"To-Do", L"Countdown", L"Quick Links",
        L"AI Translate", L"System Status", L"Anniversary", L"Festivals", L"Stocks", L"Exchange Rate",
        L"Habits", L"Cyber Muyu", L"Expenses", L"Pomodoro", L"Music Player",
    };
    static const wchar_t* kLvZh[3] = { L"小尺寸", L"中尺寸", L"大尺寸" };
    static const wchar_t* kLvEn[3] = { L"Small", L"Medium", L"Large" };
    auto WidgetName = [](int i) { return Tr(kNames[i], kNamesEn[i]); };
    // 尺寸下拉菜单已展开：先处理菜单项与关闭
    if (s_widgetSizeOpen >= 0) {
        const int idx = s_widgetSizeOpen;
        for (int lv = 0; lv < 3; ++lv) {
            float ox = 0, oy = 0, ow = 0, oh = 0;
            WidgetSizeMenuRect(L, idx, lv, ox, oy, ow, oh);
            if (InRect(mx, my, ox, oy, ow, oh)) {
                s_widgetSizeOpen = -1;
                widgets::SetLevel(kW[idx], lv);
                SetMsg(std::wstring(WidgetName(idx)) + Tr(L" 已切换为", L" switched to ") + Tr(kLvZh[lv], kLvEn[lv]));
                return;
            }
        }
        float cx = 0, cy = 0, cw = 0;
        WidgetCellRect(L, M, idx, cx, cy, cw);
        float sx = 0, sy = 0, sw = 0, sh = 0;
        WidgetSizeComboRect(cx, cy, cw, M.cardH, sx, sy, sw, sh);
        if (InRect(mx, my, sx, sy, sw, sh)) { s_widgetSizeOpen = -1; return; }
        s_widgetSizeOpen = -1;   // 点击其他位置只收起下拉，本次点击继续按原流程处理
    }
    // 透明度设置条：0% = 完全不透明，100% = 完全透明
    {
        float ox = 0, oy = 0, ow = 0, oh = 0;
        WidgetOpacityBarRect(L, ox, oy, ow, oh);
        if (InRect(mx, my, ox, oy, ow, oh)) {
            float rx = 0, ry = 0, rw = 0, rh = 0;
            WidgetOpacityResetRect(L, rx, ry, rw, rh);
            if (InRect(mx, my, rx, ry, rw, rh)) {
                s_opacityDrag = false;
                widgets::SetOpacity(100);
                SetMsg(Tr(L"小组件透明度已恢复 0%", L"Widget transparency reset to 0%"));
                return;
            }
            s_opacityDrag = true;
            const int t = OpacityFromX(L, mx);
            widgets::SetOpacity(100 - t);
            SetMsg(Tr(L"小组件透明度 ", L"Widget transparency ") + std::to_wstring(t) + L"%");
            return;
        }
    }
    for (int i = 0; i < kWCount; ++i) {
        WidgetCellRect(L, M, i, x, y, w);
        if (!InRect(mx, my, x, y, w, M.cardH)) continue;
        if (!g.cfg.featWidgets) return;
        // 先判尺寸下拉按钮：打开下拉菜单，不触发开关
        {
            float sx = 0, sy = 0, sw = 0, sh = 0;
            WidgetSizeComboRect(x, y, w, M.cardH, sx, sy, sw, sh);
            if (InRect(mx, my, sx, sy, sw, sh)) {
                s_widgetSizeOpen = i;
                return;
            }
        }
        widgets::Toggle(kW[i]);
        SetMsg(std::wstring(WidgetName(i)) + (widgets::IsEnabled(kW[i]) ? Tr(L"小组件已开启", L" widget turned on") : Tr(L"小组件已关闭", L" widget turned off")));
        return;
    }
}

// ---- 电脑工具页（二级导航：左侧工具列表，右侧为工具内容；不再弹出独立窗口）
struct ToolPageDef { const wchar_t* glyph; const wchar_t* title; const wchar_t* desc; };
static ToolPageDef ToolPageAt(int i) {
    static const ToolPageDef zh[] = {
        { L"便", L"3A新建便签", L"在桌面新建一张便签，随手记录想法" },
        { L"截", L"3A屏幕截图", L"使用截图快捷键框选区域，复制或标注" },
        { L"录", L"3A屏幕录像", L"录制桌面或窗口，使用内置录像组件" },
        { L"卸", L"3A软件卸载", L"扫描已安装软件，一键卸载并自动清理残留垃圾与系统工具" },
        { L"驱", L"3A驱动安装", L"检测缺失或异常驱动，在线更新或本地安装" },
        { L"时", L"3A定时关机", L"延时、指定时刻或每日循环定时关机 / 重启，随时可取消" },
        { L"密", L"3A保险箱", L"把文件或文件夹拖入加密保存，只有打开保险箱才能查看，查看前需输入密码" },
        { L"投", L"3A播控台", L"导入图片、视频与 PPT 到播控台，编排节目单和预案格，支持本机预览与投屏端播出" },
    };
    static const ToolPageDef en[] = {
        { L"N", L"3A New Sticky Note", L"Create a sticky note on the desktop for quick ideas" },
        { L"C", L"3A Screenshot", L"Use the screenshot hotkey to select an area, copy or annotate" },
        { L"R", L"3A Screen Recording", L"Record the desktop or a window with the built-in recorder" },
        { L"U", L"3A Uninstaller", L"Scan installed apps, uninstall, auto-clean leftovers and open system tools" },
        { L"D", L"3A Driver Installer", L"Detect missing or problematic drivers; update online or install locally" },
        { L"D", L"3A Scheduled Shutdown", L"Delayed, scheduled or daily shutdown / restart, cancellable anytime" },
        { L"V", L"3A Safe Box", L"Drag files or folders into the Safe Box to encrypt them; only visible inside the Safe Box and password required to view" },
        { L"S", L"3A Broadcast Console", L"Import images, videos and PPT into the console, arrange the rundown and preset slots, preview locally and output to the cast viewer" },
    };
    i = std::max(0, std::min(7, i));
    return UiIsEN() ? en[i] : zh[i];
};
static const int kToolPageCount = 8;
static const float kToolNavW = 176.0f, kToolNavItemH = 54.0f, kToolNavGap = 6.0f, kToolNavTop = 26.0f;

static void ToolNavRect(const GLayout& L, int idx, float& x, float& y, float& w, float& h)
{
    x = L.cx;
    y = L.cy + kToolNavTop + (float)idx * (kToolNavItemH + kToolNavGap);
    w = kToolNavW;
    h = kToolNavItemH;
}

static void ToolContentRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx + kToolNavW + 14.0f;
    y = L.cy;
    w = L.cw - kToolNavW - 14.0f;
    h = L.ch;
}

static void ToolActionBtnRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    float cx = 0, cy = 0, cw = 0, ch = 0;
    ToolContentRect(L, cx, cy, cw, ch);
    w = 240.0f;
    h = 46.0f;
    x = cx + (cw - w) * 0.5f;
    y = cy + ch - 96.0f;
}

// 电脑工具页左侧底部「发送到桌面快捷方式」按钮（对当前选中的任意工具生效）
static void ToolShortcutBtnRect(const GLayout& L, float& x, float& y, float& w, float& h)
{
    x = L.cx;
    y = L.cy + kToolNavTop + (float)kToolPageCount * (kToolNavItemH + kToolNavGap) + 8.0f;
    w = kToolNavW;
    h = 38.0f;
}

// 同步内嵌工具窗口：当前停在电脑工具页的 软件卸载 / 驱动安装 / 定时关机 时，把工具窗口嵌入右侧内容区
static void SyncEmbeddedTools()
{
    if (!s_open || s_minimized || s_preview || s_page != 5 || s_tool < 3 || s_tool >= kToolPageCount) {
        components::HideEmbeddedTools();
        return;
    }
    const GLayout L = CalcLayout(g.width, g.height);
    float x = 0, y = 0, w = 0, h = 0;
    ToolContentRect(L, x, y, w, h);
    RECT r = { (LONG)x, (LONG)y, (LONG)(x + w), (LONG)(y + h) };
    components::ShowEmbeddedTool(chrome::Hwnd(), s_tool - 3, r);
}

static void DrawToolsPage(Renderer& r, const GLayout& L, float mx, float my)
{
    TextAt(r, Tr(L"工具列表", L"Tools"), 13, L.cx, L.cy, 0.66f, true);
    for (int i = 0; i < kToolPageCount; ++i) {
        float x = 0, y = 0, w = 0, h = 0;
        ToolNavRect(L, i, x, y, w, h);
        const bool hot = InRect(mx, my, x, y, w, h);
        const bool cur = (s_tool == i);
        DrawTileBg(r, x, y, w, h, hot, cur, true, 12.0f);
        DrawGlyphSquare(r, x + 12.0f, y + (h - 32.0f) * 0.5f, 32.0f, ToolPageAt(i).glyph, true, i % 3);
        TextAt(r, ToolPageAt(i).title, 14, x + 54.0f, y + 18.0f, cur ? 0.98f : (hot ? 0.92f : 0.78f), cur);
        TextAt(r, L"›", 17, x + w - 20.0f, y + 16.0f, cur ? 0.85f : 0.38f);
    }
    // 左侧底部：发送到桌面快捷方式（对当前选中的任意电脑工具都可用）
    {
        float sx = 0, sy = 0, sw = 0, sh = 0;
        ToolShortcutBtnRect(L, sx, sy, sw, sh);
        const bool shot = InRect(mx, my, sx, sy, sw, sh);
        r.DrawRoundRect(sx, sy, sw, sh, sh * 0.5f,
                        0.24f, 0.47f, 0.93f, shot ? 0.92f : 0.78f,
                        0.16f, 0.32f, 0.78f, shot ? 0.95f : 0.82f,
                        1.0f, 0.55f, 0.75f, 0.98f, shot ? 0.55f : 0.30f);
        TextCenterAt(r, Tr(L"发送到桌面", L"Send to Desktop"), 11.5f,
                     sx + sw * 0.5f, sy + sh * 0.5f, 1.0f, true);
    }

    float cx = 0, cy = 0, cw = 0, ch = 0;
    ToolContentRect(L, cx, cy, cw, ch);
    if (s_tool >= 3) {
        // 右侧会被内嵌工具窗口覆盖：这里先绘制同尺寸白色圆角底卡，避免圆角边缘漏出深色底
        r.DrawRoundRect(cx, cy, cw, ch, 16.0f, 0.965f, 0.972f, 0.985f, 0.98f, 0.93f, 0.94f, 0.96f, 0.98f);
        return;
    }

    DrawTileBg(r, cx, cy, cw, ch, false, false, true, 16.0f);
    const ToolPageDef d = ToolPageAt(s_tool);
    const float centerX = cx + cw * 0.5f;
    DrawGlyphSquare(r, centerX - 36.0f, cy + 48.0f, 72.0f, d.glyph, true, s_tool % 3);
    TextCenter(r, d.title, 24, centerX, cy + 142.0f, 0.98f, true);
    TextCenter(r, d.desc, 14, centerX, cy + 188.0f, 0.64f);
    if (s_tool == 0) {
        TextCenter(r, Tr(L"新便签会直接出现在桌面上，可随时拖动和编辑", L"New sticky notes appear on the desktop and can be dragged and edited anytime"), 13, centerX, cy + 232.0f, 0.52f);
    } else if (s_tool == 1) {
        const bool on = widgets::IsEnabled(widgets::kShot);
        const std::wstring st = on ? (Tr(L"当前状态：已开启 · 快捷键 ", L"Status: On · Hotkey ") + widgets::ShotHotkey())
                                   : (Tr(L"当前状态：已关闭 · 快捷键 ", L"Status: Off · Hotkey ") + widgets::ShotHotkey());
        TextCenter(r, st, 13, centerX, cy + 232.0f, on ? 0.82f : 0.52f, on);
    } else {
        TextCenter(r, Tr(L"点击下方按钮进入屏幕录像模式，可录制桌面或窗口", L"Click the button below to start screen recording of the desktop or a window"), 13, centerX, cy + 232.0f, 0.52f);
    }

    float bx = 0, by = 0, bw = 0, bh = 0;
    ToolActionBtnRect(L, bx, by, bw, bh);
    const bool hot = InRect(mx, my, bx, by, bw, bh);
    const bool shotOn = (s_tool == 1) && widgets::IsEnabled(widgets::kShot);
    const std::wstring label = s_tool == 0 ? Tr(L"＋ 新建便签", L"＋ New Sticky Note")
                             : (s_tool == 1 ? (shotOn ? Tr(L"关闭截图", L"Disable Screenshot") : Tr(L"开启截图", L"Enable Screenshot")) : Tr(L"启动屏幕录像", L"Start Screen Recording"));
    if (shotOn) {
        r.DrawRoundRect(bx, by, bw, bh, bh * 0.5f,
                        1, 1, 1, hot ? 0.24f : 0.13f, 1, 1, 1, hot ? 0.24f : 0.13f,
                        1.0f, 1, 1, 1, hot ? 0.42f : 0.22f);
    } else {
        r.DrawRoundRect(bx, by, bw, bh, bh * 0.5f,
                        0.22f, 0.48f, 0.95f, hot ? 0.95f : 0.82f,
                        0.16f, 0.34f, 0.82f, hot ? 0.96f : 0.86f,
                        1.0f, 0.55f, 0.75f, 0.98f, hot ? 0.60f : 0.35f);
    }
    TextCenterAt(r, label, 15, bx + bw * 0.5f, by + bh * 0.5f, 1.0f, true);
}

static bool ToolsHandAt(const GLayout& L, float mx, float my)
{
    for (int i = 0; i < kToolPageCount; ++i) {
        float x = 0, y = 0, w = 0, h = 0;
        ToolNavRect(L, i, x, y, w, h);
        if (InRect(mx, my, x, y, w, h)) return true;
    }
    {
        float sx = 0, sy = 0, sw = 0, sh = 0;
        ToolShortcutBtnRect(L, sx, sy, sw, sh);
        if (InRect(mx, my, sx, sy, sw, sh)) return true;
    }
    if (s_tool >= 3) return false;
    float bx = 0, by = 0, bw = 0, bh = 0;
    ToolActionBtnRect(L, bx, by, bw, bh);
    return InRect(mx, my, bx, by, bw, bh);
}

static void ToolsClick(const GLayout& L, float mx, float my)
{
    for (int i = 0; i < kToolPageCount; ++i) {
        float x = 0, y = 0, w = 0, h = 0;
        ToolNavRect(L, i, x, y, w, h);
        if (!InRect(mx, my, x, y, w, h)) continue;
        if (s_tool != i) {
            s_tool = i;
            s_msg.clear();
            s_msgUntil = 0;
            LogA("computer tools: switch tool");
        }
        return;
    }
    {
        float sx = 0, sy = 0, sw = 0, sh = 0;
        ToolShortcutBtnRect(L, sx, sy, sw, sh);
        if (InRect(mx, my, sx, sy, sw, sh)) {
            const std::wstring tn = ToolPageAt(s_tool).title;
            if (components::CreateToolDesktopShortcut(s_tool)) {
                SetMsg(Tr(L"已发送「", L"Shortcut created: ") + tn + Tr(L"」快捷方式到桌面", L" on the desktop"));
            } else {
                SetMsg(Tr(L"创建桌面快捷方式失败", L"Failed to create desktop shortcut"));
            }
            return;
        }
    }
    if (s_tool >= 3) return;
    float bx = 0, by = 0, bw = 0, bh = 0;
    ToolActionBtnRect(L, bx, by, bw, bh);
    if (!InRect(mx, my, bx, by, bw, bh)) return;
    if (s_tool == 0) {
        if (!g.cfg.featWidgets) { SetMsg(Tr(L"请先在「小组件」中开启小组件功能", L"Please enable Widgets first in “Widgets”")); return; }
        widgets::AddNote();
        SetMsg(Tr(L"已新建便签", L"New sticky note created"));
    } else if (s_tool == 1) {
        if (!g.cfg.featWidgets) { SetMsg(Tr(L"请先在「小组件」中开启小组件功能", L"Please enable Widgets first in “Widgets”")); return; }
        widgets::Toggle(widgets::kShot);
        SetMsg(widgets::IsEnabled(widgets::kShot) ? Tr(L"截图已开启，快捷键 ", L"Screenshot enabled, hotkey ") + widgets::ShotHotkey()
                                                  : Tr(L"截图已关闭", L"Screenshot disabled"));
    } else if (s_tool == 2) {
        const std::wstring shotDir = Utf8ToWide(g.cfg.shotDir);
        Finish(false);
        components::OpenScreenRecorder(g.trayHost, shotDir);
    }
}

// ---- 暂停 / 播放动画页
static void PauseCardRect(const GLayout& L, int i, float& x, float& y)
{
    const float total = kPauseCardW * 2.0f + kPauseGap;
    const float x0 = L.px + (L.pw - total) * 0.5f;
    x = x0 + (float)i * (kPauseCardW + kPauseGap);
    y = L.cy + kPauseCardsOff;
}

static void DrawPausePage(Renderer& r, const GLayout& L, float mx, float my)
{
    static const wchar_t* kGlyph[2] = { L"停", L"播" };
    static const wchar_t* kGlyphEn[2] = { L"P", L"P" };
    static const wchar_t* kTitle[2] = { L"暂停动画", L"播放动画" };
    static const wchar_t* kTitleEn[2] = { L"Pause Animation", L"Play Animation" };
    auto GlyphAt = [](int i) { return Tr(kGlyph[i], kGlyphEn[i]); };
    auto TitleAt = [](int i) { return Tr(kTitle[i], kTitleEn[i]); };
    static const wchar_t* kDesc[2] = {
        Tr(L"停在当前画面，停止动画刷新，更省电", L"Freeze the current frame and stop animation to save power"),
        Tr(L"继续播放动态壁纸，让画面动起来", L"Resume the dynamic wallpaper"),
    };
    const bool curState[2] = { g.paused, !g.paused };
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0;
        PauseCardRect(L, i, x, y);
        const bool hot = InRect(mx, my, x, y, kPauseCardW, kPauseCardH);
        DrawTileBg(r, x, y, kPauseCardW, kPauseCardH, hot, curState[i], true, 18.0f);
        DrawGlyphSquare(r, x + (kPauseCardW - 76.0f) * 0.5f, y + 38.0f, 76.0f, GlyphAt(i), true, i == 0 ? 2 : 1);
        TextCenter(r, TitleAt(i), 24, x + kPauseCardW * 0.5f, y + 136.0f, hot ? 1.0f : 0.92f);
        TextCenter(r, kDesc[i], 14, x + kPauseCardW * 0.5f, y + 174.0f, 0.62f);
        {
            const std::wstring label = curState[i] ? Tr(L"当前状态", L"Current State") : (i == 0 ? Tr(L"点击暂停", L"Click to Pause") : Tr(L"点击播放", L"Click to Play"));
            const float pw = 116.0f, ph = 34.0f;
            const float px = x + (kPauseCardW - pw) * 0.5f, py = y + kPauseCardH - 58.0f;
            if (curState[i])
                r.DrawRoundRect(px, py, pw, ph, ph * 0.5f, 0.20f, 0.62f, 0.42f, 0.82f, 0.12f, 0.46f, 0.32f, 0.86f,
                                1.0f, 0.55f, 0.95f, 0.78f, 0.45f);
            else
                r.DrawRoundRect(px, py, pw, ph, ph * 0.5f, 1, 1, 1, hot ? 0.20f : 0.10f, 1, 1, 1, hot ? 0.20f : 0.10f,
                                1.0f, 1, 1, 1, hot ? 0.36f : 0.18f);
            TextCenterAt(r, label, 13, px + pw * 0.5f, py + ph * 0.5f, 0.95f, true);
        }
    }
}

static bool PauseHandAt(const GLayout& L, float mx, float my)
{
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0;
        PauseCardRect(L, i, x, y);
        if (InRect(mx, my, x, y, kPauseCardW, kPauseCardH)) return true;
    }
    return false;
}

static void PauseClick(const GLayout& L, float mx, float my)
{
    for (int i = 0; i < 2; ++i) {
        float x = 0, y = 0;
        PauseCardRect(L, i, x, y);
        if (!InRect(mx, my, x, y, kPauseCardW, kPauseCardH)) continue;
        g.paused = (i == 0);
        Finish(false);
        return;
    }
}

static bool FeatureHandAt(const GLayout& L, float mx, float my)
{
    switch (s_page) {
    case 1: return TidyHandAt(L, mx, my);
    case 2: return PetHandAt(L, mx, my);
    case 3: return WidgetsHandAt(L, mx, my);
    case 4: return PauseHandAt(L, mx, my);
    case 5: return ToolsHandAt(L, mx, my);
    default: return false;
    }
}

static void FeatureClick(const GLayout& L, float mx, float my)
{
    switch (s_page) {
    case 1: TidyClick(L, mx, my); break;
    case 2: PetClick(L, mx, my); break;
    case 3: WidgetsClick(L, mx, my); break;
    case 4: PauseClick(L, mx, my); break;
    case 5: ToolsClick(L, mx, my); break;
    default: break;
    }
}

static void DrawPreview(Renderer& r, int W, int H);

// ---------------------------------------------------------------- 公开接口
bool IsOpen() { return s_open; }

// 面板当前窗口矩形（屏幕坐标）：Chrome 层只在这块区域接管鼠标，窗口外点击照常落到桌面
bool PanelRect(RECT& out)
{
    if (!IsPanelActive() || s_minimized) return false;
    if (s_preview) {
        // 全屏实时预览：整块桌面都归预览画面接管（点击任意处应用 / 右上角退出键），
        // Chrome 透明层的热区必须铺满整屏，否则窗口区域被裁空，退出键和底部预览条都画不出来。
        out.left = 0; out.top = 0; out.right = g.width; out.bottom = g.height;
        return out.right > out.left && out.bottom > out.top;
    }
    const GLayout L = CalcLayout(g.width, g.height);
    out.left = (LONG)L.px; out.top = (LONG)L.py;
    out.right = (LONG)(L.px + L.pw); out.bottom = (LONG)(L.py + L.ph);
    return out.right > out.left && out.bottom > out.top;
}

// 鼠标是否在右下角缩放手柄上（主循环据此显示斜向缩放光标）
bool GripAt(float mx, float my)
{
    if (!IsPanelActive() || s_preview || s_minimized) return false;
    const GLayout L = CalcLayout(g.width, g.height);
    return PanelGripAt(L, mx, my);
}

void Open()
{
    if (s_open) {
        // 已打开但处于最小化：再点一次入口（托盘/顶栏）就展开
        if (s_minimized) { s_minimized = false; chrome::SetFloating(true); LogA("wallgallery: restored from minimized"); }
        if (s_page != 0) {
            s_page = 0; s_tab = 0; s_preview = false; s_msg.clear(); s_msgUntil = 0;
            components::HideEmbeddedTools();
            LogA("wallgallery: switch to wallpaper page");
        }
        chrome::SetFloating(true);   // 再点一次入口：把窗口重新抬到普通窗口最前
        return;
    }
    if (!g.renderer.Ready()) return;
    components::HideEmbeddedTools();
    EnsurePanelGeo();
    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
    s_open = true;
    s_page = 0;
    s_tab = 0;
    s_preview = false;
    s_previewScene = -1;
    s_minimized = false;
    nav::SetModalOpen(true);
    chrome::SetFloating(true);
    s_savedScene = g.sceneIndex;
    s_savedCfg = g.cfg;
    s_onlinePage = 0;
    s_onlineTick = 0;
    s_dlFile.clear();
    s_msg.clear();
    s_opacityDrag = false;
    EnsureDynamicThumbs();
    RefreshOnline();
    onlinephotos::GalleryPrefetch(false);
    LogA("wallgallery: open");
}

// 打开功能桌面弹窗（1 桌面整理 / 2 桌面宠物 / 3 小组件 / 4 暂停与播放动画），沿用壁纸选择器的毛玻璃弹窗风格
void OpenFeature(int page)
{
    if (page < 1 || page > 5) page = 1;
    if (!g.renderer.Ready()) return;
    components::HideEmbeddedTools();
    EnsurePanelGeo();
    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
    if (!s_open) {
        s_open = true;
        s_savedScene = g.sceneIndex;
        s_savedCfg = g.cfg;
        s_onlinePage = 0;
        s_onlineTick = 0;
        s_dlFile.clear();
        EnsureDynamicThumbs();
    }
    s_page = page;
    s_tab = 0;
    s_preview = false;
    s_previewScene = -1;
    s_minimized = false;
    s_opacityDrag = false;
    nav::SetModalOpen(true);
    chrome::SetFloating(true);
    s_msg.clear();
    s_msgUntil = 0;
    LogA("featurepanel: open");
}

void Esc()
{
    if (!s_open) return;
    if (ModalGuardEsc()) return;          // 刚关掉 Logo 输入弹窗 / 文件框的那下 Esc 不关选择器
    if (s_preview) { CancelPreview(); return; }
    Finish(false);
}

void UpdateFrame(float dt)
{
    (void)dt;
    if (!s_open) return;
    SyncEmbeddedTools();

    // 在线原图下载完成：无论当前停在哪个标签页都要处理（点「在线壁纸」卡片下载后切走也不会丢）
    if (!s_dlFile.empty()) {
        std::wstring done;
        if (onlinephotos::TakeGalleryDownloaded(done)) {
            s_dlFile.clear();
            if (ApplyOnlineFile(done)) { Finish(true); return; }
            SetMsg(Tr(L"下载完成，但图片无法显示", L"Downloaded, but the image cannot be displayed"));
        } else if (!onlinephotos::GalleryDownloading()) {
            const std::wstring full = JoinPath(onlinephotos::GalleryDir(), s_dlFile);
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES && ApplyOnlineFile(full)) {
                s_dlFile.clear();
                Finish(true);
                return;
            }
            s_dlFile.clear();
            SetMsg(Tr(L"下载失败：请检查网络后重试", L"Download failed. Check your network and try again."));
        }
    }

    if (s_preview || s_minimized) return;

    // 小组件透明度滑杆：按住拖动时连续更新
    if (s_opacityDrag) {
        if (!g.mouseDown || s_page != 3) {
            s_opacityDrag = false;
        } else {
            const GLayout L = CalcLayout(g.width, g.height);
            const int t = OpacityFromX(L, (float)g.mousePos.x);
            if (t != 100 - widgets::Opacity()) {
                widgets::SetOpacity(100 - t);
                SetMsg(Tr(L"小组件透明度 ", L"Widget transparency ") + std::to_wstring(t) + L"%");
            }
        }
    }

    // 壁纸 LOGO 拖动摆放：按住预览里的 Logo 实时跟随鼠标，松手保存自定义位置
    if (s_logoDrag) {
        if (!g.mouseDown || s_page != 0 || s_tab != 3 || s_preview || s_minimized || !walllogo::HasLogo(g.cfg)) {
            if (s_logoDragMoved) {
                LogoCommit();
                SetMsg(Tr(L"Logo 位置已保存，可继续拖动微调", L"Logo position saved. Drag again to fine-tune."));
            }
            s_logoDrag = false;
            s_logoDragMoved = false;
        } else {
            const GLayout L = CalcLayout(g.width, g.height);
            float px = 0, py = 0, pw = 0, ph = 0, k = 1.0f, ox = 0, oy = 0;
            if (LogoPreviewMap(L, g.width, g.height, px, py, pw, ph, k, ox, oy)) {
                const float sxRaw = ((float)g.mousePos.x - ox) / k;
                const float syRaw = ((float)g.mousePos.y - oy) / k;
                const float sx = std::max(0.0f, std::min(sxRaw, (float)g.width));
                const float sy = std::max(0.0f, std::min(syRaw, (float)g.height));
                const float cx = sx + s_logoDragOffX, cy = sy + s_logoDragOffY;
                if (s_logoDragMoved || std::fabs(cx - s_logoDragCx) > 0.5f || std::fabs(cy - s_logoDragCy) > 0.5f) {
                    g.cfg.logoX = std::max(0.0f, std::min(cx / (float)g.width, 1.0f));
                    g.cfg.logoY = std::max(0.0f, std::min(cy / (float)g.height, 1.0f));
                    s_logoDragMoved = true;
                }
            }
        }
    }

    // 拖动 / 缩放面板窗口（松开左键时记住位置大小）
    if (s_dragging || s_resizing) {
        POINT pt = {};
        GetCursorPos(&pt);
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        if (s_dragging) {
            s_gx = pt.x - s_dragOffX;
            s_gy = pt.y - s_dragOffY;
            ClampPanelGeo();
        } else {
            int nw = s_rsW + (pt.x - s_rsX);
            int nh = s_rsH + (pt.y - s_rsY);
            if (nw < kGalMinW) nw = kGalMinW;
            if (nh < kGalMinH) nh = kGalMinH;
            const int maxW = sw - s_gx, maxH = sh - s_gy;
            if (nw > maxW) nw = maxW > kGalMinW ? maxW : kGalMinW;
            if (nh > maxH) nh = maxH > kGalMinH ? maxH : kGalMinH;
            s_gw = nw; s_gh = nh;
        }
        if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
            s_dragging = false;
            s_resizing = false;
            ClampPanelGeo();
            SavePanelGeo();
        }
    }

    if (s_tab == 1) {
        const DWORD now = GetTickCount();
        if (s_onlineTick == 0 || (DWORD)(now - s_onlineTick) >= 400) {
            s_online = onlinephotos::GalleryList();
            s_onlineTick = now;
        }
    }
    // 动态/本地页不再做悬停自动预览：只有点卡片上的「▶ 预览」才进整屏实时预览
}

void Click(float mx, float my)
{
    if (!s_open) return;
    if (ModalGuardClicks()) return;        // 刚关掉 Logo 输入弹窗 / 文件框：弹窗里那次点击不落到选择器上

    if (s_preview) {
        float ex = 0, ey = 0, ew = 0, eh = 0;
        PreviewExitRect(g.width, g.height, ex, ey, ew, eh);
        if (InRect(mx, my, ex, ey, ew, eh)) { CancelPreview(); return; }   // 右上角「退出预览」
        float bx = 0, by = 0, bw = 0, bh = 0;
        PreviewBarRect(g.width, g.height, bx, by, bw, bh);
        if (InRect(mx, my, bx, by, bw, bh)) {
            float rx = 0, ry = 0;
            PreviewBackRect(bx, by, rx, ry);
            if (InRect(mx, my, rx, ry, 104.0f, 30.0f)) { CancelPreview(); return; }   // 返回列表
            float mw = 0, mh = 0, mgap = 0;
            PreviewMiniSize(bw, mw, mh, mgap);
            for (int i = 0; i < kDynCount; ++i) {
                float x = 0, y = 0;
                PreviewMiniRect(bx, by, bw, bh, i, x, y);
                if (InRect(mx, my, x, y, mw, mh)) {
                    // 点小图：换一款继续实时预览（不写配置）；点屏幕其他位置才应用
                    const int sc = kDyn[i].scene;
                    if (sc != s_previewScene && sc >= 0 && sc < (int)g.scenes.size()) {
                        s_previewScene = sc;
                        ApplyScene(sc);
                        LogA("wallgallery: preview switch");
                    }
                    return;
                }
            }
            return;                                // 点条内空白：不处理
        }
        ApplyDynamic(s_previewScene);              // 点屏幕其他位置：应用当前预览
        return;
    }

    if (s_minimized) {
        float cx = 0, cy = 0, cw = 0, ch = 0;
        ChipRect(g.width, g.height, cx, cy, cw, ch);
        if (InRect(mx, my, cx + cw - 46.0f, cy + 12.0f, 32.0f, 32.0f)) { Finish(false); return; }
        if (InRect(mx, my, cx, cy, cw, ch)) {
            s_minimized = false;
            chrome::SetFloating(true);
            s_msg.clear();
            LogA("wallgallery: restored from minimized");
        }
        return;                                    // 最小化时点桌面其他地方不关闭（不自动隐藏）
    }

    const GLayout L = CalcLayout(g.width, g.height);
    if (PanelGripAt(L, mx, my)) {
        POINT pt = {};
        GetCursorPos(&pt);
        s_resizing = true;
        s_rsW = s_gw; s_rsH = s_gh;
        s_rsX = pt.x; s_rsY = pt.y;
        LogA("featurepanel: resize start");
        return;
    }
    float clx = 0, cly = 0;
    CloseRect(L, clx, cly);
    if (InRect(mx, my, clx, cly, 34.0f, 34.0f)) { Finish(false); return; }

    float mnx = 0, mny = 0;
    MinimizeRect(L, mnx, mny);
    if (InRect(mx, my, mnx, mny, 34.0f, 34.0f)) {
        s_minimized = true;
        components::HideEmbeddedTools();
        chrome::SetFloating(false);
        s_msg.clear();
        LogA("wallgallery: minimized");
        return;
    }

    // 标题栏「自动壁纸」开关（仅壁纸选择器页可用）
    if (s_page == 0 && AutoBtnFits(L)) {
        float abx = 0, aby = 0;
        AutoBtnRect(L, abx, aby);
        if (InRect(mx, my, abx, aby, kAutoBtnW, kAutoBtnH)) {
            ToggleAutoWallpaper();
            SetMsg(g.cfg.autoWallpaper ? Tr(L"自动壁纸已开启：每 30 秒换一张联网美图", L"Auto wallpaper on: a new online photo every 30 seconds") : Tr(L"自动壁纸已关闭", L"Auto wallpaper turned off"));
            return;
        }
    }

    if (s_page == 0) {
        for (int i = 0; i < kTabCount; ++i) {
            float tx = 0, ty = 0;
            TabRect(L, i, tx, ty);
            if (InRect(mx, my, tx, ty, kTabW, kTabH)) {
                if (s_tab != i) {
                    s_tab = i;
                    s_msg.clear();
                    if (i == 1) { s_onlineTick = 0; onlinephotos::GalleryPrefetch(false); }
                }
                return;
            }
        }
    }

    // 标题栏空白处按住可拖动窗口（位置与大小会记住，和网址导航一样）
    if (mx >= L.px && mx <= L.px + L.pw && my >= L.py && my <= L.py + 58.0f) {
        POINT pt = {};
        GetCursorPos(&pt);
        s_dragging = true;
        s_dragOffX = pt.x - s_gx;
        s_dragOffY = pt.y - s_gy;
        LogA("featurepanel: drag start");
        return;
    }

    // 点面板外（桌面空白处）不隐藏选择器：保持面板展开，也不把这次点击传给下面的图标/桌面
    if (mx < L.px || mx > L.px + L.pw || my < L.py || my > L.py + L.ph) return;

    if (s_page != 0) { FeatureClick(L, mx, my); return; }

    if (s_tab == 3) { LogoTabClick(L, mx, my); return; }

    const int hover = HitCard(L, mx, my);
    if (s_tab == 0) {
        // 壁纸密度调节条
        float mx1 = 0, my1 = 0, mx2 = 0, my2 = 0, rx = 0, ry = 0;
        DensityMinusRect(L, mx1, my1);
        DensityPlusRect(L, mx2, my2);
        DensityResetRect(L, rx, ry);
        if (InRect(mx, my, mx1, my1, kDensBtnW, kDensBtnH)) {
            if (g.cfg.density > 0.25f) SetDensity(g.cfg.density - 0.15f);
            SetMsg(Tr(L"壁纸密度 ", L"Wallpaper density ") + std::to_wstring((int)(g.cfg.density * 100.0f + 0.5f)) + L"%");
            return;
        }
        if (InRect(mx, my, mx2, my2, kDensBtnW, kDensBtnH)) {
            if (g.cfg.density < 2.5f) SetDensity(g.cfg.density + 0.15f);
            SetMsg(Tr(L"壁纸密度 ", L"Wallpaper density ") + std::to_wstring((int)(g.cfg.density * 100.0f + 0.5f)) + L"%");
            return;
        }
        if (InRect(mx, my, rx, ry, kDensResetW, kDensBtnH)) {
            SetDensity(1.0f);
            SetMsg(Tr(L"壁纸密度已复位 100%", L"Wallpaper density reset to 100%"));
            return;
        }
        if (hover >= 0 && hover < kDynCount) {
            float pbx = 0, pby = 0, pbw = 0, pbh = 0;
            PreviewBtnRect(L, hover, pbx, pby, pbw, pbh);
            if (InRect(mx, my, pbx, pby, pbw, pbh)) StartPreview(kDyn[hover].scene);   // 显式预览
            else ApplyDynamic(kDyn[hover].scene);
        }
        return;
    }

    if (s_tab == 1) {
        const float btnY = L.py + L.ph - 58.0f;
        const int pages = OnlinePages(L);
        if (my >= btnY && my <= btnY + 30.0f) {
            if (InRect(mx, my, L.cx, btnY, 36.0f, 30.0f)) {
                if (s_onlinePage > 0) --s_onlinePage;
                return;
            }
            if (InRect(mx, my, L.cx + 116.0f, btnY, 36.0f, 30.0f)) {
                if (s_onlinePage + 1 < pages) ++s_onlinePage;
                return;
            }
            if (InRect(mx, my, L.cx + 166.0f, btnY, 118.0f, 30.0f)) {
                onlinephotos::GalleryPrefetch(true);
                s_onlineTick = 0;
                SetMsg(Tr(L"正在从必应获取更多壁纸…", L"Fetching more wallpapers from Bing…"));
                LogA("wallgallery: refresh online list");
                return;
            }
        }
        if (hover >= 0) {
            if (s_onlineTick == 0) RefreshOnline();
            const int idx = s_onlinePage * L.per + hover;
            if (idx >= 0 && idx < (int)s_online.size()) {
                const onlinephotos::GalleryItem item = s_online[(size_t)idx];
                const std::wstring full = JoinPath(onlinephotos::GalleryDir(), item.file);
                if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    if (ApplyOnlineFile(full)) Finish(true);
                    else SetMsg(Tr(L"无法显示这张壁纸", L"Cannot display this wallpaper"));
                } else if (s_dlFile.empty() && !onlinephotos::GalleryDownloading()) {
                    s_dlFile = item.file;
                    onlinephotos::RequestGalleryFull(item.file);
                    SetMsg(Tr(L"正在下载壁纸原图…", L"Downloading full wallpaper…"));
                    LogA("wallgallery: full image download requested");
                }
            }
        }
        return;
    }

    if (hover >= 0 && hover < LC_COUNT) {
        LocalClick(hover);
    }
}

void Wheel(int delta)
{
    if (!s_open || s_preview || s_minimized || s_page != 0 || s_tab != 1 || delta == 0) return;
    if (s_onlineTick == 0) RefreshOnline();
    const GLayout L = CalcLayout(g.width, g.height);
    const int pages = OnlinePages(L);
    if (delta < 0) { if (s_onlinePage + 1 < pages) ++s_onlinePage; }
    else           { if (s_onlinePage > 0) --s_onlinePage; }
}

bool HandAt(float mx, float my)
{
    if (!s_open) return false;
    if (s_preview) return true;                    // 预览时整屏都可点（点击应用）
    if (s_minimized) {
        float cx = 0, cy = 0, cw = 0, ch = 0;
        ChipRect(g.width, g.height, cx, cy, cw, ch);
        return InRect(mx, my, cx, cy, cw, ch);
    }
    const GLayout L = CalcLayout(g.width, g.height);
    if (mx < L.px || mx > L.px + L.pw || my < L.py || my > L.py + L.ph) return false;
    {
        float clx = 0, cly = 0;
        CloseRect(L, clx, cly);
        if (InRect(mx, my, clx, cly, 34.0f, 34.0f)) return true;
        float mnx = 0, mny = 0;
        MinimizeRect(L, mnx, mny);
        if (InRect(mx, my, mnx, mny, 34.0f, 34.0f)) return true;
    }
    if (s_page != 0) return FeatureHandAt(L, mx, my);
    if (HitCard(L, mx, my) >= 0) return true;
    for (int i = 0; i < kTabCount; ++i) {
        float tx = 0, ty = 0;
        TabRect(L, i, tx, ty);
        if (InRect(mx, my, tx, ty, kTabW, kTabH)) return true;
    }
    if (AutoBtnFits(L)) {
        float abx = 0, aby = 0;
        AutoBtnRect(L, abx, aby);
        if (InRect(mx, my, abx, aby, kAutoBtnW, kAutoBtnH)) return true;
    }
    if (s_tab == 1) {
        const float btnY = L.py + L.ph - 58.0f;
        if (my >= btnY && my <= btnY + 30.0f &&
            (InRect(mx, my, L.cx, btnY, 36.0f, 30.0f) ||
             InRect(mx, my, L.cx + 116.0f, btnY, 36.0f, 30.0f) ||
             InRect(mx, my, L.cx + 166.0f, btnY, 118.0f, 30.0f)))
            return true;
    }
    if (s_tab == 3) return LogoHandAt(L, mx, my);
    return false;
}

static void DrawChip(Renderer& r, int W, int H)
{
    const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;
    float cx = 0, cy = 0, cw = 0, ch = 0;
    ChipRect(W, H, cx, cy, cw, ch);
    const bool hotChip = InRect(mx, my, cx, cy, cw, ch);
    const bool hotClose = InRect(mx, my, cx + cw - 46.0f, cy + 12.0f, 32.0f, 32.0f);

    // 与主弹窗同理：Chrome 层窗口区域就是该矩形，外阴影会被系统裁在区域外、只在圆角外残留方形暗角，故不画
    r.DrawRoundRect(cx, cy, cw, ch, 28.0f,
                    0.10f, 0.11f, 0.16f, 0.93f,
                    0.05f, 0.06f, 0.10f, 0.95f,
                    1.0f, 1.0f, 1.0f, 1.0f, hotChip ? 0.44f : 0.24f);
    // 小徽标
    r.DrawRoundRect(cx + 16.0f, cy + 13.0f, 30.0f, 30.0f, 10.0f,
                    0.35f, 0.55f, 0.95f, 0.95f,
                    0.16f, 0.30f, 0.78f, 0.95f);
    TextCenterAt(r, PageChipGlyphText(s_page), 15, cx + 31.0f, cy + 28.0f, 0.98f, true);
    TextAt(r, PageChipTitleText(s_page), 16, cx + 58.0f, cy + 9.0f, 0.95f, true);
    TextAt(r, Tr(L"已最小化 · 点击展开", L"Minimized · Click to expand"), 12, cx + 58.0f, cy + 33.0f, 0.64f);
    // 关闭
    r.DrawRoundRect(cx + cw - 46.0f, cy + 12.0f, 32.0f, 32.0f, 16.0f,
                    1, 1, 1, hotClose ? 0.22f : 0.08f,
                    1, 1, 1, hotClose ? 0.22f : 0.08f);
    TextCenterAt(r, L"×", 17, cx + cw - 30.0f, cy + 28.0f, hotClose ? 1.0f : 0.82f);
}

static void DrawPreview(Renderer& r, int W, int H)
{
    float bx = 0, by = 0, bw = 0, bh = 0;
    PreviewBarRect(W, H, bx, by, bw, bh);
    const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;

    r.DrawRoundRect(bx, by, bw, bh, 22.0f,
                    0.08f, 0.09f, 0.13f, 0.88f,
                    0.04f, 0.05f, 0.08f, 0.92f,
                    1.0f, 1.0f, 1.0f, 1.0f, 0.24f);

    Scene* sc = (s_previewScene >= 0 && s_previewScene < (int)g.scenes.size()) ? g.scenes[s_previewScene] : nullptr;
    const std::wstring name = sc ? wpgal::DynName(sc->Name()) : std::wstring();
    TextAt(r, name, 22, bx + 26.0f, by + 16.0f, 0.98f, true);
    TextAt(r, Tr(L"实时预览中 · 点击屏幕任意处应用 · 点小图换一款", L"Live preview · Click anywhere to apply · Click a thumbnail to switch"), 13, bx + 26.0f, by + 56.0f, 0.66f);
    TextAt(r, Tr(L"右上角「× 退出预览」或按 Esc 返回列表", L"“× Exit Preview” at top-right or Esc to go back"), 12, bx + 26.0f, by + 78.0f, 0.54f);

    // 返回列表按钮
    float rx = 0, ry = 0;
    PreviewBackRect(bx, by, rx, ry);
    const bool backHot = InRect(mx, my, rx, ry, 104.0f, 30.0f);
    r.DrawRoundRect(rx, ry, 104.0f, 30.0f, 15.0f,
                    1, 1, 1, backHot ? 0.22f : 0.11f,
                    1, 1, 1, backHot ? 0.22f : 0.11f,
                    1.0f, 1, 1, 1, backHot ? 0.48f : 0.22f);
    TextCenterAt(r, Tr(L"‹ 返回列表", L"‹ Back to List"), 13, rx + 52.0f, ry + 15.0f, backHot ? 1.0f : 0.92f, true);

    float miniW = kMiniW, miniH = kMiniH, miniGap = kMiniGap;
    PreviewMiniSize(bw, miniW, miniH, miniGap);
    for (int i = 0; i < kDynCount; ++i) {
        float x = 0, y = 0;
        PreviewMiniRect(bx, by, bw, bh, i, x, y);
        const bool hot = InRect(mx, my, x, y, miniW, miniH);
        const bool cur = (kDyn[i].scene == s_previewScene);
        auto it = s_dynThumb.find(kDyn[i].scene);
        if (it != s_dynThumb.end() && it->second)
            r.DrawTexture(it->second, x, y, miniW, miniH, cur ? 1.0f : (hot ? 0.92f : 0.66f));
        else
            r.DrawRoundRect(x, y, miniW, miniH, 6.0f, 0.22f, 0.25f, 0.35f, 0.95f, 0.11f, 0.13f, 0.19f, 0.95f);
        if (cur || hot)
            r.DrawRoundRect(x, y, miniW, miniH, 6.0f, 0, 0, 0, 0.0f, 0, 0, 0, 0.0f,
                            cur ? 2.5f : 1.5f,
                            cur ? 0.60f : 1.0f, cur ? 0.85f : 1.0f, 1.0f,
                            cur ? 1.0f : 0.55f);
    }
    // 右上角「退出预览」：独立于底部预览条，始终浮在桌面预览画面上（高对比红色胶囊 + 投影）
    {
        float ex = 0, ey = 0, ew = 0, eh = 0;
        PreviewExitRect(W, H, ex, ey, ew, eh);
        const bool eHot = InRect(mx, my, ex, ey, ew, eh);
        r.DrawShadow(ex, ey + 4.0f, ew, eh, eh * 0.5f, 18.0f, 0.50f);
        r.DrawRoundRect(ex, ey, ew, eh, eh * 0.5f,
                        eHot ? 1.00f : 0.92f, eHot ? 0.32f : 0.22f, eHot ? 0.26f : 0.20f, 0.98f,
                        eHot ? 0.82f : 0.72f, eHot ? 0.16f : 0.11f, eHot ? 0.16f : 0.14f, 0.98f,
                        2.5f, 1.0f, 1.0f, 1.0f, eHot ? 0.90f : 0.55f);
        // 左侧 × 圆形图标
        const float cx = ex + 28.0f, cy = ey + eh * 0.5f, cr = 14.0f;
        r.DrawRoundRect(cx - cr, cy - cr, cr * 2.0f, cr * 2.0f, cr,
                        1, 1, 1, eHot ? 0.30f : 0.22f, 1, 1, 1, eHot ? 0.30f : 0.22f);
        TextCenterAt(r, L"×", 20, cx, cy - 1.0f, 1.0f, true);
        TextAt(r, Tr(L"退出预览", L"Exit Preview"), 16, ex + 52.0f, cy - 11.0f, 1.0f, true);
    }
}

// 壁纸 Logo 设置页：文字 / 图片 / 位置 / 大小 + 右侧壁纸效果预览
static void DrawLogoTab(Renderer& r, const GLayout& L, float mx, float my)
{
    // ---- 文字 Logo
    TextAt(r, Tr(L"文字 LOGO", L"Text LOGO"), 14, L.cx, L.cy + 20.0f, 0.82f, true);
    {
        float x = 0, y = 0, w = 0, h = 0;
        LogoTextInputRect(L, x, y, w, h);
        const bool hot = InRect(mx, my, x, y, w, h);
        r.DrawRoundRect(x, y, w, h, 9.0f,
                        0.0f, 0.0f, 0.0f, 0.30f,
                        0.0f, 0.0f, 0.0f, 0.30f,
                        1.0f, 1, 1, 1, hot ? 0.46f : 0.20f);
        const std::wstring txt = Utf8ToWide(g.cfg.logoText);
        if (txt.empty()) {
            TextAt(r, Tr(L"点击输入 Logo 文字（支持中文）…", L"Click to enter Logo text…"), 15, x + 14.0f, y + 11.0f, 0.44f);
        } else if (TextLayer* t = GetText(r, Cut(txt, 26), 16, true)) {
            r.DrawText(*t, x + 14.0f, y + (h - (float)t->h) * 0.5f, 0.96f);
        }
        LogoTextClearRect(L, x, y, w, h);
        DrawPillBtn(r, x, y, w, h, Tr(L"清空", L"Clear"), 14, InRect(mx, my, x, y, w, h), !txt.empty());
    }

    // ---- 图片 Logo
    TextAt(r, Tr(L"图片 LOGO", L"Image LOGO"), 14, L.cx, L.cy + 95.0f, 0.82f, true);
    {
        float x = 0, y = 0, w = 0, h = 0;
        const std::wstring imgPath = Utf8ToWide(g.cfg.logoImage);
        LogoImgThumbRect(L, x, y, w, h);
        const bool thHot = InRect(mx, my, x, y, w, h);
        r.DrawRoundRect(x, y, w, h, 9.0f,
                        0.0f, 0.0f, 0.0f, 0.30f,
                        0.0f, 0.0f, 0.0f, 0.30f,
                        1.0f, 1, 1, 1, thHot ? 0.55f : 0.20f);
        int iw = 0, ih = 0;
        ID3D11ShaderResourceView* srv = imgPath.empty() ? nullptr
                                       : walllogo::CachedImage(g.renderer, imgPath, &iw, &ih);
        if (srv && iw > 0 && ih > 0) {
            const float pad = 6.0f;
            const float sc = std::min((w - pad * 2.0f) / (float)iw, (h - pad * 2.0f) / (float)ih);
            const float dw = (float)iw * sc, dh = (float)ih * sc;
            r.DrawTexture(srv, x + (w - dw) * 0.5f, y + (h - dh) * 0.5f, dw, dh, 1.0f);
        } else {
            TextCenterAt(r, imgPath.empty() ? Tr(L"未选择图片", L"No image selected") : Tr(L"图片无法显示", L"Image cannot be displayed"), 14,
                         x + w * 0.5f, y + h * 0.5f, 0.44f);
        }
        float bx = 0, by = 0, bw = 0, bh = 0;
        LogoImgPickRect(L, bx, by, bw, bh);
        DrawPillBtn(r, bx, by, bw, bh, Tr(L"选择图片…", L"Choose Image…"), 14, InRect(mx, my, bx, by, bw, bh), true);
        const float pickRight = bx + bw;
        LogoImgClearRect(L, bx, by, bw, bh);
        DrawPillBtn(r, bx, by, bw, bh, Tr(L"清除", L"Remove"), 14, InRect(mx, my, bx, by, bw, bh), !imgPath.empty());
        std::wstring name;
        if (imgPath.empty()) {
            name = Tr(L"未设置图片（推荐透明底 PNG）", L"No image selected (transparent PNG recommended)");
        } else {
            const size_t sl = imgPath.find_last_of(L"\\/");
            name = (sl == std::wstring::npos) ? imgPath : imgPath.substr(sl + 1);
        }
        (void)pickRight;
        TextAt(r, Cut(name, 24), 12, bx, by + bh + 8.0f, 0.56f);
    }

    // ---- 九宫格位置 / 手动自由摆放
    TextAt(r, Tr(L"显示位置", L"Display Position"), 14, L.cx, L.cy + 199.0f, 0.82f, true);
    const bool customPos = (g.cfg.logoX >= 0.0f && g.cfg.logoY >= 0.0f);
    const int curPos = (g.cfg.logoPos >= 0 && g.cfg.logoPos <= 8) ? g.cfg.logoPos : 8;
    for (int i = 0; i < 9; ++i) {
        float x = 0, y = 0;
        LogoPosBtnRect(L, i, x, y);
        const bool sel = (!customPos && i == curPos);
        const bool hot = InRect(mx, my, x, y, kLogoPosBtnW, kLogoPosBtnH);
        if (sel)
            r.DrawRoundRect(x, y, kLogoPosBtnW, kLogoPosBtnH, 8.0f,
                            0.22f, 0.46f, 0.88f, 0.85f,
                            0.14f, 0.32f, 0.74f, 0.90f,
                            1.0f, 0.60f, 0.82f, 1.0f, 0.85f);
        else
            r.DrawRoundRect(x, y, kLogoPosBtnW, kLogoPosBtnH, 8.0f,
                            1, 1, 1, hot ? 0.16f : 0.06f,
                            1, 1, 1, hot ? 0.16f : 0.06f,
                            1.0f, 1, 1, 1, hot ? 0.34f : 0.12f);
        // 迷你屏幕示意：小框里在对应锚点放一个亮点
        const float sx = x + (kLogoPosBtnW - 26.0f) * 0.5f, sy = y + (kLogoPosBtnH - 16.0f) * 0.5f;
        r.DrawRoundRect(sx, sy, 26.0f, 16.0f, 3.0f,
                        0, 0, 0, 0.0f, 0, 0, 0, 0.0f,
                        1.0f, 1, 1, 1, sel ? 0.55f : 0.32f);
        const int col = i % 3, row = i / 3;
        const float dotW = 6.0f, dotH = 4.0f;
        const float dx = sx + (col == 0 ? 3.0f : (col == 1 ? (26.0f - dotW) * 0.5f : 26.0f - 3.0f - dotW));
        const float dy = sy + (row == 0 ? 2.5f : (row == 1 ? (16.0f - dotH) * 0.5f : 16.0f - 2.5f - dotH));
        if (sel) r.DrawRoundRect(dx, dy, dotW, dotH, 2.0f, 0.94f, 0.98f, 1.0f, 1.0f, 0.94f, 0.98f, 1.0f, 1.0f);
        else     r.DrawRoundRect(dx, dy, dotW, dotH, 2.0f, 1, 1, 1, hot ? 0.85f : 0.50f, 1, 1, 1, hot ? 0.85f : 0.50f);
    }
    TextAt(r, customPos
               ? Tr(L"当前位置：自由摆放（可拖动右侧预览中的 Logo）", L"Current position: Custom (drag the LOGO in the preview)")
               : std::wstring(Tr(L"当前位置：", L"Current position: ")) + LogoPosName(curPos), 13,
           L.cx + 96.0f + 3.0f * (kLogoPosBtnW + kLogoPosGapX) + 12.0f, L.cy + 236.0f, 0.68f);

    // ---- 大小
    TextAt(r, Tr(L"LOGO 大小", L"LOGO Size"), 14, L.cx, LogoSizeBarY(L) + 6.0f, 0.82f, true);
    {
        float x1 = 0, y1 = 0, x2 = 0, y2 = 0, rx = 0, ry = 0;
        LogoSizeMinusRect(L, x1, y1);
        LogoSizePlusRect(L, x2, y2);
        LogoSizeResetRect(L, rx, ry);
        const int curSz = std::max(50, std::min(200, g.cfg.logoSize));
        DrawPillBtn(r, x1, y1, kLogoBtnW, kLogoBtnH, L"−", 18, InRect(mx, my, x1, y1, kLogoBtnW, kLogoBtnH), curSz > 50);
        TextCenterAt(r, std::to_wstring(curSz) + L"%", 13, x1 + kLogoBtnW + 28.0f, y1 + kLogoBtnH * 0.5f, 0.86f, true);
        DrawPillBtn(r, x2, y2, kLogoBtnW, kLogoBtnH, L"+", 18, InRect(mx, my, x2, y2, kLogoBtnW, kLogoBtnH), curSz < 200);
        DrawPillBtn(r, rx, ry, kLogoResetW, kLogoBtnH, Tr(L"复位", L"Reset"), 13, InRect(mx, my, rx, ry, kLogoResetW, kLogoBtnH), true);
    }

    // ---- 右侧壁纸效果预览（按当前屏幕比例缩小，所见即所得）
    {
        float x = 0, y = 0, w = 0, h = 0;
        LogoPreviewRect(L, x, y, w, h);
        r.DrawShadow(x, y + 4.0f, w, h, 14.0f, 18.0f, 0.32f);
        r.DrawRoundRect(x, y, w, h, 14.0f,
                        0.06f, 0.09f, 0.20f, 0.96f,
                        0.14f, 0.09f, 0.26f, 0.96f,
                        1.0f, 1, 1, 1, 0.24f);
        if (walllogo::HasLogo(g.cfg)) {
            walllogo::DrawPreview(g.renderer, x + 1.0f, y + 1.0f, w - 2.0f, h - 2.0f,
                                  g.width, g.height, g.cfg);
            // 可拖动提示：鼠标移到预览上或正在拖动时，给 Logo 套一圈细虚线框
            float px = 0, py = 0, pw = 0, ph = 0, k = 1.0f, ox = 0, oy = 0;
            float bx = 0, by = 0, bw = 0, bh = 0;
            if (LogoPreviewMap(L, g.width, g.height, px, py, pw, ph, k, ox, oy) &&
                walllogo::Bounds(g.renderer, g.width, g.height, g.cfg, bx, by, bw, bh)) {
                const float lx = ox + bx * k, ly = oy + by * k, lw = bw * k, lh = bh * k;
                const bool hot = InRect(mx, my, px, py, pw, ph);
                if (s_logoDrag || hot)
                    r.DrawRoundRect(lx - 7.0f, ly - 7.0f, lw + 14.0f, lh + 14.0f, 7.0f,
                                    0, 0, 0, 0.0f, 0, 0, 0, 0.0f,
                                    1.2f, 1, 1, 1, s_logoDrag ? 0.92f : 0.38f);
            }
        } else {
            TextCenterAt(r, Tr(L"设置文字或图片后，这里会预览效果", L"Set text or an image to preview the effect here"), 14, x + w * 0.5f, y + h * 0.5f, 0.52f);
        }
        TextAt(r, walllogo::HasLogo(g.cfg)
                      ? Tr(L"壁纸效果预览（在预览里拖动 Logo 可自由调整位置）", L"Wallpaper preview (drag the LOGO here to reposition freely)")
                      : Tr(L"壁纸效果预览（按当前屏幕比例缩小）", L"Wallpaper preview (scaled to screen aspect ratio)"), 12, x, y + h + 10.0f, 0.52f);
    }
}

void Draw(Renderer& r, int W, int H)
{
    if (!s_open || !r.Ready()) return;
    if (s_minimized) { DrawChip(r, W, H); return; }
    if (s_preview) { DrawPreview(r, W, H); return; }

    const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;
    const GLayout L = CalcLayout(W, H);
    const int hover = HitCard(L, mx, my);

    // 面板底：优先真毛玻璃（复用 icons.Draw 已抓好的壁纸模糊背景），否则深色半透明
    bool glass = r.BlurBackdropReady();
    if (!glass) glass = r.CaptureBlurBackdrop(2.2f);

    // 注意：面板画在 Chrome 叠加层上，而窗口区域（SetWindowRgn）就是面板矩形本身，
    // 区域外会被系统裁掉。外阴影会被裁在矩形外、只在圆角外的方形三角区里残留一圈暗角
    //（用户反馈的「圆角边有残留」），所以这里不再画外阴影，只保留圆角玻璃底 + 细亮边。
    if (glass) {
        r.DrawGlassRoundRect(L.px, L.py, L.pw, L.ph, 20.0f,
                             0.11f, 0.12f, 0.17f, 0.80f,
                             0.05f, 0.06f, 0.09f, 0.86f,
                             1.0f, 1.0f, 1.0f, 1.0f, 0.24f);
    } else {
        r.DrawRoundRect(L.px, L.py, L.pw, L.ph, 20.0f,
                        0.11f, 0.12f, 0.17f, 0.96f,
                        0.05f, 0.06f, 0.09f, 0.97f,
                        1.0f, 1.0f, 1.0f, 1.0f, 0.24f);
    }
    // 右下角缩放把手（两条直角细线）
    {
        const float ga = (s_resizing || PanelGripAt(L, mx, my)) ? 0.62f : 0.30f;
        r.DrawRoundRect(L.px + L.pw - 22.0f, L.py + L.ph - 9.0f, 12.0f, 2.0f, 1.0f,
                        1, 1, 1, ga, 1, 1, 1, ga);
        r.DrawRoundRect(L.px + L.pw - 9.0f, L.py + L.ph - 22.0f, 2.0f, 12.0f, 1.0f,
                        1, 1, 1, ga, 1, 1, 1, ga);
    }

    // 标题 + 副标题
    TextAt(r, PageTitleText(s_page), 22, L.px + 28.0f, L.py + 17.0f, 0.98f, true);
    if (s_page != 0)
        TextAt(r, PageSubtitleText(s_page), 13, L.px + 148.0f, L.py + 27.0f, 0.56f);

    // 标签页（仅壁纸选择器页）
    if (s_page == 0) {
        for (int i = 0; i < kTabCount; ++i) {
            float tx = 0, ty = 0;
            TabRect(L, i, tx, ty);
            const bool cur = (s_tab == i);
            const bool hot = InRect(mx, my, tx, ty, kTabW, kTabH);
            const float ba = cur ? 0.18f : (hot ? 0.10f : 0.0f);
            if (ba > 0.0f)
                r.DrawRoundRect(tx, ty, kTabW, kTabH, 17.0f, 1, 1, 1, ba, 1, 1, 1, ba,
                                cur ? 1.0f : 0.0f, 1, 1, 1, cur ? 0.22f : 0.0f);
            TextCenterAt(r, TabName(i), 15, tx + kTabW * 0.5f, ty + kTabH * 0.5f,
                         cur ? 0.98f : (hot ? 0.85f : 0.60f), cur);
        }
    }

    // 最小化按钮
    float mnx = 0, mny = 0;
    MinimizeRect(L, mnx, mny);
    const bool mnHot = InRect(mx, my, mnx, mny, 34.0f, 34.0f);
    r.DrawRoundRect(mnx, mny, 34.0f, 34.0f, 17.0f, 1, 1, 1, mnHot ? 0.20f : 0.08f, 1, 1, 1, mnHot ? 0.20f : 0.08f);
    r.DrawRoundRect(mnx + 11.0f, mny + 16.0f, 12.0f, 2.2f, 1.1f,
                    1, 1, 1, mnHot ? 1.0f : 0.82f, 1, 1, 1, mnHot ? 1.0f : 0.82f);

    // 关闭按钮
    float clx = 0, cly = 0;
    CloseRect(L, clx, cly);
    const bool clHot = InRect(mx, my, clx, cly, 34.0f, 34.0f);
    r.DrawRoundRect(clx, cly, 34.0f, 34.0f, 17.0f, 1, 1, 1, clHot ? 0.20f : 0.08f, 1, 1, 1, clHot ? 0.20f : 0.08f);
    TextCenterAt(r, L"×", 20, clx + 17.0f, cly + 17.0f, clHot ? 1.0f : 0.82f);

    // 标题栏「自动壁纸」开关（仅壁纸选择器页；最小化按钮左边；开启时绿色高亮 + 状态点）
    if (s_page == 0 && AutoBtnFits(L)) {
        float abx = 0, aby = 0;
        AutoBtnRect(L, abx, aby);
        const bool autoOn = g.cfg.autoWallpaper;
        const bool aHot = InRect(mx, my, abx, aby, kAutoBtnW, kAutoBtnH);
        if (autoOn) {
            r.DrawRoundRect(abx, aby, kAutoBtnW, kAutoBtnH, 17.0f,
                            0.16f, 0.52f, 0.42f, aHot ? 0.95f : 0.82f,
                            0.11f, 0.42f, 0.34f, aHot ? 0.95f : 0.86f,
                            1.0f, 0.55f, 0.95f, 0.80f, aHot ? 0.65f : 0.42f);
        } else {
            r.DrawRoundRect(abx, aby, kAutoBtnW, kAutoBtnH, 17.0f,
                            1, 1, 1, aHot ? 0.16f : 0.07f,
                            1, 1, 1, aHot ? 0.16f : 0.07f,
                            1.0f, 1, 1, 1, aHot ? 0.30f : 0.12f);
        }
        const float dx = abx + 21.0f, dy = aby + kAutoBtnH * 0.5f;
        if (autoOn)
            r.DrawRoundRect(dx - 4.5f, dy - 4.5f, 9.0f, 9.0f, 4.5f,
                            0.55f, 1.0f, 0.78f, 1.0f, 0.55f, 1.0f, 0.78f, 1.0f);
        else
            r.DrawRoundRect(dx - 4.5f, dy - 4.5f, 9.0f, 9.0f, 4.5f,
                            1, 1, 1, 0.34f, 1, 1, 1, 0.34f);
        const std::wstring label = autoOn ? Tr(L"自动壁纸：已开启", L"Auto Wallpaper: On") : Tr(L"自动壁纸：已关闭", L"Auto Wallpaper: Off");
        if (TextLayer* t = GetText(r, label, 14, autoOn))
            r.DrawText(*t, abx + 34.0f, aby + (kAutoBtnH - (float)t->h) * 0.5f,
                       aHot ? 1.0f : (autoOn ? 0.98f : 0.76f));
    }

    if (s_page != 0) {
        switch (s_page) {
        case 1: DrawTidyPage(r, L, mx, my); break;
        case 2: DrawPetPage(r, L, mx, my); break;
        case 3: DrawWidgetsPage(r, L, mx, my); break;
        case 4: DrawPausePage(r, L, mx, my); break;
        case 5: DrawToolsPage(r, L, mx, my); break;
        default: break;
        }
        const float hintY = L.py + L.ph - 28.0f;
        if (!s_msg.empty() && GetTickCount() < s_msgUntil)
            TextCenter(r, s_msg, 14, L.px + L.pw * 0.5f, hintY, 0.92f);
        else
            TextAt(r, PageHintText(s_page), 13, L.cx, hintY, 0.55f);
        return;
    }

    if (s_tab == 0) {
        for (int i = 0; i < kDynCount; ++i) {
            if (i >= L.per) break;
            float x = 0, y = 0;
            CardPos(L, i, x, y);
            auto it = s_dynThumb.find(kDyn[i].scene);
            ID3D11ShaderResourceView* srv = (it != s_dynThumb.end()) ? it->second : nullptr;
            const bool cur = (g.sceneIndex == kDyn[i].scene);
            Scene* sc = (kDyn[i].scene >= 0 && kDyn[i].scene < (int)g.scenes.size()) ? g.scenes[kDyn[i].scene] : nullptr;
            const std::wstring nm = sc ? std::wstring(DynName(sc->Name())) : std::wstring(wpgal::DynName(kDyn[i].name));
            DrawCard(r, L, x, y, srv, nm, wpgal::DynName(kDyn[i].name), cur ? Tr(L"使用中", L"In Use") : L"", hover == i, cur);
            if (hover == i) {
                // 悬停：只高亮 + 出现「▶ 预览」按钮，不会自动把面板藏掉
                float pbx = 0, pby = 0, pbw = 0, pbh = 0;
                PreviewBtnRect(L, i, pbx, pby, pbw, pbh);
                const bool pbHot = InRect(mx, my, pbx, pby, pbw, pbh);
                r.DrawRoundRect(pbx, pby, pbw, pbh, 13.0f,
                                0.04f, 0.05f, 0.08f, pbHot ? 0.92f : 0.74f,
                                0.04f, 0.05f, 0.08f, pbHot ? 0.92f : 0.74f,
                                1.0f, 1, 1, 1, pbHot ? 0.60f : 0.26f);
                TextCenterAt(r, Tr(L"▶ 预览", L"▶ Preview"), 13, pbx + pbw * 0.5f, pby + pbh * 0.5f, 0.98f, true);
            }
        }

        // 壁纸密度调节条（放在动态壁纸页底部）
        {
            const float barY = DensityBarY(L);
            TextAt(r, Tr(L"壁纸密度", L"Wallpaper Density"), 13, L.cx, barY + 6.0f, 0.66f);
            float mx1 = 0, my1 = 0, mx2 = 0, my2 = 0, rx = 0, ry = 0;
            DensityMinusRect(L, mx1, my1);
            DensityPlusRect(L, mx2, my2);
            DensityResetRect(L, rx, ry);
            const bool mHot = InRect(mx, my, mx1, my1, kDensBtnW, kDensBtnH);
            const bool pHot = InRect(mx, my, mx2, my2, kDensBtnW, kDensBtnH);
            const bool rHot = InRect(mx, my, rx, ry, kDensResetW, kDensBtnH);
            DrawPillBtn(r, mx1, my1, kDensBtnW, kDensBtnH, L"−", 18, mHot, g.cfg.density > 0.25f);
            const std::wstring dval = std::to_wstring((int)(g.cfg.density * 100.0f + 0.5f)) + L"%";
            TextCenterAt(r, dval, 13, mx1 + kDensBtnW + 22.0f, my1 + kDensBtnH * 0.5f, 0.82f, true);
            DrawPillBtn(r, mx2, my2, kDensBtnW, kDensBtnH, L"+", 18, pHot, g.cfg.density < 2.5f);
            DrawPillBtn(r, rx, ry, kDensResetW, kDensBtnH, Tr(L"复位", L"Reset"), 13, rHot, true);
        }
    } else if (s_tab == 1) {
        const int pages = OnlinePages(L);
        if (s_onlinePage >= pages) s_onlinePage = pages - 1;
        if (s_onlinePage < 0) s_onlinePage = 0;
        if (s_online.empty()) {
            const std::wstring t = onlinephotos::GalleryFetching()
                ? Tr(L"正在从必应获取在线壁纸…", L"Fetching online wallpapers from Bing…")
                : Tr(L"暂未获取到在线壁纸，点击底部「刷新在线列表」重试", L"No online wallpapers yet. Click “Refresh Online List” at the bottom to retry.");
            TextCenterAt(r, t, 17, L.px + L.pw * 0.5f, L.cy + L.ch * 0.5f - 10.0f, 0.72f);
        } else {
            const int start = s_onlinePage * L.per;
            std::wstring curPath;
            if (g.sceneIndex == 3 && g_imageScene && g_imageScene->IsOpen() &&
                onlinephotos::IsOnlinePath(g_imageScene->File()))
                curPath = g_imageScene->File();
            for (int i = 0; i < L.per; ++i) {
                const int idx = start + i;
                if (idx >= (int)s_online.size()) break;
                float x = 0, y = 0;
                CardPos(L, i, x, y);
                const onlinephotos::GalleryItem& e = s_online[(size_t)idx];
                ID3D11ShaderResourceView* srv = e.thumb ? FileTex(onlinephotos::ThumbPathFor(e.file)) : nullptr;
                const std::wstring ph = e.thumb ? Tr(L"加载中…", L"Loading…") : (onlinephotos::GalleryFetching() ? Tr(L"加载中…", L"Loading…") : Tr(L"暂无缩略图", L"No thumbnail"));
                std::wstring badge;
                if (!s_dlFile.empty() && s_dlFile == e.file) badge = Tr(L"下载中…", L"Downloading…");
                else if (e.cached) badge = Tr(L"已下载", L"Downloaded");
                else badge = Tr(L"可下载", L"Download");
                const bool cur = !curPath.empty() && curPath == JoinPath(onlinephotos::GalleryDir(), e.file);
                const std::wstring title = Cut(e.title.empty() ? e.file : e.title, 13);
                DrawCard(r, L, x, y, srv, title, ph, badge, hover == i, cur);
            }
        }

        // 底部翻页 / 刷新
        const float btnY = L.py + L.ph - 58.0f;
        const bool hPrev = InRect(mx, my, L.cx, btnY, 36.0f, 30.0f);
        const bool hNext = InRect(mx, my, L.cx + 116.0f, btnY, 36.0f, 30.0f);
        const bool hRef  = InRect(mx, my, L.cx + 166.0f, btnY, 118.0f, 30.0f);
        DrawPillBtn(r, L.cx, btnY, 36.0f, 30.0f, L"‹", 18, hPrev, s_onlinePage > 0);
        TextCenterAt(r, std::to_wstring(s_onlinePage + 1) + L" / " + std::to_wstring(pages), 14,
                     L.cx + 76.0f, btnY + 15.0f, 0.78f);
        DrawPillBtn(r, L.cx + 116.0f, btnY, 36.0f, 30.0f, L"›", 18, hNext, s_onlinePage + 1 < pages);
        DrawPillBtn(r, L.cx + 166.0f, btnY, 118.0f, 30.0f, Tr(L"刷新在线列表", L"Refresh Online List"), 14, hRef, true);

        std::wstring status;
        if (onlinephotos::GalleryFetching()) {
            int readyThumb = 0;
            for (const auto& e : s_online) if (e.thumb) ++readyThumb;
            if (s_online.empty()) status = Tr(L"正在从必应获取在线壁纸…", L"Fetching online wallpapers from Bing…");
            else status = Tr(L"正在下载缩略图…（", L"Downloading thumbnails… (") + std::to_wstring(readyThumb) + L"/" + std::to_wstring(s_online.size()) + L"）";
        } else if (s_online.empty()) {
            status = onlinephotos::GalleryFailed() ? Tr(L"在线壁纸获取失败，请检查网络后点「刷新在线列表」", L"Failed to fetch online wallpapers. Check your network and click “Refresh Online List”.")
                                                   : Tr(L"正在准备在线壁纸…", L"Preparing online wallpapers…");
        } else {
            status = UiIsEN() ? (L"Bing daily wallpapers · " + std::to_wstring(s_online.size()) + L" total · Click a card to download and set as wallpaper") : (L"必应每日壁纸 · 共 " + std::to_wstring(s_online.size()) + L" 张 · 点击卡片下载并设为壁纸");
        }
        TextAt(r, status, 13, L.cx + 296.0f, btnY + 7.0f, 0.62f);
    } else if (s_tab == 2) {
        // 本地壁纸：本机壁纸 + 唯一的「导入壁纸」卡片（图片 / 视频 / 动态壁纸含交互壁纸）
        const bool imgOpen = g_imageScene && g_imageScene->IsOpen();
        const bool onlineCur = imgOpen && onlinephotos::IsOnlinePath(g_imageScene->File());
        const std::wstring imgPath = LocalImageThumbPath();
        const std::wstring vidPath = LocalVideoThumbPath();

        for (int i = 0; i < LC_COUNT; ++i) {
            if (i >= L.per) break;
            float x = 0, y = 0;
            CardPos(L, i, x, y);
            ID3D11ShaderResourceView* srv = nullptr;
            std::wstring title, ph, badge;
            bool cur = false;
            switch (i) {
            case LC_DESKTOP: {
                const std::wstring p = OsWallpaperPath();
                srv = p.empty() ? nullptr : FileTex(p);
                title = Tr(L"本机壁纸", L"System Wallpaper"); ph = Tr(L"本机壁纸", L"System Wallpaper");
                cur = (g.sceneIndex == 8);
                if (cur) badge = Tr(L"使用中", L"In Use");
                break;
            }
            case LC_IMPORT: {
                title = Tr(L"导入壁纸", L"Import Wallpaper");
                if (g.sceneIndex == 3 && !onlineCur && !imgPath.empty()) {
                    srv = FileTex(imgPath);
                    ph = Tr(L"图片壁纸", L"Image Wallpaper");
                    cur = true;
                } else if (g.sceneIndex == 2 && !vidPath.empty()) {
                    srv = VideoThumbTex(vidPath);
                    ph = Tr(L"视频壁纸", L"Video Wallpaper");
                    cur = true;
                } else if (g.sceneIndex == kInteractiveScene && !g.cfg.interactive.empty()) {
                    ph = Tr(L"交互壁纸（HTML）", L"Interactive Wallpaper (HTML)");
                    cur = true;
                } else {
                    if (!imgPath.empty()) srv = FileTex(imgPath);
                    else if (!vidPath.empty()) srv = VideoThumbTex(vidPath);
                    ph = Tr(L"图片 / 视频 / 动态壁纸", L"Image / Video / Dynamic");
                }
                badge = cur ? Tr(L"使用中", L"In Use") : Tr(L"点击导入", L"Import");
                break;
            }
            default: break;
            }
            DrawCard(r, L, x, y, srv, title, ph, badge, hover == i, cur);
        }
    } else {
        DrawLogoTab(r, L, mx, my);
    }

    // 底部提示 / 状态消息
    const float hintY = L.py + L.ph - 28.0f;
    if (!s_msg.empty() && GetTickCount() < s_msgUntil) {
        TextCenter(r, s_msg, 14, L.px + L.pw * 0.5f, hintY, 0.92f);
    } else if (s_tab == 0) {
        if (hover >= 0 && hover < kDynCount)
            TextAt(r, Tr(L"点击卡片设为壁纸 · 点卡片左上角「▶ 预览」实时看动画 · 不会自动隐藏 · Esc 关闭", L"Click a card to set as wallpaper · Click “▶ Preview” on the card for a live preview · Stays open · Esc to close"), 13, L.cx, hintY, 0.66f);
        else
            TextAt(r, Tr(L"点击卡片设为壁纸 · 悬停卡片可点「▶ 预览」实时看动画 · 点右上角「—」最小化", L"Click a card to set as wallpaper · Hover and click “▶ Preview” to see it live · Click “—” at top-right to minimize"), 13, L.cx, hintY, 0.55f);
    } else if (s_tab == 2) {
        TextAt(r, Tr(L"点击卡片直接切换 · 「导入壁纸」一个入口支持图片 / 视频 / 动态壁纸（含 HTML 交互壁纸） · 再次点击可随时更换", L"Click a card to switch · One “Import Wallpaper” card supports images / videos / dynamic wallpapers (including interactive HTML) · Click again to replace anytime"), 13, L.cx, hintY, 0.55f);
    } else {
        TextAt(r, Tr(L"文字和图片可单独或同时使用，将组合显示在壁纸上 · 修改立即保存生效 · 全部留空则不显示 LOGO", L"Text and image can be used alone or together on the wallpaper · Changes save instantly · Leave both empty to hide the LOGO"), 13, L.cx, hintY, 0.55f);
    }
}

} // namespace wpgal

static void PostDesktopContextMenu(POINT screen);
static bool TidyRealDesktopIcons();
static int  SyncFenceMembershipFromDesktop();
static bool MoveOneIconForTest();
static bool ProbeDesktopListView();
static HWND FindDesktopListView();
static bool LvReadItems(std::vector<std::wstring>& names, std::vector<POINT>* pts);
static LRESULT LvSendTimeout(HWND lv, UINT msg, WPARAM wp, LPARAM lp, DWORD ms);
static bool g_dragTestOnce = wcsstr(GetCommandLineW(), L"--drag-test") != nullptr;
static bool g_lvProbeOnce = wcsstr(GetCommandLineW(), L"--lv-probe") != nullptr;
static bool g_dumpItems = wcsstr(GetCommandLineW(), L"--dump-items") != nullptr;   // 调试：定时把自绘图标布局写进日志
static bool g_tidySilent = false;   // 拖动框过程中实时跟随：不逐次写日志
static bool ExplorerAutoArrangeOn();
static bool ExplorerAutoArrangeBit();
static bool ExplorerAutoArrangeRecovering();
static void GuardExplorerAutoArrange();   // 真桌面守护：拦截用户点 Windows「自动排列图标」
static void MaintainAutoArrangeLayout();  // 真桌面自动排列守护：explorer 从旧 IconLayouts 恢复布局后补摆回来
static void SyncWindowsAutoArrange();     // 自绘桌面：镜像 Windows「自动排列图标」勾选状态

// ---------------------------------------------------------------- 标准 OLE 文件拖放
// 自绘图标拖到资源管理器文件夹 / 其它程序窗口时，必须走 Windows 的 DoDragDrop：
// 目标窗口以原生 IDropTarget 收 CF_HDROP，复制/移动光标、Ctrl/Shift、同名改名、进度和撤销
// 全由系统处理，行为与原桌面一致。原来「识别窗口 + IShellWindows 反查 + SHFileOperation」
// 的手工路径在 Win11 上经常反查不到目录、窗口层级误判，结果是静默吞掉拖拽（日志里
// overOwn=1 consumed=0），用户表现就是「拖到文件夹里没反应」。桌面内部的图标整理仍走原逻辑。
static CLIPFORMAT g_cfOlePreferredEffect = 0;

class WallpaperEnumFmt : public IEnumFORMATETC
{
    ULONG m_ref = 1;
    std::vector<FORMATETC> m_fmt;
    ULONG m_pos = 0;
public:
    explicit WallpaperEnumFmt(const std::vector<FORMATETC>& v) : m_fmt(v) {}
    virtual ~WallpaperEnumFmt() = default;
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IEnumFORMATETC) {
            *ppv = static_cast<IEnumFORMATETC*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement((volatile LONG*)&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement((volatile LONG*)&m_ref);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP Next(ULONG celt, FORMATETC* rgelt, ULONG* got) override {
        ULONG n = 0;
        while (n < celt && m_pos < m_fmt.size()) rgelt[n++] = m_fmt[m_pos++];
        if (got) *got = n;
        return n == celt ? S_OK : S_FALSE;
    }
    STDMETHODIMP Skip(ULONG celt) override {
        m_pos += celt;
        return m_pos <= m_fmt.size() ? S_OK : S_FALSE;
    }
    STDMETHODIMP Reset() override { m_pos = 0; return S_OK; }
    STDMETHODIMP Clone(IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        WallpaperEnumFmt* e = new WallpaperEnumFmt(m_fmt);
        e->m_pos = m_pos;
        *out = e;
        return S_OK;
    }
};

class WallpaperDataObj : public IDataObject
{
    ULONG m_ref = 1;
    std::vector<std::wstring> m_files;
    std::vector<FORMATETC> m_fmt;

    HGLOBAL MakeHDrop() const
    {
        SIZE_T bytes = sizeof(DROPFILES);
        for (const auto& f : m_files) bytes += (f.size() + 1) * sizeof(wchar_t);
        bytes += sizeof(wchar_t);                       // 双 NUL 结尾
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
        if (!h) return nullptr;
        DROPFILES* df = (DROPFILES*)GlobalLock(h);
        df->pFiles = sizeof(DROPFILES);
        df->fWide  = TRUE;
        df->fNC    = FALSE;
        df->pt.x = df->pt.y = 0;
        wchar_t* p = (wchar_t*)((BYTE*)df + df->pFiles);
        for (const auto& f : m_files) {
            memcpy(p, f.c_str(), (f.size() + 1) * sizeof(wchar_t));
            p += f.size() + 1;
        }
        *p = 0;
        GlobalUnlock(h);
        return h;
    }
public:
    virtual ~WallpaperDataObj() = default;
    explicit WallpaperDataObj(const std::vector<std::wstring>& files) : m_files(files)
    {
        // 只提供 CF_HDROP。不要塞 Preferred Dropeffect：源在桌面、目标文件夹可能是
        // 同盘/跨盘，我们无从预知；让目标（资源管理器）按源路径和按键自己决定
        // 复制还是移动，行为才和原生桌面一致（实测强塞 MOVE 会把跨盘拖动也变成移动）。
        FORMATETC f1 = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
        m_fmt.push_back(f1);
    }
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement((volatile LONG*)&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement((volatile LONG*)&m_ref);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP GetData(FORMATETC* pfe, STGMEDIUM* pmed) override {
        if (!pfe || !pmed) return E_POINTER;
        ZeroMemory(pmed, sizeof(*pmed));
        if (pfe->cfFormat == CF_HDROP && (pfe->tymed & TYMED_HGLOBAL)) {
            HGLOBAL h = MakeHDrop();
            if (!h) return E_OUTOFMEMORY;
            pmed->tymed = TYMED_HGLOBAL; pmed->hGlobal = h; pmed->pUnkForRelease = nullptr;
            return S_OK;
        }
        return DV_E_FORMATETC;
    }
    STDMETHODIMP GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    STDMETHODIMP QueryGetData(FORMATETC* pfe) override {
        if (!pfe) return E_POINTER;
        if (!(pfe->tymed & TYMED_HGLOBAL) || pfe->dwAspect != DVASPECT_CONTENT) return DV_E_FORMATETC;
        if (pfe->cfFormat == CF_HDROP) return S_OK;
        return DV_E_FORMATETC;
    }
    STDMETHODIMP GetCanonicalFormatEtc(FORMATETC* in, FORMATETC* out) override {
        if (!in || !out) return E_POINTER;
        *out = *in; out->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    STDMETHODIMP SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    STDMETHODIMP EnumFormatEtc(DWORD dir, IEnumFORMATETC** out) override {
        if (!out) return E_POINTER;
        if (dir != DATADIR_GET) return E_NOTIMPL;
        *out = new WallpaperEnumFmt(m_fmt);
        return S_OK;
    }
    STDMETHODIMP DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    STDMETHODIMP DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    STDMETHODIMP EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }
};

class WallpaperDropSrc : public IDropSource
{
    ULONG m_ref = 1;
public:
    virtual ~WallpaperDropSrc() = default;
    STDMETHODIMP QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return (ULONG)InterlockedIncrement((volatile LONG*)&m_ref); }
    STDMETHODIMP_(ULONG) Release() override {
        ULONG r = (ULONG)InterlockedDecrement((volatile LONG*)&m_ref);
        if (!r) delete this;
        return r;
    }
    STDMETHODIMP QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        if (!(keys & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    STDMETHODIMP GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
};

// 阻塞直到用户松手 / Esc。返回 DoDragDrop 的 HRESULT，eff 为最终效果。
static HRESULT DoOleFileDrag(const std::vector<std::wstring>& files, DWORD* eff)
{
    if (!eff) return E_POINTER;
    *eff = DROPEFFECT_NONE;
    if (files.empty()) return E_INVALIDARG;
    // DoDragDrop 需要 OLE 库初始化（CoInitializeEx 只初始化 COM，不初始化 OLE 拖放服务）。
    HRESULT co = OleInitialize(nullptr);
    WallpaperDataObj* data = new WallpaperDataObj(files);
    WallpaperDropSrc* src  = new WallpaperDropSrc();
    DWORD e = DROPEFFECT_NONE;
    HRESULT hr = DoDragDrop(data, src, DROPEFFECT_COPY | DROPEFFECT_MOVE, &e);
    data->Release();
    src->Release();
    if (co == S_OK) OleUninitialize();
    *eff = e;
    return hr;
}

// 投放方式：和 Windows 原生桌面一致 —— 同盘移动、跨盘复制、按住 Ctrl 复制、按住 Shift 移动
enum DropMode { DROP_AUTO = 0, DROP_COPY = 1, DROP_MOVE = 2 };

// 回收站里的文件：底层路径形如 X:\$RECYCLE.BIN\<SID>\$Rxxxx.ext，同目录 $Ixxxx.ext 记录原路径。
// 从回收站拖到桌面/文件夹时按 Windows 原桌面语义“还原”（恢复原文件名），而不是把 $R 文件硬搬出来。
static std::wstring PathBaseName(const std::wstring& p)
{
    const size_t slash = p.find_last_of(L"\\/");
    return slash == std::wstring::npos ? p : p.substr(slash + 1);
}

static bool IsRecycleItemPath(const std::wstring& p)
{
    std::wstring low = p;
    for (auto& ch : low) if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
    return low.find(L"\\$recycle.bin\\") != std::wstring::npos;
}

static bool RecycleSiblingMeta(const std::wstring& rPath, std::wstring& iPath)
{
    const size_t slash = rPath.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return false;
    const std::wstring base = rPath.substr(slash + 1);
    if (base.size() < 3 || base[0] != L'$' || (base[1] != L'R' && base[1] != L'r')) return false;
    iPath = rPath.substr(0, slash + 1) + L"$I" + base.substr(2);
    return true;
}

static bool ReadRecycleOriginalPath(const std::wstring& rPath, std::wstring& orig)
{
    std::wstring iPath;
    if (!RecycleSiblingMeta(rPath, iPath)) return false;
    HANDLE h = CreateFileW(iPath.c_str(), GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::vector<unsigned char> buf(65536);
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr);
    CloseHandle(h);
    if (!ok || got < 28) return false;
    DWORD chars = 0;
    memcpy(&chars, buf.data() + 24, 4);
    if (chars > 0 && chars <= 32767 && 28u + chars * 2u <= got) {
        std::wstring s((const wchar_t*)(buf.data() + 28), chars);
        const size_t z = s.find(L'\0');
        if (z != std::wstring::npos) s.resize(z);
        if (!s.empty()) { orig = s; return true; }
    }
    // 旧版 XP 布局：没有 4 字节路径长度，24 字节后直接是 UTF-16 原路径
    const size_t avail = (got - 24) / 2;
    if (avail == 0) return false;
    std::wstring s((const wchar_t*)(buf.data() + 24), avail);
    const size_t z = s.find(L'\0');
    if (z != std::wstring::npos) s.resize(z);
    if (s.empty()) return false;
    orig = s;
    return true;
}

static std::wstring UniqueDestPath(const std::wstring& folder, const std::wstring& name)
{
    std::wstring dir = folder;
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    const std::wstring dst = dir + name;
    if (GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES) return dst;
    const size_t dot = name.find_last_of(L'.');
    const std::wstring stem = (dot == std::wstring::npos || dot == 0) ? name : name.substr(0, dot);
    const std::wstring ext  = (dot == std::wstring::npos || dot == 0) ? L"" : name.substr(dot);
    for (int n = 2; n < 10000; ++n) {
        wchar_t suffix[32] = {};
        swprintf(suffix, 32, L" (%d)", n);
        const std::wstring cand = dir + stem + suffix + ext;
        if (GetFileAttributesW(cand.c_str()) == INVALID_FILE_ATTRIBUTES) return cand;
    }
    return dst;
}

static bool RestoreRecyclePathToFolder(const std::wstring& rPath, const std::wstring& folder, bool copyMode)
{
    std::wstring orig;
    ReadRecycleOriginalPath(rPath, orig);
    std::wstring name = PathBaseName(orig);
    if (name.empty()) {
        const std::wstring b = PathBaseName(rPath);
        name = (b.size() > 2 && b[0] == L'$' && (b[1] == L'R' || b[1] == L'r')) ? b.substr(2) : b;
    }
    if (name.empty()) return false;
    const std::wstring dst = UniqueDestPath(folder, name);
    bool ok = false;
    if (copyMode) {
        ok = CopyFileW(rPath.c_str(), dst.c_str(), FALSE) != 0;
    } else {
        ok = MoveFileExW(rPath.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED | MOVEFILE_WRITE_THROUGH) != 0;
        if (!ok) ok = CopyFileW(rPath.c_str(), dst.c_str(), FALSE) != 0 && DeleteFileW(rPath.c_str()) != 0;
    }
    if (ok) {
        std::wstring iPath;
        if (RecycleSiblingMeta(rPath, iPath)) {
            SetFileAttributesW(iPath.c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(iPath.c_str());
        }
        LogA("drop: restored recycle item -> folder");
    } else {
        LogA("drop: restore recycle item FAILED");
    }
    return ok;
}

// 把拖入的文件移动/复制到某个文件夹（可撤销；同名文件自动改名不覆盖）
static void DropFilesToFolder(const std::vector<std::wstring>& files, const std::wstring& folder, int mode = DROP_AUTO)
{
    if (files.empty() || folder.empty()) return;
    wchar_t dstRoot[MAX_PATH] = {};
    GetVolumePathNameW(folder.c_str(), dstRoot, MAX_PATH);
    bool sameDrive = true;
    for (const auto& f : files) {
        wchar_t srcRoot[MAX_PATH] = {};
        GetVolumePathNameW(f.c_str(), srcRoot, MAX_PATH);
        if (_wcsicmp(srcRoot, dstRoot) != 0) sameDrive = false;
    }
    bool copyMode = !sameDrive;
    if (mode == DROP_COPY) copyMode = true;
    else if (mode == DROP_MOVE) copyMode = false;
    else {
        // 松手时的真实按键状态（异步查询，不依赖本线程消息队列，避免拿到过期的键态）
        if (GetAsyncKeyState(VK_CONTROL) & 0x8000) copyMode = true;
        if (GetAsyncKeyState(VK_SHIFT) & 0x8000) copyMode = false;  // Shift 强制移动
    }

    std::vector<std::wstring> normal;
    for (const auto& f : files) {
        if (IsRecycleItemPath(f)) {
            RestoreRecyclePathToFolder(f, folder, copyMode);
            continue;
        }
        normal.push_back(f);
    }
    if (normal.empty()) return;

    std::wstring from;
    for (const auto& f : normal) {
        from += f;
        from.push_back(0);
    }
    from.push_back(0);
    std::wstring to = folder;
    to.push_back(0);
    to.push_back(0);
    SHFILEOPSTRUCTW op = {};
    op.hwnd = g.hwnd;
    op.wFunc = copyMode ? FO_COPY : FO_MOVE;
    op.pFrom = from.c_str();
    op.pTo = to.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT | FOF_RENAMEONCOLLISION;
    SHFileOperationW(&op);
    LogA(copyMode ? "drop: copy files -> folder" : "drop: move files -> folder");
}

// 解析 .lnk 快捷方式的目标程序
static bool ResolveLnkTarget(const std::wstring& lnk, std::wstring& target)
{
    target.clear();
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl)) || !sl) return false;
    bool ok = false;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 4] = {};
            if (SUCCEEDED(sl->GetPath(buf, MAX_PATH * 4, nullptr, 0)) && buf[0]) {
                target = buf;
                ok = true;
            }
        }
        pf->Release();
    }
    sl->Release();
    return ok;
}

// 文件拖到图标上：和 Windows 原版桌面一样，用该图标对应的程序打开被拖入的文件
static bool OpenFilesWithIcon(const std::wstring& iconPath, const std::vector<std::wstring>& files,
                              bool* movedOut = nullptr, int mode = DROP_AUTO)
{
    if (movedOut) *movedOut = false;
    if (iconPath.empty() || files.empty()) return false;
    const DWORD attr = GetFileAttributesW(iconPath.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        DropFilesToFolder(files, iconPath, mode);    // 拖到文件夹图标：同盘移动 / Ctrl 或跨盘复制
        if (movedOut) *movedOut = true;
        return true;
    }
    std::wstring app = iconPath;
    std::wstring ext;
    const size_t dot = iconPath.find_last_of(L'.');
    if (dot != std::wstring::npos && dot + 1 < iconPath.size()) {
        ext = iconPath.substr(dot + 1);
        for (wchar_t& c : ext) c = (wchar_t)towlower(c);
    }
    if (ext == L"lnk") {
        std::wstring tgt;
        if (!ResolveLnkTarget(iconPath, tgt) || tgt.empty()) return false;
        const DWORD ta = GetFileAttributesW(tgt.c_str());
        if (ta != INVALID_FILE_ATTRIBUTES && (ta & FILE_ATTRIBUTE_DIRECTORY)) {
            DropFilesToFolder(files, tgt, mode);   // 文件夹快捷方式：同上
            if (movedOut) *movedOut = true;
            return true;
        }
        app = tgt;
    } else if (ext != L"exe" && ext != L"com" && ext != L"bat" && ext != L"cmd") {
        return false;                          // 拖到普通文件 / 文档图标上不算「用软件打开」
    }
    EnqueueOpenFilesAsync(app, files);         // 后台线程启动，别卡住桌面渲染
    return true;
}

static std::wstring LowerPathKey(std::wstring s)
{
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    while (s.size() > 1 && (s.back() == L'\\' || s.back() == L'/')) s.pop_back();
    return s;
}

// child 是否等于 parent，或位于 parent 目录之内
static bool PathIsSameOrInside(const std::wstring& child, const std::wstring& parent)
{
    const std::wstring c = LowerPathKey(child), p = LowerPathKey(parent);
    if (c.empty() || p.empty()) return false;
    if (c == p) return true;
    return c.size() > p.size() && c.compare(0, p.size(), p) == 0 &&
           (c[p.size()] == L'\\' || c[p.size()] == L'/');
}

// 取窗口所属进程的可执行文件路径（拿不到返回空）
static std::wstring WindowProcessExe(HWND hwnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return std::wstring();
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return std::wstring();
    wchar_t buf[MAX_PATH * 4] = {};
    DWORD len = MAX_PATH * 4;
    std::wstring out;
    if (QueryFullProcessImageNameW(hp, 0, buf, &len)) out = buf;
    CloseHandle(hp);
    return out;
}

// 资源管理器文件夹窗口当前打开的目录（任务栏 / 虚拟文件夹拿不到，返回空）
static std::wstring ExplorerWindowFolder(HWND root)
{
    std::wstring out;
    if (!root) return out;
    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                IID_IShellWindows, (void**)&windows)) || !windows) return out;
    long cnt = 0;
    if (SUCCEEDED(windows->get_Count(&cnt)) && cnt > 0) {
        for (long i = 0; i < cnt && out.empty(); ++i) {
            VARIANT vi; VariantInit(&vi); vi.vt = VT_I4; vi.lVal = i;
            IDispatch* disp = nullptr;
            if (FAILED(windows->Item(vi, &disp)) || !disp) continue;
            IWebBrowser2* wb = nullptr;
            if (SUCCEEDED(disp->QueryInterface(IID_IWebBrowser2, (void**)&wb)) && wb) {
                SHANDLE_PTR hw = 0;
                if (SUCCEEDED(wb->get_HWND(&hw)) && hw) {
                    const HWND h = (HWND)hw;
                    if (h == root || GetAncestor(h, GA_ROOT) == root) {
                        BSTR url = nullptr;
                        if (SUCCEEDED(wb->get_LocationURL(&url)) && url) {
                            wchar_t buf[MAX_PATH * 4] = {};
                            DWORD len = MAX_PATH * 4;
                            if (SUCCEEDED(PathCreateFromUrlW(url, buf, &len, 0)) && buf[0]) out = buf;
                            SysFreeString(url);
                        }
                    }
                }
                wb->Release();
            }
            disp->Release();
        }
    }
    windows->Release();
    return out;
}

// 把拖拽的桌面文件放进目标文件夹（同盘移动 / 跨盘或 Ctrl 复制）；全部被跳过返回 false
static bool DropDraggedFilesInto(const std::vector<std::wstring>& files, const std::wstring& folder, int mode = DROP_AUTO)
{
    if (files.empty() || folder.empty()) return false;
    const DWORD fa = GetFileAttributesW(folder.c_str());
    if (fa == INVALID_FILE_ATTRIBUTES || !(fa & FILE_ATTRIBUTE_DIRECTORY)) return false;
    std::vector<std::wstring> move;
    for (const auto& f : files) {
        if (f.empty()) continue;
        if (PathIsSameOrInside(folder, f)) continue;         // 把文件夹拖进它自己 / 子目录：跳过
        const size_t sl = f.find_last_of(L"\\/");
        const std::wstring parent = (sl == std::wstring::npos) ? std::wstring() : f.substr(0, sl);
        if (LowerPathKey(parent) == LowerPathKey(folder)) continue;   // 已经在这个文件夹里
        move.push_back(f);
    }
    if (move.empty()) return false;
    DropFilesToFolder(move, folder, mode);
    return true;
}

// 拖到别的程序窗口上松手：Explorer 文件夹窗口 = 移进该文件夹；普通软件窗口 = 用该软件打开文件。
// 返回 true 表示已处理（movedIntoFolder 区分是移入文件夹还是交给软件打开）；false 表示这个窗口不认，松手作废。
static bool DropFilesOnExternalWindow(HWND root, HWND at, const std::vector<std::wstring>& files,
                                      bool& movedIntoFolder, int mode = DROP_AUTO)
{
    movedIntoFolder = false;
    if (!root || files.empty()) return false;
    wchar_t cls[64] = {};
    GetClassNameW(root, cls, 63);
    const std::wstring exe = WindowProcessExe(root);
    const wchar_t* base = exe.empty() ? L"" : PathFindFileNameW(exe.c_str());

    // 资源管理器（文件夹窗口 / 桌面 / 任务栏）：只有文件夹窗口能移进去，其余不处理
    const bool isExplorer = _wcsicmp(base, L"explorer.exe") == 0;
    if (isExplorer || !wcscmp(cls, L"CabinetWClass") || !wcscmp(cls, L"ExploreWClass")) {
        const std::wstring folder = ExplorerWindowFolder(root);
        if (folder.empty()) return false;
        if (!DropDraggedFilesInto(files, folder, mode)) return false;
        movedIntoFolder = true;
        {
            char b[512] = {};
            WideCharToMultiByte(CP_UTF8, 0, folder.c_str(), -1, b, sizeof(b), nullptr, nullptr);
            char lb[640];
            snprintf(lb, sizeof(lb), "drop -> %s explorer folder: %s", mode == DROP_COPY ? "copy into" : "move into", b);
            LogA(lb);
        }
        return true;
    }
    if (exe.empty() || _wcsicmp(base, L"ApplicationFrameHost.exe") == 0 || _wcsicmp(base, L"ShellExperienceHost.exe") == 0) {
        return false;     // 拿不到进程 / UWP 外壳窗口：没法「用这个软件打开」
    }
    {
        char b[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, base, -1, b, sizeof(b), nullptr, nullptr);
        char lb[640];
        snprintf(lb, sizeof(lb), "drop -> open with app: %s (files=%d)", b, (int)files.size());
        LogA(lb);
    }
    EnqueueOpenFilesAsync(exe, files);
    return true;
}

// Windows 原生右键「新建 → 文本文档」依赖 .txt\ShellNew。
// 有些系统（本机就是）这条注册表丢了/被优化软件删了，新建就会弹
// 「无法创建文件 '新建 文本文档.txt' 文件系统错误 (16389)」且之后一直失败。
// 启动时若缺失就在 HKCU 下补一个 NullFile（只补缺的，不动已有配置）。
static void RepairTxtShellNew()
{
    if (RegGetValueW(HKEY_CLASSES_ROOT, L".txt\\ShellNew", L"NullFile", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
        return;
    if (RegGetValueW(HKEY_CLASSES_ROOT, L".txt\\ShellNew", L"FileName", RRF_RT_ANY, nullptr, nullptr, nullptr) == ERROR_SUCCESS)
        return;
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\.txt\\ShellNew", 0, nullptr, 0,
                        KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS && k) {
        const wchar_t empty[] = L"";
        RegSetValueExW(k, L"NullFile", 0, REG_SZ, (const BYTE*)empty, sizeof(empty));
        RegCloseKey(k);
        LogA("shellnew: repaired .txt NullFile (new text document)");
    }
}

// 桌面右键菜单里不再提供「新建 3A 桌面格子」（只保留托盘右键 / 格子右键入口）；
// 旧版本往注册表挂过 Directory\Background\shell\3ANewFence，启动时清掉，菜单立刻恢复成系统原样。
static void RemoveDesktopNewFenceVerb()
{
    static const wchar_t* kKeys[] = {
        L"Software\\Classes\\Directory\\Background\\shell\\3ANewFence",
        L"Software\\Classes\\DesktopBackground\\shell\\3ANewFence",
    };
    for (const wchar_t* k : kKeys) {
        if (RegDeleteTreeW(HKEY_CURRENT_USER, k) == ERROR_SUCCESS)
            LogA("shell: removed desktop right-click 'new fence' verb");
    }
}

static void ApplyDesktopIconsHidden(bool hide);

// 回收站图标右键「清空回收站」（icons.cpp 的 --icon-menu 子进程不再走 shell 自己的清空命令，
// 而是 PostMessage(WM_APP+85) 回到这里）：确认 → SHEmptyRecycleBinW → 立即重扫桌面 → 回收站图标从「满」同步成「空」。
static void EmptyRecycleBinFromDesktop(bool confirmOnly)
{
    LogA("empty recycle bin: request received");
    SHQUERYRBINFO rbi = {};
    rbi.cbSize = sizeof(rbi);
    const bool q = SUCCEEDED(SHQueryRecycleBinW(nullptr, &rbi));
    if (q && rbi.i64NumItems <= 0) {
        LogA("empty recycle bin: already empty");
        return;
    }
    wchar_t msg[200];
    if (q && rbi.i64NumItems > 0)
        if (UiIsEN()) swprintf(msg, 200, L"Permanently delete all %lld items in the Recycle Bin?", (long long)rbi.i64NumItems); else swprintf(msg, 200, L"确定要永久删除回收站中的全部 %lld 个项目吗？", (long long)rbi.i64NumItems);
    else
        lstrcpyW(msg, Tr(L"确定要永久删除回收站中的全部项目吗？", L"Permanently delete all items in the Recycle Bin?"));
    if (MessageBoxW(g.trayHost ? g.trayHost : nullptr, msg, Tr(L"清空回收站", L"Empty Recycle Bin"),
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
        LogA("empty recycle bin: cancelled by user");
        return;
    }
    if (confirmOnly) {   // 排查用：只验证确认框链路，不清空
        LogA("empty recycle bin: confirmOnly -> skip SHEmptyRecycleBinW");
        return;
    }
    const HRESULT hr = SHEmptyRecycleBinW(nullptr, nullptr, SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
    if (FAILED(hr)) {
        char b[96];
        sprintf(b, "empty recycle bin: SHEmptyRecycleBinW failed hr=0x%08lX", (unsigned long)hr);
        LogA(b);
        return;
    }
    LogA("empty recycle bin: ok -> sync recycle bin icon");
    // 注意别用 g.icons.Refresh()：它会强制整桌重排 + 写回 icons.ini。
    // 这里只作废回收站空/满缓存，然后 SyncCheck：签名一变（满→空）就自动 RefreshBegin 重建回收站图标，
    // 位置和栅栏归属保持不动（和用户手动删文件后图标自动刷新的路径一致）。
    DesktopIcons_InvalidateRecycleBinCache();
    g.icons.SyncCheck();
}

static LRESULT CALLBACK TrayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp){
    switch (msg) {
    case WM_TRAYICON:
        if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU ||
            LOWORD(lp) == WM_LBUTTONUP) {
            ShowTrayMenu();
        }
        return 0;
    case WM_APP + 78:          // 壁纸菜单（顶部菜单栏）选中项，由菜单线程投递回来
        HandleWallpaperMenuCommand((int)wp);
        return 0;
    case WM_APP + 79:          // 整理框右键菜单选中项（wp=命令, lp=框序号），由菜单线程投递回来
        HandleFenceMenuCommand((int)lp, (int)wp);
        return 0;
    case WM_APP + 82:          // 后台线程读到系统桌面排序方式
        if ((int)wp >= 0) g.icons.SetExplorerSort((int)wp, lp != 0);
        return 0;
    case WM_APP + 83:          // 自动升级：后台检测到新版本 → 桌面上浮出更新提示
        {
            UpdateToastMsg* m = (UpdateToastMsg*)lp;
            if (m) { ShowUpdateToast(m->title, m->skipKey); delete m; }
        }
        return 0;
    case WM_APP + 84:          // 图标右键菜单「重命名」（shell 菜单线程投递）→ 自绘内联重命名框
        {
            const int ri = (int)wp;
            if (!g.icons.NativeDesktop() && ri >= 0 && ri < g.icons.Count()) {
                g.icons.SelectOnly(ri);
                g.icons.SetKeyboardFocus(ri);
                g.icons.SetNavAnchor(ri);
                RenameSelectedDesktopIcon(ri);
            }
        }
        return 0;
    case WM_APP + 85:          // 图标右键菜单「清空回收站」（shell 菜单子进程投递）→ 主进程确认 + 清空 + 同步回收站图标
        EmptyRecycleBinFromDesktop(wp != 0);
        return 0;
    case WM_APP + 81:          // 资源管理器桌面右键「新建 3A 桌面格子」/ --new-fence
        {
            POINT cp = {};
            GetCursorPos(&cp);
            g.icons.AddFenceAt((float)cp.x, (float)cp.y);
        }
        return 0;
    case WM_APP + 80:          // 桌面空白处右键菜单选中项
        switch ((int)wp) {
        case DM_NEW_FOLDER: g.icons.NewDesktopItem(0); break;
        case DM_NEW_TXT:    g.icons.NewDesktopItem(1); break;
        case DM_TIDY:       g.icons.Organize(); break;
        case DM_RESCAN:     g.icons.Refresh(g.renderer.Device(), g.width, g.height); break;
        case DM_NATIVE:     { POINT cp = {}; GetCursorPos(&cp); PostDesktopContextMenu(cp); } break;
        case DM_PORTAL:     AddPortalByPicker((float)g.mousePos.x, (float)g.mousePos.y, -1); break;
        case DM_RULE:       AddRuleByDialog(g.trayHost, Tr(L"新格子", L"New Group")); break;
        case DM_RULE_MGR:   ManageRulesDialog(g.trayHost); break;
        default: break;
        }
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_OCEAN:        ApplyScene(0); UpdateTrayTip(); break;
        case IDM_WP_OCEAN:     if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); ApplyScene(0); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_NEBULA:    ApplyScene(1); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_AURORA:    ApplyScene(4); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_SAKURA:    ApplyScene(5); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_CYBER:     ApplyScene(6); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_FOREST:    ApplyScene(7); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_SPACE:     ApplyScene(9); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_WOLF:      ApplyScene(10); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_DESKTOP:   ApplyScene(8); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_AUTO:      if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); ToggleAutoWallpaper(); break;
        case IDM_FEAT_WALLPAPER: FeatureWallpaperSet(!g.cfg.featWallpaper); break;
        case IDM_FEAT_TRANSFER:  FeatureTransferSet(!g.cfg.featTransfer); break;
        case IDM_FEAT_TIDY:      FeatureTidySet(!g.cfg.featTidy); break;
        case IDM_FEAT_PET:       FeaturePetSet(!g.cfg.featPet); break;
        case IDM_FEAT_WIDGETS:   FeatureWidgetsSet(!g.cfg.featWidgets); break;
        case IDM_FEAT_NAV:       FeatureNavSet(!g.cfg.featNav); break;
        case IDM_WP_GALLERY:   if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); wpgal::Open(); break;
        case IDM_TRANSFER:     if (!g.cfg.featTransfer) FeatureTransferSet(true); OpenTransferPanel(); break;
        case IDM_TIDY_PANEL:    if (!g.cfg.featTidy) FeatureTidySet(true); wpgal::OpenFeature(1); break;
        case IDM_PET_PANEL:     if (!g.cfg.featPet) FeaturePetSet(true); wpgal::OpenFeature(2); break;
        case IDM_WIDGETS_PANEL: if (!g.cfg.featWidgets) FeatureWidgetsSet(true); wpgal::OpenFeature(3); break;
        case IDM_TOOLS_PANEL:   wpgal::OpenFeature(5); break;
        case IDM_PAUSE_PANEL:   if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); wpgal::OpenFeature(4); break;
        case IDM_DENS_UP:      SetDensity(g.cfg.density + 0.15f); break;
        case IDM_DENS_DOWN:    SetDensity(g.cfg.density - 0.15f); break;
        case IDM_DENS_RESET:   SetDensity(1.0f); break;
        case IDM_PAUSE:        if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); g.paused = !g.paused; break;
        case IDM_TIDY:         g.icons.Organize(); g.icons.ReflowLoose(); g.icons.SaveMap(); TidyRealDesktopIcons(); break;
        case IDM_NEW_FENCE:    g.icons.AddFenceAt((float)(g.mousePos.x + 40), (float)(g.mousePos.y + 40)); break;
        case IDM_PORTAL:       AddPortalByPicker((float)(g.mousePos.x + 60), (float)(g.mousePos.y + 60), -1); break;
        case IDM_RULE:         AddRuleByDialog(g.trayHost, std::wstring()); break;
        case IDM_RULE_MGR:     ManageRulesDialog(g.trayHost); break;
        case IDM_HIDE_ICONS:   ApplyDesktopIconsHidden(!g.icons.IconsHidden()); break;
        case IDM_RESCAN:       g.icons.Refresh(g.renderer.Device(), g.width, g.height); if (g.cfg.nativeDesk) TidyRealDesktopIcons(); break;
        case IDM_RESET_LAYOUT: g.icons.ResetLayout(); break;
        case IDM_AUTOLOOSE:    g.icons.SetAutoLoose(!g.icons.AutoLoose()); break;
        case IDM_MODE_WIN:     ApplyDesktopPreset(false); break;
        case IDM_MODE_MAC:     ApplyDesktopPreset(true); break;
        case IDM_STYLE_WIN:    g.icons.SetStyle(0); if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad(); if (g.cfg.featWidgets) widgets::SetDesktopMode(false); break;
        case IDM_STYLE_MAC:    g.icons.SetStyle(1); if (g.cfg.featWidgets) widgets::SetDesktopMode(true); break;
        case IDM_DOCK:         g.icons.SetDockOn(!g.icons.DockOn()); break;
        case IDM_DOCK_RESET:   g.icons.ResetDock(); break;
        case IDM_LAUNCHPAD:    if (g.icons.Style() != 0) {
                                   if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
                                   else g.icons.OpenLaunchpad();
                               }
                               break;
        case IDM_MACBAR:       macbar::SetVisible(!macbar::Visible());
                               g.icons.Relayout();          // 工作区已随菜单栏开合改变，重排图标
                               SyncTrayIconWithMacBar();    // 右上角有图标了，右下角就不再重复
                               break;
        case IDM_MACBAR_TRAY:  macbar::SetTrayIconsOn(!macbar::TrayIconsOn()); break;
        // Windows 任务栏：勾上就保留（不让程序藏它），取消就换成 macOS 那种「彻底不显示」
        case IDM_TASKBAR_KEEP: if (macbar::Visible()) macbar::SetTaskbarAutoHide(!macbar::HideTaskbarOn()); break;
        case IDM_SEARCH:       dwsearch::OpenWindow(g.inst, nullptr); break;
        case IDM_SEARCHBOX:    g.icons.SetSearchBoxOn(!g.icons.SearchBoxOn()); break;
        case IDM_SEARCHBOX_RESET: g.icons.ResetSearchBoxPos(); break;
        case IDM_SEARCHBOX_BIGGER:  g.icons.NudgeSearchBoxSize(32.0f, 4.0f); break;
        case IDM_SEARCHBOX_SMALLER: g.icons.NudgeSearchBoxSize(-32.0f, -4.0f); break;
        case IDM_PET_START:    StartDesktopPet(); break;
        case IDM_PET_EXIT:     StopDesktopPet(); break;
        case IDM_PET_SKIN_CAT:
        case IDM_PET_SKIN_WHALE: {
            const int want = (LOWORD(wp) == IDM_PET_SKIN_WHALE) ? 1 : 0;
            if (!g.cfg.featPet) FeaturePetSet(true);
            pet::SetSkin(want);
            if (!pet::IsRunning()) StartDesktopPet();
            break;
        }
        case IDM_WIDGET_WEATHER:  if (g.cfg.featWidgets) widgets::Toggle(widgets::kWeather); break;
        case IDM_WIDGET_CALENDAR: if (g.cfg.featWidgets) widgets::Toggle(widgets::kCalendar); break;
        case IDM_WIDGET_CALC:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kCalculator); break;
        case IDM_WIDGET_NOTE:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kNote); break;
        case IDM_WIDGET_NEWNOTE:  if (g.cfg.featWidgets) widgets::AddNote(); break;
        case IDM_WIDGET_COUNTDOWN: if (g.cfg.featWidgets) widgets::Toggle(widgets::kCountdown); break;
        case IDM_WIDGET_NAV:       if (g.cfg.featWidgets) widgets::Toggle(widgets::kNav); break;
        case IDM_WIDGET_TRANSLATE: if (g.cfg.featWidgets) widgets::Toggle(widgets::kTranslate); break;
        case IDM_WIDGET_CHECKLIST: if (g.cfg.featWidgets) widgets::Toggle(widgets::kChecklist); break;
        case IDM_WIDGET_STATUS:   if (g.cfg.featWidgets) widgets::Toggle(widgets::kStatus); break;
        case IDM_WIDGET_ANNI:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kAnni); break;
        case IDM_WIDGET_FESTIVAL: if (g.cfg.featWidgets) widgets::Toggle(widgets::kFestival); break;
        case IDM_WIDGET_STOCK:    if (g.cfg.featWidgets) widgets::Toggle(widgets::kStock); break;
        case IDM_WIDGET_FOREX:    if (g.cfg.featWidgets) widgets::Toggle(widgets::kForex); break;
        case IDM_WIDGET_HABIT:    if (g.cfg.featWidgets) widgets::Toggle(widgets::kHabit); break;
        case IDM_WIDGET_MUYU:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kMuyu); break;
        case IDM_WIDGET_BOOK:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kBook); break;
        case IDM_WIDGET_POMO:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kPomo); break;
        case IDM_WIDGET_MUSIC:    if (g.cfg.featWidgets) widgets::Toggle(widgets::kMusic); break;
        case IDM_WIDGET_SHOT:     if (g.cfg.featWidgets) widgets::Toggle(widgets::kShot); break;
        case IDM_TOOL_NEWNOTE:  if (!g.cfg.featWidgets) FeatureWidgetsSet(true); widgets::AddNote(); break;
        case IDM_TOOL_SHOT:     if (!g.cfg.featWidgets) FeatureWidgetsSet(true); widgets::Toggle(widgets::kShot); break;
        case IDM_TOOL_RECORDER: components::OpenScreenRecorder(g.trayHost, Utf8ToWide(g.cfg.shotDir)); break;
        case IDM_TOOL_UNINSTALL:
            if (!components::LaunchToolProcess(L"uninstaller")) components::OpenUninstaller(g.trayHost);
            break;
        case IDM_TOOL_DRIVER:
            if (!components::LaunchToolProcess(L"driver")) components::OpenDriverInstaller(g.trayHost);
            break;
        case IDM_TOOL_SHUTDOWN:
            if (!components::LaunchToolProcess(L"shutdown")) components::OpenShutdownScheduler(g.trayHost);
            break;
        case IDM_TOOL_VAULT:
            if (!components::LaunchToolProcess(L"vault")) vault::Open(g.trayHost);
            break;
        case IDM_TOOL_CAST:
            components::LaunchToolProcess(L"cast");
            break;
        case IDM_RECORDER:
            // 屏幕录像（可选组件）：已下载直接启动；首次使用弹确认后下载进度窗，下载完自动打开
            if (g.cfg.featWidgets)
                components::OpenScreenRecorder(g.trayHost, Utf8ToWide(g.cfg.shotDir));
            break;
        case IDM_NAV:             nav::Toggle(); break;
        case IDM_WP_VIDEO:
            if (!g.cfg.featWallpaper) FeatureWallpaperSet(true);
            if (g_videoScene) {
                if (g.sceneIndex == 2 && g_videoScene->IsOpen()) break;
                if (g.cfg.video.empty()) { ChooseVideoAndApply(); break; }
                if (!g_videoScene->IsOpen() && !g_videoScene->Open(Utf8ToWide(g.cfg.video))) {
                    ChooseVideoAndApply();
                    break;
                }
                ApplyVideoScene();
            }
            break;
        case IDM_PICK_VIDEO:   if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); ChooseVideoAndApply(); break;
        case IDM_WP_IMAGE:
            if (!g.cfg.featWallpaper) FeatureWallpaperSet(true);
            if (g_imageScene) {
                if (g.sceneIndex == 3 && g_imageScene->IsOpen()) break;
                if (g_imageScene->IsOpen() && onlinephotos::IsOnlinePath(g_imageScene->File())) {
                    ApplyImageScene();
                    break;
                }
                if (g.cfg.image.empty()) { ChooseImageAndApply(); break; }
                if (!g_imageScene->IsOpen() && !g_imageScene->Open(g.renderer, Utf8ToWide(g.cfg.image))) {
                    ChooseImageAndApply();
                    break;
                }
                ApplyImageScene();
            }
            break;
        case IDM_PICK_IMAGE:   if (!g.cfg.featWallpaper) FeatureWallpaperSet(true); ChooseImageAndApply(); break;
        case IDM_AUTOSTART:    SetAutoStart(!IsAutoStartEnabled()); break;
        case IDM_HELP:         ShowHelpBox(); break;
        case IDM_LANG_ZH:      SetUiLanguage(0); break;
        case IDM_LANG_EN:      SetUiLanguage(1); break;
        case IDM_ABOUT:        ShowAboutWindow(); break;
        case IDM_EXIT:         g.running = false; break;
        default:
            // 托盘菜单里「壁纸」子菜单复用顶部菜单栏的 WP_* 命令
            if (LOWORD(wp) >= 3001 && LOWORD(wp) <= 3020) HandleWallpaperMenuCommand(LOWORD(wp));
            break;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool InitTray(HINSTANCE inst)
{
    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.lpfnWndProc   = TrayWndProc;
    wc.hInstance     = inst;
    wc.lpszClassName = kTrayClass;
    RegisterClassExW(&wc);

    g.trayHost = CreateWindowExW(0, kTrayClass, L"", WS_POPUP, 0, 0, 0, 0,
                                 nullptr, nullptr, inst, nullptr);
    if (!g.trayHost) return false;

    // 优先用嵌入的 32px 高清图标（与 exe / 桌面图标一致），失败再回退到代码绘制版
    g.trayIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   32, 32, LR_DEFAULTCOLOR);
    if (!g.trayIcon) g.trayIcon = CreateFishIcon(32);

    NOTIFYICONDATAW nid = {};
    nid.cbSize           = sizeof(nid);
    nid.hWnd             = g.trayHost;
    nid.uID              = kTrayId;
    nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    nid.uCallbackMessage = WM_TRAYICON;
    nid.hIcon            = g.trayIcon;
    wcscpy(nid.szTip, Tr(L"3A动态桌面", L"3A Dynamic Desktop"));
    if (!Shell_NotifyIconW(NIM_ADD, &nid)) return false;

    UpdateTrayTip();
    return true;
}

static void ShutdownTray()
{
    if (g.trayHost) {
        NOTIFYICONDATAW nid = {};
        nid.cbSize = sizeof(nid);
        nid.hWnd   = g.trayHost;
        nid.uID    = kTrayId;
        Shell_NotifyIconW(NIM_DELETE, &nid);
    }
    if (g.trayIcon) { DestroyIcon(g.trayIcon); g.trayIcon = nullptr; }
    if (g.trayHost) { DestroyWindow(g.trayHost); g.trayHost = nullptr; }
}

// ---------------------------------------------------------------- 主循环

// 指定屏幕坐标处的顶层窗口是否属于「壁纸 / 桌面 / 我们的桌面层」
static bool PointOnDesktopSurface(POINT p)
{
    HWND h = WindowFromPoint(p);
    if (!h) return true;
    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) root = h;
    if (root == g.hwnd) return true;
    wchar_t cls[64] = {};
    GetClassNameW(root, cls, 64);
    // 只认顶层窗口类名：桌面壳（Progman / WorkerW 等）、我们的 Chrome 层；以及极少数把
    // DynamicWallpaperWnd 作为子窗口嵌入的系统（保持原兼容）。绝不能用子窗口类名
    // （SHELLDLL_DefView / SysListView32 / DirectUIHWND）——资源管理器的文件夹视图里也有同名子窗口。
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"SHELLDLL_DefView") || !wcscmp(cls, L"SysListView32") ||
        !wcscmp(cls, L"DynamicWallpaperWnd") || !wcscmp(cls, L"WallMotionChrome"))
        return true;
    return false;
}

// macOS 桌面 Dock 兜底：万一系统任务栏短暂闪出来盖在 Dock 上，点到 Dock 区域仍按 Dock 处理
static bool PointOnDesktopOrTaskbar(POINT p)
{
    if (PointOnDesktopSurface(p)) return true;
    HWND h = WindowFromPoint(p);
    if (!h) return false;
    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) root = h;
    wchar_t cls[64] = {};
    GetClassNameW(root, cls, 64);
    return !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd");
}

// 光标是否真的落在壁纸/桌面上（被其它窗口挡住时不响应，避免误触发图标/格子菜单）
static bool CursorOverWallpaper(App& a)
{
    (void)a;
    POINT p = {};
    GetCursorPos(&p);
    return PointOnDesktopSurface(p);
}

// Chrome 层（独立透明合成层）只在「桌面分层」模式才需要：那是唯一会在它上面画启动台整屏面板、
// 并靠窗口区域接管栅栏标题/搜索框点击的模式。自绘覆盖层模式全部由壁纸窗口自己画、自己收消息，
// Chrome 层必须隐藏（它是一张 1920x1080 的顶层窗口，显示着就会参与命中测试，把任务栏点击吃掉）。
static bool TidyOnChromeOverlay()
{
    return !g.cfg.featWallpaper && g.cfg.featTidy && !g.icons.NativeDesktop() && chrome::Hwnd() != nullptr;
}

// 关闭壁纸后桌面整理画在 Chrome 透明层上，它必须始终高于 explorer 桌面壳；
// 点桌面 / Win+D / explorer 刷新可能把桌面壳抬到最前，这里检测到被压住就重新插回。
static bool ChromeUnderDesktopShell()
{
    HWND ch = chrome::Hwnd();
    if (!ch || !IsWindowVisible(ch)) return false;
    for (HWND w = GetWindow(ch, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w)) continue;
        if (IsShellDesktopWindow(w)) return true;
    }
    return false;
}

static void SyncChromeLayer()
{
    if (!chrome::Hwnd()) return;
    const bool want = (g.icons.NativeDesktop() && g.cfg.featTidy) || TidyOnChromeOverlay() ||
                      webwall::IsActive() || chrome::TestBadge() || wpgal::IsOpen() ||
                      g.icons.LaunchpadOpen();
    if (chrome::Visible() == want) return;
    chrome::SetVisible(want);
    if (want) MarkNotFullscreenApp(chrome::Hwnd());
    LogA(want ? "chrome layer: shown (native desktop mode)"
              : "chrome layer: hidden (overlay desktop mode)");
}

// 每帧刷新 Chrome 层热区：落在这些矩形里的点击归我们，其余原样穿透给真桌面。
// 桌面分层模式下这一条很关键——不然拖栅栏标题会同时在桌面上拖出选择框、右键会弹两份菜单。
// 光标是否落在「整理框内的空白（非真图标）」上：由主循环每帧算好，低级鼠标钩子只读它。
// 真桌面分层下这块的右键会被 explorer 弹系统桌面菜单，而我们要弹自己的格子菜单——两份叠加。
// 钩子据此吞掉这次右键（不让 explorer 收到），主循环再弹唯一的一份格子菜单。
static volatile LONG g_rmbEatByFence = 0;
// 钩子吞掉右键后，由它自己记录一次「格子空白处右键」事件，主循环据此弹唯一的一份格子菜单
// （不再依赖 GetAsyncKeyState 轮询：事件被钩子拦截后异步按键状态可能读不到，表现为右键无反应）。
static volatile LONG g_rmbFenceClick = 0;
static volatile LONG g_rmbFenceX = 0, g_rmbFenceY = 0;

static void UpdateChromeHotRects()
{
    if (!chrome::Hwnd()) return;
    // 关闭动态壁纸后 Chrome 透明层接管整个桌面（整理框/图标都画在它上面），资源管理器把文件拖到桌面时
    // 落点就是这层：必须让这层接收文件拖放并转交 HandleExternalDrop，否则松手会被当成无效落点。
    // 只有 Chrome 层代表桌面本身时开启；壁纸选择面板 / 启动台 / 交互壁纸等叠层状态不误收拖放。
    chrome::SetDropAccept(!g.cfg.featWallpaper && g.cfg.featTidy && !webwall::IsActive() &&
                          !wpgal::IsPanelActive() && !g.icons.LaunchpadOpen());
    chrome::ClearHotRects();
    // 弹窗展开时：只有弹窗矩形接管鼠标（可拖动/缩放，像普通窗口一样），其余区域完全穿透。
    // 例外：关闭动态壁纸后的 Chrome 桌面层（桌面整理/图标全画在 Chrome 层上），弹窗打开时若只给弹窗热区，
    // Chrome 窗口区域会被裁得只剩弹窗，桌面整理和图标直接消失；这种情况继续走下面的整屏热区分支。
    if (wpgal::IsPanelActive()) {
        RECT pr = {};
        if (wpgal::PanelRect(pr)) {
            if (pr.left < 0) pr.left = 0;
            if (pr.top < 0) pr.top = 0;
            if (pr.right > g.width) pr.right = g.width;
            if (pr.bottom > g.height) pr.bottom = g.height;
            const bool fullScreenPreview = (pr.left == 0 && pr.top == 0 && pr.right == g.width && pr.bottom == g.height);
            const bool chromeDrawsDesktop =
                TidyOnChromeOverlay() ||
                (!g.cfg.featWallpaper && g.cfg.featTidy && g.icons.NativeDesktop() && !g.icons.IconsHidden());
            if (!chromeDrawsDesktop || fullScreenPreview) {
                chrome::SetHotRect(pr, true);
                chrome::CommitHotRects();
                return;
            }
        }
    }
    // 交互壁纸：WebView2 铺在桌面层，图标/Dock/搜索框/整理框画在 Chrome 透明层上，
// 整屏由 Chrome 层接管点击，主循环再把空白区域的鼠标转发给网页。
    if (webwall::IsActive()) {
        RECT full = { 0, 0, g.width, g.height };
        chrome::SetHotRect(full, true);
        EnumWindows([](HWND h, LPARAM) -> BOOL {
            if (!IsWindowVisible(h)) return TRUE;
            wchar_t cls[64] = {};
            if (!GetClassNameW(h, cls, 64)) return TRUE;
            if (wcscmp(cls, L"WmDesktopWidget") && wcscmp(cls, L"WmDesktopNav") &&
                wcscmp(cls, L"WmNoteEditHost"))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != GetCurrentProcessId()) return TRUE;
            RECT r = {};
            if (!GetWindowRect(h, &r)) return TRUE;
            if (r.left < 0) r.left = 0;
            if (r.top < 0) r.top = 0;
            if (r.right > g.width) r.right = g.width;
            if (r.bottom > g.height) r.bottom = g.height;
            chrome::SetHotExcludeRect(r);
            return TRUE;
        }, 0);
        chrome::CommitHotRects();
        InterlockedExchange(&g_rmbEatByFence, 0);
        return;
    }
    // 桌面整理已关闭（或壁纸已关闭）：不拦截任何桌面点击，全部交给 explorer 原生桌面。
    // 例外：Chrome 层弹窗（小组件面板 / 电脑工具等）最小化成浮条时，浮条自身仍要能点开。
    if (!g.cfg.featTidy) {
        if (wpgal::IsMinimized()) {
            RECT pr = {};
            if (wpgal::PanelRect(pr)) {
                if (pr.left < 0) pr.left = 0;
                if (pr.top < 0) pr.top = 0;
                if (pr.right > g.width) pr.right = g.width;
                if (pr.bottom > g.height) pr.bottom = g.height;
                chrome::SetHotRect(pr, true);
            }
            float cx = 0, cy = 0, cw = 0, ch = 0;
            if (wpgal::ChipBounds(cx, cy, cw, ch)) {
                RECT chip = { (LONG)cx, (LONG)cy, (LONG)(cx + cw), (LONG)(cy + ch) };
                chrome::SetHotRect(chip, true);
            }
        }
        chrome::CommitHotRects();
        InterlockedExchange(&g_rmbEatByFence, 0);
        return;
    }
    // 关闭动态壁纸后的自绘桌面（RDI 覆盖模式）：系统壁纸透出，我们的图标/栅栏/Dock 全部画在
    // Chrome 透明层上，因此整屏桌面区域都由 Chrome 层接管，点击再交给主循环按自绘桌面处理。
    if (TidyOnChromeOverlay()) {
        RECT full = { 0, 0, g.width, g.height };
        chrome::SetHotRect(full, true);
        // Chrome 是全屏透明层，会把上面的小组件/便签/网址导航的点击全部吃掉：
        // 把这些可见的桌面层窗口从热区里挖掉，让鼠标/键盘正常落到它们自己的窗口上。
        EnumWindows([](HWND h, LPARAM) -> BOOL {
            if (!IsWindowVisible(h)) return TRUE;
            wchar_t cls[64] = {};
            if (!GetClassNameW(h, cls, 64)) return TRUE;
            if (wcscmp(cls, L"WmDesktopWidget") && wcscmp(cls, L"WmDesktopNav") &&
                wcscmp(cls, L"WmNoteEditHost"))
                return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != GetCurrentProcessId()) return TRUE;
            RECT r = {};
            if (!GetWindowRect(h, &r)) return TRUE;
            if (r.left < 0) r.left = 0;
            if (r.top < 0) r.top = 0;
            if (r.right > g.width) r.right = g.width;
            if (r.bottom > g.height) r.bottom = g.height;
            chrome::SetHotExcludeRect(r);
            return TRUE;
        }, 0);
        chrome::CommitHotRects();
        InterlockedExchange(&g_rmbEatByFence, 0);
        return;
    }
    if (g.cfg.nativeDesk && g.icons.Style() == 0) {
    // 图标隐藏期间框也不可见：别再把框标题/缩放角设成热区，否则恢复显示时会被误拦
    if (!g.icons.IconsHidden()) {
    for (int i = 0; i < g.icons.FenceCount(); ++i) {
        RECT r = {};
        g.icons.FenceTitleRect(i, r);
        if (!IsRectEmpty(&r) && r.right > r.left && r.bottom > r.top) chrome::SetHotRect(r, true);
        // 右下角缩放把手：单独给一块热区，否则真桌面会把拖动吃掉
        if (!g.icons.FenceCollapsed(i)) {
            RECT f = {};
            g.icons.FenceRect(i, f);
            RECT h = { f.right - 18, f.bottom - 18, f.right, f.bottom };
            if (h.right > h.left && h.bottom > h.top) chrome::SetHotRect(h, true);
            // 文件夹抽屉（映射真实文件夹的格子）：内容由本程序绘制并交互（拖入文件/双击打开/右键菜单），
            // 整块内容区都要设为热区，否则点击会穿透到真桌面被 explorer 吃掉。
            if (g.icons.FenceIsPortal(i)) {
                RECT body = { f.left, f.top, f.right, f.bottom };
                chrome::SetHotRect(body, true);
            }
        }
    }
    }
    // 搜索框胶囊：也给它热区，点击/拖动不落到 explorer 的真桌面上（否则会顺手清掉图标选中状态）
    if (g.icons.SearchBoxOn()) {
        RECT sb = {};
        if (g.icons.SearchBoxRect(sb)) chrome::SetHotRect(sb, true);
    }
    if (g.icons.LaunchpadOpen()) {
        RECT full = { 0, 0, g.width, g.height };
        chrome::SetHotRect(full, true);
    } else if (wpgal::IsPanelActive() || wpgal::IsMinimized()) {
        // 弹窗也当普通窗口：只有面板自身矩形接管鼠标，窗口外的点击/右键照常落给真桌面
        RECT pr = {};
        if (wpgal::PanelRect(pr)) {
            if (pr.left < 0) pr.left = 0;
            if (pr.top < 0) pr.top = 0;
            if (pr.right > g.width) pr.right = g.width;
            if (pr.bottom > g.height) pr.bottom = g.height;
            chrome::SetHotRect(pr, true);
        }
        float cx = 0, cy = 0, cw = 0, ch = 0;
        if (wpgal::IsMinimized() && wpgal::ChipBounds(cx, cy, cw, ch)) {
            RECT chip = { (LONG)cx, (LONG)cy, (LONG)(cx + cw), (LONG)(cy + ch) };
            chrome::SetHotRect(chip, true);
        }
    }
    }
    // 落成窗口区域：热区之外不参与命中测试，点击/拖动/框选/右键都真正到达 explorer 的真桌面
    chrome::CommitHotRects();

    // 光标落在热区上时，把它当成"在壁纸上"：桌面分层模式下窗口本体在图标层之下，
    // 命中测试永远命中不到我们，栅栏标题就拖不动了；热区是我们唯一还能拿到的交互面。
    // 注意：别的软件窗口盖住格子时不算，否则右键/点击会穿透到格子（应该交给盖在上面的软件）。
    POINT cursorPt = {};
    GetCursorPos(&cursorPt);
    const bool overDesk = PointOnDesktopSurface(cursorPt);
    if (overDesk && chrome::Visible() && chrome::HitTest(g.mousePos.x, g.mousePos.y))
        g.overWallpaper = true;

    // 真桌面分层下，格子「内容区空白」（非标题热区、非真图标）的右键会穿透到 explorer 弹系统桌面菜单，
    // 同时主循环又弹本程序的格子菜单，两份叠加。这里算好标志交给低级鼠标钩子吞掉 explorer 那份。
    // 只吞「格子矩形内 + 不在真图标上」的右键：真图标上仍要 explorer 原生文件菜单，桌面空白仍是原生桌面菜单。
    bool eat = false;
    if (overDesk && g.cfg.nativeDesk && g.icons.Style() == 0 && !g.icons.IconsHidden()) {
        const float fx = (float)g.mousePos.x, fy = (float)g.mousePos.y;
        const int fi = g.icons.FenceAt(fx, fy);
        if (fi >= 0) {
            // 真图标坐标与模型一致（Tidy 摆过去的），用模型格位判断即可，不必每帧跨进程读 explorer
            const int gw = g.icons.GridW(), gh = g.icons.GridH();
            bool onIcon = false;
            for (int i = 0; i < g.icons.Count() && !onIcon; ++i) {
                const int ix = (int)llround(g.icons.ItemX(i)), iy = (int)llround(g.icons.ItemY(i));
                if (fx >= ix && fx < ix + gw && fy >= iy && fy < iy + gh) onIcon = true;
            }
            if (!onIcon) eat = true;
        }
    }
    InterlockedExchange(&g_rmbEatByFence, eat ? 1 : 0);
}

// 光标是否落在「可交给交互壁纸响应」的桌面空白区域（排除选择器面板、桌面图标/整理框/搜索框/Dock/其他窗口）
static bool WebWallCursorOverInteractive(int x, int y)
{
    if (!webwall::IsActive() || wpgal::IsPanelActive() || g.icons.LaunchpadOpen()) return false;
    POINT p = { x, y };
    HWND h = WindowFromPoint(p);
    if (h) {
        HWND root = GetAncestor(h, GA_ROOT);
        if (root && chrome::Hwnd() && root != chrome::Hwnd() && root != g.hwnd) return false;
    }
    if (g.cfg.featTidy) {
        const float fx = (float)x, fy = (float)y;
        if (g.icons.HitTest(fx, fy) >= 0) return false;
        if (g.icons.FenceAt(fx, fy) >= 0) return false;
        if (g.icons.SearchBoxOn() && g.icons.SearchBoxHitTest(fx, fy)) return false;
        if (g.icons.Style() == 1 && g.icons.DockArea(fx, fy)) return false;
    }
    return true;
}

// Chrome 层每帧要画的东西：这些是"桌面之上"的元素，画在壁纸层会被真图标压穿
static void ChromeLayerDraw(Renderer& r, int w, int h)
{
    // 壁纸选择器（整屏弹层）：原生桌面分层模式下真桌面图标在上层，必须画到 Chrome 层
    if (wpgal::IsOpen()) {
        // 关闭动态壁纸后桌面整理/图标全部由 Chrome 层绘制：弹窗（小组件/桌面整理/电脑工具等）打开时
        // 先画桌面整理、图标、搜索框、Dock，再把弹窗叠在上面，避免弹窗一开桌面图标就消失
        if (TidyOnChromeOverlay()) {
            g.icons.Draw(r, w, h);
            if (g.icons.SearchBoxOn() && !g.icons.LaunchpadOpen()) g.icons.DrawSearchBox(r, w, h);
            g.icons.RefreshRunningApps(r.Device());
            g.icons.DrawDock(r, w, h);
        } else if (!g.cfg.featWallpaper && g.cfg.featTidy && g.icons.NativeDesktop() && !g.icons.IconsHidden()) {
            // Windows 真桌面 + 动态壁纸关闭：整理框 / 搜索框也画在 Chrome 层上，弹窗打开时不能丢
            g.icons.Draw(r, w, h);
            if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
        }
        wpgal::Draw(r, w, h);
        return;
    }
    // 交互壁纸：网页在壁纸层，桌面图标 / 搜索框 / Dock / 启动台全部画到 Chrome 透明层之上
    if (webwall::IsActive()) {
        if (g.icons.LaunchpadOpen()) {
            r.DrawRect(0.0f, 0.0f, (float)w, (float)h, 0.03f, 0.04f, 0.06f, 0.72f);
            g.icons.DrawLaunchpad(r, w, h);
            return;
        }
        g.icons.Draw(r, w, h);
        if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
        g.icons.RefreshRunningApps(r.Device());
        g.icons.DrawDock(r, w, h);
        return;
    }
    // 只搬"整屏级"的元素：启动台是整屏面板，留在壁纸层会被真图标压穿
    if (!g.icons.LaunchpadOpen()) {
        // 动态壁纸关闭时：桌面整理仍然独立可用，整理框/图标画在 Chrome 透明层上（透出系统桌面背景）
        if (TidyOnChromeOverlay()) {
            g.icons.Draw(r, w, h);
            if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
            g.icons.RefreshRunningApps(r.Device());
            g.icons.DrawDock(r, w, h);
            return;
        }
        if (!g.cfg.featWallpaper && g.cfg.featTidy && g.icons.NativeDesktop() && !g.icons.IconsHidden()) {
            g.icons.Draw(r, w, h);
            if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
        }
        return;
    }
    if (TidyOnChromeOverlay()) {
        g.icons.Draw(r, w, h);
        if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
        g.icons.RefreshRunningApps(r.Device());
        g.icons.DrawDock(r, w, h);
        g.icons.DrawLaunchpad(r, w, h);
        return;
    }
    // 真图标在这层下面，先用近乎不透明的暗底压住，再叠启动台面板
    r.DrawRect(0.0f, 0.0f, (float)w, (float)h, 0.03f, 0.04f, 0.06f, 0.92f);
    g.icons.DrawLaunchpad(r, w, h);
}

// 找到承载桌面图标视图的窗口（本机 FindWindowW 不可靠，用枚举）
static HWND FindDesktopDefView()
{
    HWND def = nullptr;
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        // 不同 Windows 版本里桌面图标视图可能挂在 WorkerW 下，也可能直接挂在 Progman 下
        if (!wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman")) {
            HWND d = FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr);
            if (d) { *(HWND*)p = d; return FALSE; }
        }
        if (!wcscmp(cls, L"SHELLDLL_DefView")) { *(HWND*)p = h; return FALSE; }
        return TRUE;
    }, (LPARAM)&def);
    return def;
}

// 自绘覆盖层模式下，explorer 的真实桌面图标列表仍按老坐标存在（只是被壁纸层完全盖住看不见）。
// 直接把右键转发给 DefView 时，DefView 会在列表里命中这些"看不见的"真实图标，弹出文件菜单
// （剪切/复制/重命名/删除…）而不是桌面背景菜单；菜单位置若人为挪开又和原生行为不一致。
// 因此覆盖层运行期间把真实图标列表隐藏：DefView 命中不到列表项，右键就在光标原地弹出
// 原生桌面背景菜单（刷新/查看/排序/新建/个性化…，Win11 为系统现代样式），与真桌面完全一致；
// 退出或切回真桌面模式时恢复显示。
static bool g_realLvHiddenByUs = false;
static volatile LONG g_nativeIconMenuActive = 0;   // 原版图标右键菜单会话进行中（见 TryShowNativeDesktopIconMenu）：真列表先保持显示，守护别藏

static void HideRealDesktopIconListNow()
{
    HWND lv = FindDesktopListView();
    if (lv && IsWindowVisible(lv)) {
        // 跨进程 ShowWindow 会同步等 explorer 的消息循环：explorer 正忙时本程序界面会跟着卡死；
        // ShowWindowAsync 只投递请求，随后 GuardRealDesktopIconList 会确认隐藏是否生效并重试。
        ShowWindowAsync(lv, SW_HIDE);
        g_realLvHiddenByUs = true;
    }
}

// 退出（正常退出 / atexit / 崩溃过滤）时把 explorer 的真实桌面图标列表恢复显示：
// 覆盖层模式运行期间是我们把它隐藏的，退出后桌面必须回到系统原来的图标。
// 以前只在 g_realLvHiddenByUs 为真时才显示——若上一次被强杀/异常退出留在隐藏状态，
// 这次启动时它本来就不可见 → 标志永远不置位 → 退出也不恢复，桌面就一直「没有图标」。
// 所以这里无条件还原，不再依赖标志。
static void RestoreRealDesktopIconList()
{
    if (HWND lv = FindDesktopListView()) {
        ShowWindowAsync(lv, SW_SHOW);
        // 通知 explorer 重绘原生桌面图标，退出后无需刷新桌面就能看到图标回来
        InvalidateRect(lv, nullptr, TRUE);
    }
    g_realLvHiddenByUs = false;
}

static LONG WINAPI CrashRestoreDesktopIconsFilter(EXCEPTION_POINTERS* ep)
{
    // 先把崩溃现场写进日志（异常码 / 出错地址 / 所属模块+偏移），否则只看到桌面"崩"了却无从定位
    {
        char b[640];
        const DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
        const void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
        wchar_t mod[MAX_PATH] = L"?";
        ULONGLONG off = 0;
        HMODULE hm = nullptr;
        if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                       GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                       (LPCWSTR)addr, &hm) && hm) {
            GetModuleFileNameW(hm, mod, MAX_PATH);
            off = (ULONGLONG)((const BYTE*)addr - (const BYTE*)hm);
        }
        char modA[MAX_PATH * 2] = "";
        WideCharToMultiByte(CP_UTF8, 0, mod, -1, modA, (int)sizeof(modA) - 1, nullptr, nullptr);
        sprintf_s(b, sizeof(b), "FATAL crash: code=0x%08lX at %p module=%s+0x%llX",
                  (unsigned long)code, addr, modA, off);
        LogA(b);
        // 扫描当前线程栈，把落在本程序 exe 里的返回地址记下来（配合带符号 exe / nm 定位崩溃调用链）。
        // 崩溃常发生在 ntdll 堆校验里（堆被踩坏后延迟触发），只看 fault 地址无法知道是哪段代码踩的。
        if (ep && ep->ContextRecord) {
            const CONTEXT* ctx = ep->ContextRecord;
            HMODULE self = GetModuleHandleW(nullptr);
            const BYTE* base = (const BYTE*)self;
            const BYTE* end = base;
            if (base) {
                const IMAGE_DOS_HEADER* dos = (const IMAGE_DOS_HEADER*)base;
                if (dos->e_magic == IMAGE_DOS_SIGNATURE) {
                    const IMAGE_NT_HEADERS* nt = (const IMAGE_NT_HEADERS*)(base + dos->e_lfanew);
                    if (nt->Signature == IMAGE_NT_SIGNATURE) end = base + nt->OptionalHeader.SizeOfImage;
                }
            }
            char line[1200] = "";
            size_t used = 0;
            int found = 0;
            if (base && end > base) {
#if defined(_M_ARM64) || defined(__aarch64__)
                used += (size_t)sprintf(line + used, "FATAL pc=rel+0x%llX",
                                        (unsigned long long)((ULONG_PTR)ctx->Pc - (ULONG_PTR)base));
                const ULONG_PTR* sp = (const ULONG_PTR*)ctx->Sp;
#else
                used += (size_t)sprintf(line + used, "FATAL rip=rel+0x%llX",
                                        (unsigned long long)((ULONG_PTR)ctx->Rip - (ULONG_PTR)base));
                const ULONG_PTR* sp = (const ULONG_PTR*)ctx->Rsp;
#endif
                ULONG_PTR stackLow = 0, stackHigh = 0;
                GetCurrentThreadStackLimits(&stackLow, &stackHigh);
                const ULONG_PTR stackBase = stackHigh;
                for (int i = 0; i < 24576 && found < 24; ++i) {
                    const ULONG_PTR* slot = sp + i;
                    if ((ULONG_PTR)slot >= stackBase) break;
                    const ULONG_PTR v = *slot;
                    if (v >= (ULONG_PTR)base && v < (ULONG_PTR)end) {
                        if (used + 24 >= sizeof(line)) break;
                        used += (size_t)sprintf(line + used, " 0x%llX", (unsigned long long)(v - (ULONG_PTR)base));
                        ++found;
                    }
                }
            }
            LogA(line);
        }
    }
    RestoreRealDesktopIconList();
    return EXCEPTION_CONTINUE_SEARCH;
}

static void GuardRealDesktopIconList()
{
    if (InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) return;   // 原版菜单会话期间：真列表要一直露着让 explorer 弹菜单
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    // 新文件创建 / 重命名时 explorer 会短暂把真实图标列表重新显示出来，并可能随激活把桌面壳抬到最上层；
    // 以前 700ms 才查一次，这段空窗里用户去拖新图标，实际拖到的是 explorer 自己的图标（或被真图标挡住）→「拖不动」。
    // 缩短到 80ms：自绘覆盖层下真列表几乎不会再露头。
    if (last && now - last < 80) return;
    last = now;
    HWND lv = FindDesktopListView();
    if (!lv) return;
    const bool overlay = !g.icons.NativeDesktop();   // 自绘覆盖层（Windows 自绘 / macOS 风格）
    const bool wantHide = (overlay && g.icons.TidyOn() &&
                           (g.cfg.featWallpaper || chrome::Hwnd() != nullptr)) ||
                          g.icons.IconsHidden();
    if (wantHide) {
        if (IsWindowVisible(lv)) {
            ShowWindowAsync(lv, SW_HIDE);
            LogA(overlay ? "desktop: real icon list hidden (overlay mode)" : "desktop: real icon list hidden");
        }
        g_realLvHiddenByUs = true;     // 不管是不是我们刚藏的都记下：退出时必须还回去
    } else if (!IsWindowVisible(lv) && g_realLvHiddenByUs) {
        ShowWindowAsync(lv, SW_SHOW);
        g_realLvHiddenByUs = false;
        LogA("desktop: real icon list shown again");
    }
}

static bool GetDeskFolderView(IFolderView2** fvOut, IShellFolder** folderOut);

// ---- 原版（Win11 现代样式）桌面图标右键菜单 ----
// 自绘覆盖层模式下图标右键原本走 --icon-menu 子进程弹 shell 的经典菜单，长得和 Win11 真桌面右键不一样。
// 借 explorer 自己藏着的那份真实桌面图标列表（SysListView32）来弹它自己的现代菜单：
//   把真列表里同名图标挪到点击点（真列表若开着「自动排列图标」先临时关掉，会话结束还原），
//   短暂显示真列表（被壁纸层盖住，用户看不见），把 WM_RBUTTONDOWN/UP 直接投给列表 →
//   explorer 就在该点弹出原生图标菜单（图标 + 打开/剪切/复制/重命名/共享/删除/属性/显示更多选项）。
// 实测（Win11 25H2 26200）：投给 DefView 只能弹桌面背景菜单，必须投给 SysListView32 才是图标菜单。
static DWORD g_nativeIconMenuTick = 0;
static int   g_nativeIconMenuIdx = -1;            // 这次会话对应的自绘图标下标（拦截「重命名」时用）
static DWORD g_nativeIconMenuRestoreFlags = 0;   // 会话结束后要还原的 explorer 视图标志（FWF_AUTOARRANGE / FWF_SNAPTOGRID）
static bool  g_nativeIconMenuSeen = false;       // 已看到原版菜单窗口出现
static int   g_nativeIconMenuGoneCnt = 0;

// 枚举别的进程的 XAML 弹窗（Win11 现代菜单宿主：Xaml* / PopupWindowSiteBridge）。
// 不认 Windows.UI.Core.CoreWindow：输入体验(TextInputHost)也是这个类且铺满全屏，会把并集矩形撑成整屏。
// unionRc 返回并集矩形；closeThem=true 时给每个弹窗发 WM_CLOSE（代为关掉粘住的现代菜单）。
static bool EnumExplorerXamlPopups(RECT* unionRc, bool closeThem)
{
    struct Ctx { RECT rc; bool any; bool close; } ctx = { {INT_MAX, INT_MAX, INT_MIN, INT_MIN}, false, closeThem };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* c = (Ctx*)lp;
        if (!IsWindowVisible(h)) return TRUE;
        wchar_t cls[64] = {};
        if (!GetClassNameW(h, cls, 63)) return TRUE;
        if (!wcsstr(cls, L"Xaml") && !wcsstr(cls, L"PopupWindowSiteBridge")) return TRUE;
        RECT wr = {};
        if (!GetWindowRect(h, &wr)) return TRUE;
        if (wr.right - wr.left < 60 || wr.bottom - wr.top < 60) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (!pid || pid == GetCurrentProcessId()) return TRUE;
        c->any = true;
        c->rc.left = std::min(c->rc.left, wr.left); c->rc.top = std::min(c->rc.top, wr.top);
        c->rc.right = std::max(c->rc.right, wr.right); c->rc.bottom = std::max(c->rc.bottom, wr.bottom);
        if (c->close) PostMessageW(h, WM_CLOSE, 0, 0);
        return TRUE;
    }, (LPARAM)&ctx);
    if (unionRc) *unionRc = ctx.rc;
    return ctx.any;
}

// 现代菜单窗口的并集矩形 + 会话是否结束/被要求关掉（钩子在点到菜单外面/滚轮/Esc 时置位）
static volatile LONG g_nativeIconMenuRectOk = 0;
static RECT g_nativeIconMenuRect = {};
static volatile LONG g_nativeIconMenuDismissReq = 0;

static void FinishNativeIconMenu(HWND lv)
{
    if (lv && IsWindow(lv)) ShowWindowAsync(lv, SW_HIDE);     // 藏回真列表（回到自绘覆盖层常态）
    if (g_nativeIconMenuRestoreFlags) {
        IFolderView2* fv = nullptr;
        if (GetDeskFolderView(&fv, nullptr) && fv) {
            fv->SetCurrentFolderFlags(FWF_AUTOARRANGE | FWF_SNAPTOGRID, (DWORD)g_nativeIconMenuRestoreFlags);
            fv->Release();
        }
        g_nativeIconMenuRestoreFlags = 0;
    }
    InterlockedExchange(&g_nativeIconMenuActive, 0);
    InterlockedExchange(&g_nativeIconMenuRectOk, 0);
    InterlockedExchange(&g_nativeIconMenuDismissReq, 0);
    g_nativeIconMenuIdx = -1;
    g_nativeIconMenuSeen = false;
    g_nativeIconMenuGoneCnt = 0;
    LogA("native icon menu: session end");
}

// 每帧轮询原版菜单会话：菜单关了 → 藏回真列表、还原自动排列；用户点了「重命名」→ 接管成本程序的内联重命名框
static void PollNativeIconMenu()
{
    if (!InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) return;
    HWND lv = FindDesktopListView();
    if (!lv) { FinishNativeIconMenu(nullptr); return; }
    // (a) explorer 在真列表里起了就地编辑框（用户点了菜单里的「重命名」，编辑框在壁纸层下面看不见）：
    //     取消 explorer 的编辑，改弹本程序的内联重命名框（行为/外观和平时单个图标重命名一致）
    const LRESULT ed = LvSendTimeout(lv, LVM_GETEDITCONTROL, 0, 0, 15);
    if (ed > 1) {
        LvSendTimeout(lv, LVM_CANCELEDITLABEL, 0, 0, 30);
        const int idx = g_nativeIconMenuIdx;
        FinishNativeIconMenu(lv);
        LogA("native icon menu: rename -> our inline rename");
        if (idx >= 0 && idx < g.icons.Count()) {
            g.icons.SelectOnly(idx);
            g.icons.SetKeyboardFocus(idx);
            g.icons.SetNavAnchor(idx);
            RenameSelectedDesktopIcon(idx);
        }
        return;
    }
    // (b) 点了菜单外面 / 滚轮 / Esc：钩子置了关闭请求。现代菜单不是真输入激活的，explorer 自己不会收
    //     （原版桌面里是 explorer 自己的输入在收）→ 我们代为给每个 XAML 弹窗发 WM_CLOSE
    if (InterlockedExchange(&g_nativeIconMenuDismissReq, 0)) {
        EnumExplorerXamlPopups(nullptr, true);
        FinishNativeIconMenu(lv);
        LogA("native icon menu: dismissed (click outside / esc)");
        return;
    }
    // (c) 菜单关了没：先等现代菜单窗口出现（最多 900ms），出现后连续 3 次看不到 → 会话结束
    RECT ur = {};
    if (EnumExplorerXamlPopups(&ur, false)) {
        g_nativeIconMenuRect = ur;
        InterlockedExchange(&g_nativeIconMenuRectOk, 1);
        g_nativeIconMenuSeen = true;
        g_nativeIconMenuGoneCnt = 0;
    } else if (g_nativeIconMenuSeen) {
        if (++g_nativeIconMenuGoneCnt >= 3) FinishNativeIconMenu(lv);
    } else if ((DWORD)(GetTickCount() - g_nativeIconMenuTick) > 900) {
        FinishNativeIconMenu(lv);
    }
}

// 桌面空白处原生右键菜单「新建 → …」：Explorer 创建完新文件后会在真实桌面列表里
// 启动就地重命名（编辑框属于被我们藏起来的 SysListView32，用户看不见也输不进字，
// 随后列表被 GuardRealDesktopIconList 再藏一次，编辑控件被强杀，表现为“新建出错/没反应”）。
// 这里在覆盖层模式下接管：看到隐藏列表冒出编辑框 → 读出当前选中的新项名 → 取消 Explorer
// 的隐藏编辑 → 同步出新图标 → 弹本程序自己的内联重命名框（和 F2 / 图标菜单重命名一致）。
static void PollShellNewInlineRename()
{
    if (g.icons.NativeDesktop()) return;
    if (!g.icons.TidyOn() || g.icons.LaunchpadOpen() || g.icons.IconsHidden()) return;
    if (InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) return;   // 图标菜单会话由 PollNativeIconMenu 接管
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) return;
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (last && now - last < 120) return;
    last = now;
    HWND lv = FindDesktopListView();
    if (!lv) return;
    const LRESULT ed = LvSendTimeout(lv, LVM_GETEDITCONTROL, 0, 0, 15);
    if (ed <= 1) return;

    // 先读真实列表里当前选中的项（新建后 Explorer 会选中它并给默认名「新建文件夹 / 新建 文本文档」…）
    const int sel = (int)LvSendTimeout(lv, LVM_GETNEXTITEM, (WPARAM)-1, LVNI_SELECTED, 30);
    std::wstring nm;
    std::vector<std::wstring> names;
    if (LvReadItems(names, nullptr)) {
        if (sel >= 0 && sel < (int)names.size()) nm = names[(size_t)sel];
        if (nm.empty()) {
            for (const auto& n : names) if (!n.empty()) { nm = n; break; }
        }
    }
    // 取消隐藏列表里的就地编辑（否则它会一直卡着，后续新建/选择都会出问题）
    LvSendTimeout(lv, LVM_CANCELEDITLABEL, 0, 0, 40);
    if (nm.empty()) {
        LogA("shell new item: hidden explorer inline edit cancelled (name unknown)");
        g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
        return;
    }
    // 立即同步出新图标（RefreshBegin 只增量枚举、不重排已有图标），随后找到它并弹我们自己的重命名框
    g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
    int hit = -1;
    for (int i = 0; i < g.icons.Count(); ++i) {
        if (g.icons.ItemName(i) == nm) { hit = i; break; }
    }
    if (hit < 0) {
        for (int i = 0; i < g.icons.Count(); ++i) {
            const std::wstring path = g.icons.ItemPath(i);
            const size_t slash = path.find_last_of(L"\\/");
            const std::wstring base = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
            if (base == nm || (!nm.empty() && base.size() > nm.size() &&
                               _wcsnicmp(base.c_str(), nm.c_str(), nm.size()) == 0 &&
                               base[nm.size()] == L'.')) {
                hit = i;
                break;
            }
            const std::wstring disp = g.icons.ItemName(i);
            if (disp.size() > nm.size() && _wcsnicmp(disp.c_str(), nm.c_str(), nm.size()) == 0 &&
                disp[nm.size()] == L'.') {
                hit = i;
                break;
            }
        }
    }
    {
        char b[256] = {};
        char n8[160] = {};
        WideCharToMultiByte(CP_UTF8, 0, nm.c_str(), -1, n8, sizeof(n8), nullptr, nullptr);
        sprintf_s(b, sizeof(b), "shell new item: hidden explorer inline edit cancelled, name=%s hit=%d", n8, hit);
        LogA(b);
    }
    if (hit >= 0) {
        g.icons.SelectOnly(hit);
        g.icons.SetKeyboardFocus(hit);
        g.icons.SetNavAnchor(hit);
        RenameSelectedDesktopIcon(hit);
    }
}

// 读真列表某一项的屏幕矩形（LVM_GETITEMRECT：LVM_GETITEMPOSITION 跨进程拿到的是 0,0 不可用，实测 LVM_GETITEMRECT 可靠）
static bool LvGetItemRect(HWND lv, int idx, RECT* outScreen)
{
    if (!lv || !outScreen) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(lv, &pid);
    if (!pid) return false;
    HANDLE hp = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION,
                            FALSE, pid);
    if (!hp) return false;
    RECT* rbuf = (RECT*)VirtualAllocEx(hp, nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!rbuf) { CloseHandle(hp); return false; }
    RECT init = { LVIR_BOUNDS, 0, 0, 0 };
    WriteProcessMemory(hp, rbuf, &init, sizeof(init), nullptr);
    const LRESULT ok = LvSendTimeout(lv, LVM_GETITEMRECT, (WPARAM)idx, (LPARAM)rbuf, 40);
    RECT r = {};
    if (ok == TRUE) ReadProcessMemory(hp, rbuf, &r, sizeof(r), nullptr);
    VirtualFreeEx(hp, rbuf, 0, MEM_RELEASE);
    CloseHandle(hp);
    if (ok != TRUE || r.right <= r.left || r.bottom <= r.top) return false;
    MapWindowPoints(lv, nullptr, (POINT*)&r, 2);
    *outScreen = r;
    return true;
}

// 同步 explorer 真桌面列表的选中状态（自绘桌面多选后弹原版现代菜单时，菜单命令如「压缩 / 删除 / 复制」
// 作用于 explorer 自己的选中项；不同步的话它只认刚右键的那一个图标）
static bool LvSyncSelection(HWND lv, const std::vector<int>& sel, int focusIdx)
{
    if (!lv) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(lv, &pid);
    if (!pid) return false;
    HANDLE hp = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION,
                            FALSE, pid);
    if (!hp) return false;
    LVITEMW* buf = (LVITEMW*)VirtualAllocEx(hp, nullptr, sizeof(LVITEMW) + 16, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!buf) { CloseHandle(hp); return false; }
    LRESULT cntRes = LvSendTimeout(lv, LVM_GETITEMCOUNT, 0, 0, 40);
    const int n = (cntRes > 0) ? (int)cntRes : 0;
    bool ok = (n > 0);
    for (int i = 0; i < n && ok; ++i) {
        const bool s = std::find(sel.begin(), sel.end(), i) != sel.end();
        LVITEMW li = {};
        li.mask = LVIF_STATE;
        li.iItem = i;
        li.iSubItem = 0;
        li.stateMask = LVIS_SELECTED | LVIS_FOCUSED;
        li.state = s ? (LVIS_SELECTED | (i == focusIdx ? LVIS_FOCUSED : 0)) : 0;
        if (!WriteProcessMemory(hp, buf, &li, sizeof(li), nullptr)) { ok = false; break; }
        const LRESULT r = LvSendTimeout(lv, LVM_SETITEMSTATE, (WPARAM)i, (LPARAM)buf, 40);
        if (r != TRUE) ok = false;
    }
    VirtualFreeEx(hp, buf, 0, MEM_RELEASE);
    CloseHandle(hp);
    return ok;
}

// 自绘图标右键 → 交给 explorer 弹原版现代菜单。返回 false = 没走通（调用方回退到经典 shell 菜单）
static bool TryShowNativeDesktopIconMenu(int idx, POINT screenPt)
{
    if (g.cfg.nativeDesk) return false;
    // 关闭动态壁纸后自绘桌面跑在 Chrome 透明层上：绝不能借 explorer 真图标列表弹菜单——
    // 那会把真列表里的图标挪位 / 恢复自动排列，桌面壳一被激活露出真图标就整片错乱。
    // 这种情况直接回退到 --icon-menu 经典 shell 菜单子进程，不碰真桌面列表。
    if (TidyOnChromeOverlay()) return false;
    if (InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) return false;
    HWND lv = FindDesktopListView();
    if (!lv) return false;
    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts)) return false;
    const std::wstring want = g.icons.ItemName(idx);
    if (want.empty()) return false;
    int ri = -1;
    for (size_t i = 0; i < names.size(); ++i) if (names[i] == want) { ri = (int)i; break; }
    if (ri < 0) return false;

    // 多选同步：把自绘桌面的整组选中项映射到 explorer 真列表并设为选中，
    // 这样原版菜单里的「压缩为 ZIP / 删除 / 复制」等命令才会拿到全部选中文件，而不是只有右键的那一个
    {
        std::vector<std::wstring> wantNames;
        const int oc = g.icons.Count();
        for (int k = 0; k < oc; ++k) {
            if (!g.icons.IsSelected(k)) continue;
            std::wstring nm = g.icons.ItemName(k);
            if (!nm.empty()) wantNames.push_back(std::move(nm));
        }
        std::vector<int> realSel;
        for (const auto& nm : wantNames) {
            for (size_t j = 0; j < names.size(); ++j) {
                if (names[j] == nm) { realSel.push_back((int)j); break; }
            }
        }
        if (std::find(realSel.begin(), realSel.end(), ri) == realSel.end()) realSel.push_back(ri);
        if (wantNames.size() > 1 && realSel.size() < wantNames.size()) {
            LogA("native icon menu: multi-select map incomplete -> fallback classic menu");
            return false;
        }
        if (!LvSyncSelection(lv, realSel, ri)) {
            LogA("native icon menu: selection sync failed -> fallback classic menu");
            return false;
        }
        char sb[160];
        sprintf_s(sb, sizeof(sb), "native icon menu: selection synced overlay=%d real=%d focus=%d",
                  (int)wantNames.size(), (int)realSel.size(), ri);
        LogA(sb);
    }

    POINT c = screenPt;
    MapWindowPoints(nullptr, lv, &c, 1);
    // 真列表若开着「自动排列图标 / 对齐网格」：先临时关掉（只改视图标志，不写注册表），否则挪不动图标
    DWORD savedFlags = 0;
    IFolderView2* fv = nullptr;
    if (GetDeskFolderView(&fv, nullptr) && fv) {
        DWORD fl = 0;
        if (SUCCEEDED(fv->GetCurrentFolderFlags(&fl))) {
            savedFlags = fl & (FWF_AUTOARRANGE | FWF_SNAPTOGRID);
            if (savedFlags) fv->SetCurrentFolderFlags(FWF_AUTOARRANGE | FWF_SNAPTOGRID, 0);
        }
        fv->Release();
    }
    ShowWindowAsync(lv, SW_SHOWNOACTIVATE);
    // 把真图标摆到点击点下（按它自己的实际矩形居中，点击点落在图标格中部），explorer 的列表命中测试才认得出是右键在这个图标上。
    // 点击点原来压着的格子可能已经有别的图标：和它对调位置（把那个挪到本图标原位），免得列表命中到别的图标
    // （实测不处理时会弹出压在下面的那个图标——比如 Edge——的菜单）。
    {
        // 读所有真图标的矩形：把压在点击点上的别的图标挪到空地（不能让两个图标叠在同一格，否则列表命中测试会命中错的那个，
        // 实测表现为右键 Chrome 弹出 Edge 的菜单）
        std::vector<RECT> rc(names.size());
        std::vector<char> ok(names.size(), 0);
        for (int k = 0; k < (int)names.size(); ++k) ok[k] = LvGetItemRect(lv, k, &rc[k]) ? 1 : 0;
        LONG rw = 76, rh = 89;
        if (ok[ri]) { rw = rc[ri].right - rc[ri].left; rh = rc[ri].bottom - rc[ri].top; }
        LONG nx = screenPt.x - rw / 2, ny = screenPt.y - rh / 2;
        RECT target = { nx, ny, nx + rw, ny + rh };
        for (int k = 0; k < (int)names.size(); ++k) {
            if (k == ri || !ok[k]) continue;
            RECT inter = {};
            if (!IntersectRect(&inter, &target, &rc[k])) continue;
            // 从左上往右下扫一个不压任何图标的空格（只看真列表自己的格子）
            LONG fx = -1, fy = -1;
            for (LONG cy = 5; cy + rh <= 1060 && fy < 0; cy += 98) {
                for (LONG cx = 0; cx + rw <= 1900; cx += 76) {
                    RECT cand = { cx, cy, cx + rw, cy + rh };
                    if (IntersectRect(&inter, &cand, &target)) continue;
                    bool busy = false;
                    for (int j = 0; j < (int)names.size() && !busy; ++j)
                        if (j != k && ok[j] && IntersectRect(&inter, &cand, &rc[j])) busy = true;
                    if (!busy) { fx = cx; fy = cy; break; }
                }
            }
            if (fx < 0) continue;
            POINT p2 = { fx, fy };
            MapWindowPoints(nullptr, lv, &p2, 1);
            LvSendTimeout(lv, LVM_SETITEMPOSITION, (WPARAM)k, MAKELPARAM((short)p2.x, (short)p2.y), 80);
            rc[k].left = fx; rc[k].top = fy; rc[k].right = fx + rw; rc[k].bottom = fy + rh;
        }
        POINT pos = { nx, ny };
        MapWindowPoints(nullptr, lv, &pos, 1);
        LvSendTimeout(lv, LVM_SETITEMPOSITION, (WPARAM)ri, MAKELPARAM((short)pos.x, (short)pos.y), 80);
    }
    g_nativeIconMenuRestoreFlags = savedFlags;
    g_nativeIconMenuIdx = idx;
    g_nativeIconMenuSeen = false;
    g_nativeIconMenuGoneCnt = 0;
    g_nativeIconMenuTick = GetTickCount();
    InterlockedExchange(&g_nativeIconMenuActive, 1);
    const LPARAM lp = MAKELPARAM(c.x, c.y);
    PostMessageW(lv, WM_RBUTTONDOWN, MK_RBUTTON, lp);
    PostMessageW(lv, WM_RBUTTONUP, 0, lp);
    {
        char b[192];
        sprintf_s(b, sizeof(b), "native icon menu: idx=%d real=%d at (%ld,%ld) restoreFlags=0x%lX",
                  idx, ri, (long)screenPt.x, (long)screenPt.y, (unsigned long)savedFlags);
        LogA(b);
    }
    return true;
}

// 把一次右键交给系统桌面，弹出原生菜单（刷新 / 查看 / 排序 / 个性化…）
static void PostDesktopContextMenu(POINT screen)
{
    if (g.cfg.nativeDesk) return;   // 桌面分层：右键本来就会落到 explorer 的真桌面上，别再补一份
    static HWND cached = nullptr;
    if (!cached || !IsWindow(cached)) cached = FindDesktopDefView();
    if (!cached) return;
    // 发消息前先同步确保真实图标列表已隐藏（避免 700ms 守护间隔内 explorer 刚重建列表的竞态）
    HideRealDesktopIconListNow();

    POINT c = screen;
    ScreenToClient(cached, &c);
    const LPARAM lp = MAKELPARAM(c.x, c.y);
    PostMessageW(cached, WM_RBUTTONDOWN, MK_RBUTTON, lp);
    PostMessageW(cached, WM_RBUTTONUP, 0, lp);
}

static void UpdateMouse()
{
    POINT p = {};
    GetCursorPos(&p);
    POINT origin = LayerOrigin();
    g.mousePos.x = p.x - origin.x;
    g.mousePos.y = p.y - origin.y;
    g.mouseInside = g.mousePos.x >= 0 && g.mousePos.y >= 0 &&
                    g.mousePos.x < g.width && g.mousePos.y < g.height;
    g.overWallpaper = CursorOverWallpaper(g);
}

static bool DesktopOwnsForeground();     // 前向声明：定义在文件后段
static bool DesktopContextMenuOpen();
static bool OtherAppForeground();

// ---------------------------------------------------------------- 桌面文件剪贴板（Ctrl+C / Ctrl+X / Ctrl+V）
// 与 Windows 资源管理器互通：写标准 CF_HDROP + "Preferred Dropeffect"，
// 这样在桌面 Ctrl+C 的文件能直接在资源管理器里 Ctrl+V，反之亦然。
static UINT g_cfDropEffect = 0;   // RegisterClipboardFormat 结果，按需初始化

// 把一组文件路径写到剪贴板。cut=true 表示剪切（DROPEFFECT_MOVE），false 复制（COPY）。
// 写入内容（CF_HDROP + Preferred DropEffect + Shell IDList Array）与图标右键菜单的复制/剪切完全一致，
// 这样桌面空白处右键「粘贴」（explorer 的粘贴命令）和资源管理器里粘贴都能用。
static void DesktopCopyPathsToClipboard(const std::vector<std::wstring>& paths, bool cut)
{
    if (paths.empty()) return;
    if (!g_cfDropEffect) g_cfDropEffect = RegisterClipboardFormatW(L"Preferred Dropeffect");
    DesktopClipboardWritePaths(paths, cut);
    char lb[128];
    sprintf_s(lb, sizeof(lb), "desktop clipboard: %s %d item(s)", cut ? "cut" : "copy", (int)paths.size());
    LogA(lb);
}

// 从剪贴板读回文件路径与剪切/复制标志
static bool DesktopReadClipboard(std::vector<std::wstring>& paths, bool& cut)
{
    paths.clear();
    cut = false;
    if (!g_cfDropEffect) g_cfDropEffect = RegisterClipboardFormatW(L"Preferred Dropeffect");   // 图标菜单子进程写入的剪切标记也要能读到
    if (!OpenClipboard(nullptr)) return false;
    HANDLE h = GetClipboardData(CF_HDROP);
    if (h) {
        HDROP hd = (HDROP)GlobalLock(h);
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n; ++i) {
            UINT len = DragQueryFileW(hd, i, nullptr, 0);
            std::wstring buf(len + 1, L'\0');
            DragQueryFileW(hd, i, &buf[0], len + 1);
            buf.resize(len);
            paths.push_back(buf);
        }
        GlobalUnlock(h);
    }
    if (g_cfDropEffect) {
        HANDLE he = GetClipboardData(g_cfDropEffect);
        if (he) {
            DWORD* e = (DWORD*)GlobalLock(he);
            if (e) cut = ((*e & 2) != 0);
            GlobalUnlock(he);
        }
    }
    CloseClipboard();
    return !paths.empty();
}

// 把剪贴板里的文件复制/移动到用户桌面。同名自动改名，可撤销。
static void DesktopPasteToDesktop(const std::vector<std::wstring>& paths, bool cut)
{
    if (paths.empty()) return;
    PWSTR desk = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)) || !desk) return;
    std::wstring dest = desk;
    CoTaskMemFree(desk);

    std::vector<wchar_t> from, to;
    for (const auto& p : paths) {
        from.insert(from.end(), p.begin(), p.end());
        from.push_back(L'\0');
    }
    from.push_back(L'\0');
    to.insert(to.end(), dest.begin(), dest.end());
    to.push_back(L'\0');
    to.push_back(L'\0');

    SHFILEOPSTRUCTW op = {};
    op.hwnd = g.hwnd;
    op.wFunc = cut ? FO_MOVE : FO_COPY;
    op.pFrom = from.data();
    op.pTo = to.data();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT |
                FOF_RENAMEONCOLLISION;   // 同名自动改名，绝不覆盖
    int r = SHFileOperationW(&op);
    char lb[160];
    sprintf_s(lb, sizeof(lb), "desktop paste: %s %d item(s) rc=%d", cut ? "move" : "copy", (int)paths.size(), r);
    LogA(lb);
    // 若本程序持有剪贴板的剪切，粘贴后清空剪贴板（对齐原生：剪切粘贴一次即失效）
    if (cut) {
        if (OpenClipboard(nullptr)) { EmptyClipboard(); CloseClipboard(); }
    }
    // 触发桌面图标重建与重绘（轻量）
    if (g.renderer.Device()) g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
}

// 键盘呼出图标右键菜单（Shift+F10 / 菜单键）：在焦点图标处弹出，等同原版桌面
static void ShowIconContextMenuForKeyboard()
{
    const int idx = g.icons.SelectedOrFocused();
    if (idx < 0) return;
    if (!g.icons.IsSelected(idx)) g.icons.SelectOnly(idx);
    g.icons.SetKeyboardFocus(idx);
    g.icons.SetNavAnchor(idx);
    const POINT org = LayerOrigin();
    POINT pt = { org.x + (LONG)(g.icons.ItemX(idx) + g.icons.GridW() * 0.5f),
                 org.y + (LONG)(g.icons.ItemY(idx) + 24.0f) };
    g.icons.ShowShellMenuAt(idx, g.trayHost, pt);
}

static void HandleHotkeys()
{
    if (wpgal::IsOpen() && !wpgal::IsMinimized()) {   // 面板展开：只响应 Esc / 退出热键
        if (KeyPressed(VK_ESCAPE)) wpgal::Esc();
        if (KeyPressed(VK_F9)) g.running = false;
        return;
    }
    if (wpgal::IsMinimized()) {           // 最小化成浮条：Esc 仍可关掉浮条，其它热键交还桌面
        if (KeyPressed(VK_ESCAPE)) { wpgal::Esc(); return; }
        if (KeyPressed(VK_F9)) { g.running = false; return; }
    }
    // F2：重命名选中的桌面图标。自绘桌面模式下图标在本程序里，由本程序改名；
    // 真桌面分层模式图标在 explorer，F2 交给系统原生重命名，这里不接管。
    if (KeyPressed(VK_F2) && !g.icons.NativeDesktop() && g.overWallpaper &&
        !g.icons.LaunchpadOpen() && !g.icons.DockDragActive() && g.icons.SelectedCount() > 0) {
        RenameSelectedDesktopIcon();
    }
    // F5：刷新桌面图标（和原版桌面一样）统一由 RefreshKeyProc 键盘钩子拦截（见 SyncRefreshHook），
    // 这里不再重复处理（PollKeys 里没有 VK_F5，原来这段其实是死代码）。
    // F10：Launchpad（仅 macOS 桌面形态，Windows 桌面不启用全屏面板）
    if (KeyPressed(VK_F10) && g.icons.Style() != 0) {
        if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
        else                         g.icons.OpenLaunchpad();
    }
    if (KeyPressed(VK_F4)) SetDensity(g.cfg.density + 0.15f);
    if (KeyPressed(VK_SPACE)) g.paused = !g.paused;
    if (g_peek && KeyPressed(VK_ESCAPE)) TogglePeek(false);
    if (KeyPressed(VK_F9)) g.running = false;
    // Delete：移到回收站（可还原）；按住 Shift = 永久删除（弹系统确认框，与原版桌面一致）
    if (KeyPressed(VK_DELETE) && g.overWallpaper && !g.icons.LaunchpadOpen() &&
        !g.icons.DockDragActive() && g.icons.SelectedCount() > 0) {
        const bool shiftDel = g.keyNow[VK_SHIFT] || g.keyNow[VK_LSHIFT] || g.keyNow[VK_RSHIFT];
        const int nd = g.icons.DeleteSelected(shiftDel);
        if (nd > 0) LogA(shiftDel ? "desktop delete (Shift+Delete permanent)" : "desktop delete (Delete key)");
    }

    // Ctrl+Z：撤销上一步自动整理 / 规则归类（桌面归属快照恢复；会话内有效）
    if (g.overWallpaper && !g.icons.LaunchpadOpen() && !g.icons.DockDragActive() &&
        !DesktopContextMenuOpen() && !g_irEdit && !wpgal::IsPanelActive()) {
        const bool ctrl = g.keyNow[VK_CONTROL] || g.keyNow[VK_LCONTROL] || g.keyNow[VK_RCONTROL];
        if (ctrl && KeyPressed('Z')) {
            if (g.icons.UndoLast()) {
                LogA("undo: restored desktop organization");
                if (g.cfg.nativeDesk) TidyRealDesktopIcons();
            }
        }
    }

    // Ctrl+C / Ctrl+X / Ctrl+V：复制 / 剪切 / 粘贴桌面文件（与 Windows 原生桌面一致）。
    // 门槛比方向键导航宽松：只要在自绘桌面、光标在桌面上、没有菜单/重命名/Launchpad 就响应，
    // 不额外要求 DesktopOwnsForeground（覆盖层窗口 NOACTIVATE，前台未必是 Progman）。
    if (!g.icons.NativeDesktop() && g.overWallpaper && !g.icons.LaunchpadOpen() &&
        !g.icons.DockDragActive() && !DesktopContextMenuOpen() && !g_irEdit && !wpgal::IsPanelActive()) {
        const bool ctrl = g.keyNow[VK_CONTROL] || g.keyNow[VK_LCONTROL] || g.keyNow[VK_RCONTROL];
        if (ctrl && KeyPressed('C')) {
            DesktopCopyPathsToClipboard(g.icons.SelectedPaths(), false);
        } else if (ctrl && KeyPressed('X')) {
            DesktopCopyPathsToClipboard(g.icons.SelectedPaths(), true);
        } else if (ctrl && KeyPressed('V')) {
            std::vector<std::wstring> files;
            bool cut = false;
            if (DesktopReadClipboard(files, cut)) DesktopPasteToDesktop(files, cut);
        }
    }

    // ---- 桌面键盘导航（对齐 Windows 原生桌面）：方向键 / Ctrl+A / Enter / 首字母跳转。
    // 只在「自绘桌面 + 桌面拥有前台 + 无 Launchpad/浮条/重命名」时才响应，
    // 避免方向键/字母键被浏览器等应用使用时误触发桌面选中。
    if (!g.icons.NativeDesktop() && !g.icons.LaunchpadOpen() &&
        !wpgal::IsPanelActive() && !g_peek && !OtherAppForeground() &&
        !DesktopContextMenuOpen() && !g_irEdit) {
        const bool shift = g.keyNow[VK_SHIFT] || g.keyNow[VK_LSHIFT] || g.keyNow[VK_RSHIFT];
        const bool ctrl  = g.keyNow[VK_CONTROL] || g.keyNow[VK_LCONTROL] || g.keyNow[VK_RCONTROL];
        const bool alt   = g.keyNow[VK_MENU] || g.keyNow[VK_LMENU] || g.keyNow[VK_RMENU] ||
                           (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;

        if (alt && KeyPressed(VK_RETURN)) {
            // Alt+Enter：打开选中项「属性」（原版桌面同款快捷键）
            g.icons.ShowPropertiesSelected();
        } else if ((shift && KeyPressed(VK_F10)) || KeyPressed(VK_APPS)) {
            // Shift+F10 / 菜单键：对焦点图标弹出右键菜单
            ShowIconContextMenuForKeyboard();
        } else if (KeyPressed(VK_LEFT))       g.icons.NavNext(0, shift);
        else if (KeyPressed(VK_UP))    g.icons.NavNext(2, shift);
        else if (KeyPressed(VK_RIGHT)) g.icons.NavNext(1, shift);
        else if (KeyPressed(VK_DOWN))  g.icons.NavNext(3, shift);
        else if (KeyPressed(VK_HOME))  g.icons.NavEdge(false, shift);
        else if (KeyPressed(VK_END))   g.icons.NavEdge(true, shift);
        else if (ctrl && KeyPressed('A')) {
            g.icons.NavSelectAll();
            LogA("desktop nav: Ctrl+A select all");
        } else if (KeyPressed(VK_RETURN)) {
            const int op = g.icons.NavOpenFocus();
            if (op >= 0) {
                char lb[96]; sprintf(lb, "desktop nav: Enter open idx=%d", op); LogA(lb);
                if (g_peek) TogglePeek(false);
            }
        } else if (!ctrl && !shift) {
            // 首字母跳转：单个字母键（配色数字键 1-9 由下面的循环处理，不冲突）
            for (int c = (int)'A'; c <= (int)'Z'; ++c) {
                if (KeyPressed(c)) {
                    const int jumped = g.icons.NavByInitial((wchar_t)c, false);
                    if (jumped >= 0) {
                        char lb[96]; sprintf(lb, "desktop nav: initial %c -> idx=%d", (char)c, jumped); LogA(lb);
                    }
                    break;
                }
            }
        }
    }

    for (int i = 0; i < kPaletteCount; ++i) {
        if (KeyPressed('1' + i)) {
            for (Scene* s : g.scenes) s->SetPalette(i);
            g.cfg.palette = i;
        }
    }
}

// ---- Launchpad 搜索键盘钩子：主窗口是 WS_EX_NOACTIVATE，永远拿不到键盘焦点，
// 所以 Launchpad 打开期间用 WH_KEYBOARD_LL 直接截获按键（字母 / 数字 / 空格 / 退格 / 回车 / Ctrl+V）。
static HHOOK g_lpHook = nullptr;

static void LaunchpadPasteClipboard()
{
    if (!OpenClipboard(g.hwnd)) return;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* txt = (const wchar_t*)GlobalLock(h);
        if (txt) {
            for (const wchar_t* p = txt; *p && *p != L'\r' && *p != L'\n'; ++p)
                g.icons.LaunchpadType(*p);
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
}

// 桌面直接打字唤起本地搜索：前台是桌面/壁纸时，首个可打印字符直接送进搜索窗
static bool DesktopTypingTarget()
{
    HWND fg = GetForegroundWindow();
    if (!fg || fg == g.hwnd) return true;
    wchar_t cls[64] = {};
    GetClassNameW(fg, cls, 64);
    if (!wcscmp(cls, L"DWFileSearchWnd") || !wcscmp(cls, L"WmNoteEditHost") ||
        !wcscmp(cls, L"Edit") || !wcscmp(cls, L"WmDesktopNav") ||
        !wcscmp(cls, L"WmNavBrowser"))
        return false;   // 搜索窗 / 便签编辑 / 导航搜索与内嵌浏览器：交给它们自己输入
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"DesktopPetCat") || !wcscmp(cls, L"WallMotionChrome")) return true;
    // 注意：WmDesktopWidget（小组件窗口）不是桌面输入目标——小组件展开后自带输入框/计算器/函数键盘，
    // 不能把按键抢去桌面搜索框；焦点在小组件上时一律交给小组件自己处理。
    if (!wcscmp(cls, L"WmDesktopWidget")) return false;
    return false;
}

// 桌面搜索框内联输入：前台是桌面/壁纸时，按键直接写进桌面上的搜索框胶囊
static volatile LONG g_sbDirtySeq = 0;   // 搜索框输入/状态变化序号（唤醒重绘）
static bool SearchBoxKeyProc(WPARAM wp, LPARAM lp)
{
    if (wp != WM_KEYDOWN && wp != WM_SYSKEYDOWN) return false;
    const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
    const bool focused = g.icons.SearchBoxFocused();
    // 小组件窗口在前台时绝不截获按键：否则计算器/函数输入/翻译/待办等输入框全都收不到字符
    {
        HWND fg = GetForegroundWindow();
        wchar_t fcls[64] = {};
        if (fg && fg != g.hwnd && GetClassNameW(fg, fcls, 64) && !wcscmp(fcls, L"WmDesktopWidget")) {
            if (focused) { g.icons.SetSearchBoxFocus(false); InterlockedIncrement(&g_sbDirtySeq); }
            return false;
        }
    }
    if (!focused && !DesktopTypingTarget()) return false;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt  = (GetKeyState(VK_MENU) & 0x8000) != 0;

    if (k->vkCode == VK_ESCAPE) {
        if (focused) { g.icons.SetSearchBoxFocus(false); return true; }
        return false;
    }
    if (focused && k->vkCode == VK_BACK) { g.icons.SearchBoxBackspace(); return true; }
    if (focused && k->vkCode == VK_RETURN) {
        const std::wstring q = g.icons.SearchBoxTakeQuery();
        dwsearch::OpenWindow(g.inst, q.empty() ? nullptr : q.c_str());
        return true;
    }
    if (focused && ctrl && k->vkCode == 'V') {
        if (OpenClipboard(g.hwnd)) {
            HANDLE h = GetClipboardData(CF_UNICODETEXT);
            if (h) {
                const wchar_t* txt = (const wchar_t*)GlobalLock(h);
                if (txt) { g.icons.SearchBoxPaste(txt); GlobalUnlock(h); }
            }
            CloseClipboard();
        }
        return true;
    }
    if (ctrl || alt) return false;
    if (k->vkCode == VK_SHIFT || k->vkCode == VK_LSHIFT || k->vkCode == VK_RSHIFT ||
        k->vkCode == VK_MENU || k->vkCode == VK_LMENU || k->vkCode == VK_RMENU ||
        k->vkCode == VK_LWIN || k->vkCode == VK_RWIN || k->vkCode == VK_CAPITAL ||
        k->vkCode == VK_NUMLOCK || k->vkCode == VK_SCROLL)
        return false;
    if (k->vkCode == VK_SPACE) {
        if (!focused) return false;          // 空白桌面按空格不唤起搜索
        g.icons.SearchBoxType(L' ');
        return true;
    }
    BYTE ks[256] = {};
    GetKeyboardState(ks);
    wchar_t buf[8] = {};
    const int n = ToUnicodeEx(k->vkCode, k->scanCode, ks, buf, 8, 0x4, GetKeyboardLayout(0));
    std::wstring s;
    for (int i = 0; i < n && i < 8; ++i)
        if (buf[i] >= 0x20 && buf[i] != 0x7F) s.push_back(buf[i]);
    if (s.empty()) return focused;           // 编辑中吞掉方向键等非字符键，避免触发桌面选择
    if (!focused) g.icons.SetSearchBoxFocus(true);
    for (wchar_t ch : s) g.icons.SearchBoxType(ch);
    return true;
}

static LRESULT CALLBACK LaunchpadKeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && !g.icons.LaunchpadOpen() && g.icons.SearchBoxOn() &&
        (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        if (SearchBoxKeyProc(wp, lp)) { InterlockedIncrement(&g_sbDirtySeq); return 1; }
    }
    if (code == HC_ACTION && g.icons.LaunchpadOpen()) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && k->vkCode == 'V') { LaunchpadPasteClipboard(); return 1; }
            if (ctrl) return CallNextHookEx(nullptr, code, wp, lp);
            if (k->vkCode == VK_BACK)   { g.icons.LaunchpadBackspace(); return 1; }
            if (k->vkCode == VK_RETURN) { g.icons.LaunchpadSubmit(); return 1; }
            if (k->vkCode == VK_ESCAPE || k->vkCode == VK_F10)
                return CallNextHookEx(nullptr, code, wp, lp);   // 关闭 / 热键交给主循环
            if (k->vkCode == VK_SPACE) { g.icons.LaunchpadType(L' '); return 1; }
            if (k->vkCode == VK_SHIFT || k->vkCode == VK_LSHIFT || k->vkCode == VK_RSHIFT ||
                k->vkCode == VK_MENU || k->vkCode == VK_LMENU || k->vkCode == VK_RMENU ||
                k->vkCode == VK_LWIN || k->vkCode == VK_RWIN || k->vkCode == VK_CAPITAL)
                return CallNextHookEx(nullptr, code, wp, lp);
            BYTE ks[256] = {};
            GetKeyboardState(ks);
            wchar_t buf[8] = {};
            const int n = ToUnicodeEx(k->vkCode, k->scanCode, ks, buf, 8, 0x4, GetKeyboardLayout(0));
            if (n > 0) {
                for (int i = 0; i < n && i < 8; ++i)
                    if (buf[i] >= 0x20 && buf[i] != 0x7F) g.icons.LaunchpadType(buf[i]);
            }
            return 1;   // 吞掉按键，避免同时在后面的窗口里打字
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static void SyncLaunchpadHook()
{
    // Launchpad 全屏面板打开期间隐藏所有桌面小组件，关闭后恢复：
    // 小组件是独立的桌面层窗口，始终压在壁纸/Chrome 全屏面板之上，会把全屏面板挡住。
    // 注意：小组件面板/壁纸面板（本程序普通弹窗）打开时不能隐藏——用户要一边看面板一边看桌面小组件。
    widgets::SetPanelHidden(g.icons.LaunchpadOpen());
    // Windows 真桌面模式下 Chrome 透明层平时位于图标宿主下方，启动台画在上面会被桌面壳/真图标压住
    // （表现为全屏面板不显示）。打开启动台时把 Chrome 层临时抬到桌面层最上方盖住整个桌面，
    // 关闭后恢复原来的桌面层位置（交互壁纸/壁纸选择器需要 Chrome 留在上方时不压回去）。
    static bool s_lpRaised = false;
    if (g.icons.LaunchpadOpen()) {
        if (chrome::Hwnd() && chrome::Visible()) {
            RaiseDesktopLayerWindow(chrome::Hwnd());
            s_lpRaised = true;
        }
    } else if (s_lpRaised) {
        s_lpRaised = false;
        if (chrome::Hwnd() && chrome::Visible() && !webwall::IsActive() && !wpgal::IsOpen())
            chrome::ReapplyZOrder();
    }
    const bool want = g.icons.LaunchpadOpen() || g.icons.SearchBoxOn();
    if (want && !g_lpHook)
        g_lpHook = SetWindowsHookExW(WH_KEYBOARD_LL, LaunchpadKeyProc, nullptr, 0);
    else if (!want && g_lpHook) {
        UnhookWindowsHookEx(g_lpHook);
        g_lpHook = nullptr;
    }
}

// 调试：把主窗口当前画面存成 BMP。同进程 PrintWindow 抓图，工具会话里也看得到
static void SaveWindowShot(const std::wstring& path)
{
    HWND hwnd = g.hwnd;
    if (!hwnd) return;
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int w = rc.right - rc.left, h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) return;

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;                  // top-down
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateDIBSection(screen, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    const BOOL ok = PrintWindow(hwnd, mem, PW_RENDERFULLCONTENT);
    SelectObject(mem, old);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    if (!ok || !bits) { DeleteObject(bmp); return; }

    FILE* f = _wfopen(path.c_str(), L"wb");
    if (f) {
        const int row = w * 4;
        BITMAPFILEHEADER fh = {};
        BITMAPINFOHEADER ih = bi.bmiHeader;
        ih.biHeight = h;                              // 文件里是自下而上
        fh.bfType = 0x4D42;
        fh.bfOffBits = sizeof(fh) + sizeof(ih);
        fh.bfSize = fh.bfOffBits + (DWORD)row * (DWORD)h;
        fwrite(&fh, sizeof(fh), 1, f);
        fwrite(&ih, sizeof(ih), 1, f);
        const BYTE* src = (const BYTE*)bits;
        for (int y = h - 1; y >= 0; --y) fwrite(src + (size_t)y * row, 1, (size_t)row, f);
        fclose(f);
    }
    DeleteObject(bmp);
}

// 全局滚轮监听（桌面图标覆盖层是点击穿透窗口，收不到 WM_MOUSEWHEEL，只能挂低级鼠标钩子）
static volatile LONG g_wheelAccum = 0;
static volatile LONG g_deskWatchDirty = 0;     // 桌面目录变化通知：后台线程置 1，主循环消费后清零
static volatile LONG g_hookClicks = 0;
static volatile LONG g_hookClickX = 0, g_hookClickY = 0;
static volatile LONG g_hookDownTick = 0;   // 钩子收到按下时的系统 tick（ms->time），用于双击判定与统计
static volatile LONG64 g_hookDownQpcUs = 0; // 钩子收到按下时的 QPC（微秒），用于亚毫秒延迟统计
// 左键按住 / 拖动状态（只观察，给“拖真图标到框上高亮”和“拖动期间暂停归属同步”用）
static volatile LONG g_lbDown = 0;             // 左键按下中
static volatile LONG g_lbDrag = 0;             // 按下后移动超过阈值 → 视为拖拽中
static volatile LONG g_lbDownX = 0, g_lbDownY = 0;   // 按下点（屏幕坐标）
static volatile LONG g_lbUpX = -1, g_lbUpY = -1;     // 最近一次左键松开点（屏幕坐标；-1=本次按下还没松手）
static volatile LONG g_lbCurX = 0, g_lbCurY = 0;     // 当前光标（屏幕坐标）
static volatile LONG g_dropCtrl = 0, g_dropShift = 0;   // 松手瞬间是否按着 Ctrl / Shift（决定复制还是移动）
// 真实桌面上的左/右键按住（Explorer 自己处理选择/框选/右键菜单，本程序不一定收到鼠标消息）
static bool AnyMouseButtonHeld()
{
    return ((GetAsyncKeyState(VK_LBUTTON) | GetAsyncKeyState(VK_RBUTTON) | GetAsyncKeyState(VK_MBUTTON)) & 0x8000) != 0;
}
static HHOOK g_wheelHook = nullptr;
static LRESULT CALLBACK WheelHookProc(int code, WPARAM wp, LPARAM lp);

// ---------------------------------------------------------------- 隐藏 / 显示全部图标（由右键菜单「隐藏桌面图标」切换）
static void ApplyDesktopIconsHidden(bool hide)
{
    g.icons.SetIconsHidden(hide);
    HWND lv = FindDesktopListView();
    if (lv) {
        if (g.icons.NativeDesktop()) {     // 真桌面：隐藏/恢复 explorer 真实图标列表
            ShowWindowAsync(lv, hide ? SW_HIDE : SW_SHOW);
            g_realLvHiddenByUs = hide;
        } else if (IsWindowVisible(lv)) {  // 覆盖层：真实图标列表始终隐藏（被壁纸盖住，防右键误命中）
            ShowWindowAsync(lv, SW_HIDE);
            g_realLvHiddenByUs = true;
        }
    }
    LogA(hide ? "desktop: icons hidden (menu)" : "desktop: icons shown (menu)");
}

// 点是否落在某个真桌面图标格上（explorer 图标比图标格小，按整格算更宽容、避免双击到图标边缘误触发）
static bool PointOnRealDesktopIcon(int sx, int sy)
{
    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts)) return false;
    HWND lv = FindDesktopListView();
    const LRESULT sp = lv ? LvSendTimeout(lv, LVM_GETITEMSPACING, 0, 0, 30) : 0;
    if (sp < 0) return false;
    int gw = (int)(sp & 0xFFFF), gh = (int)((sp >> 16) & 0xFFFF);
    if (gw < 48 || gw > 240) gw = 76;
    if (gh < 48 || gh > 260) gh = 101;
    for (size_t i = 0; i < pts.size(); ++i) {
        if (names[i].empty()) continue;
        if (sx >= pts[i].x && sx < pts[i].x + gw && sy >= pts[i].y && sy < pts[i].y + gh) return true;
    }
    return false;
}

// 输入唤醒：低级钩子收到离散输入时 SetEvent，主循环在等待帧预算/空闲时立刻醒来处理，
// 不再睡满一个帧周期（原来空闲 30fps 下点击最多要等 33ms 才被轮询到）。
static HANDLE g_uiWakeEv = nullptr;
static volatile LONG g_loopIdle = 0;      // 主循环处于空闲等待（此时鼠标移动也唤醒它切到交互帧率）
static inline void WakeUi() { if (g_uiWakeEv) SetEvent(g_uiWakeEv); }

// ---------------------------------------------------------------- 功能开关（六个功能各自独立启用 / 停用）
static void FeatureWallpaperSet(bool on)
{
    if (g.cfg.featWallpaper == on) return;
    g.cfg.featWallpaper = on;
    SaveConfig(g.cfgPath, g.cfg);
    if (on) {
        if (g.hwnd) EnterOverlay();
        if (g.icons.NativeDesktop() && g.cfg.featTidy) TidyRealDesktopIcons();
    } else {
        if (g_peek) TogglePeek(false);
        if (g.hwnd) ShowWindow(g.hwnd, SW_HIDE);
        // 自绘桌面覆盖模式：栅栏/图标会改画到 Chrome 透明层（系统壁纸透出），真实图标列表保持隐藏，
        // 否则会同时露出 explorer 图标和我们的自绘图标两套。其它模式恢复 explorer 原生图标。
        if (!TidyOnChromeOverlay()) RestoreRealDesktopIconList();
    }
    LogA(on ? "feature: wallpaper ON" : "feature: wallpaper OFF");
    WakeUi();
}

static void FeatureTransferSet(bool on)
{
    if (g.cfg.featTransfer == on) return;
    g.cfg.featTransfer = on;
    SaveConfig(g.cfgPath, g.cfg);
    if (!on) transfer::Shutdown();
    LogA(on ? "feature: transfer ON" : "feature: transfer OFF");
    WakeUi();
}

static void FeatureTidySet(bool on)
{
    if (g.cfg.featTidy == on) return;
    g.cfg.featTidy = on;
    SaveConfig(g.cfgPath, g.cfg);
    g.icons.SetTidyOn(on);
    if (on) {
        g.icons.SetNativeDesktop(g.cfg.nativeDesk && g.icons.Style() == 0);
        g.icons.Relayout();
        if (g.icons.NativeDesktop()) TidyRealDesktopIcons();
        // 从「关闭整理」的嵌入状态切回自绘覆盖桌面
        if (g.cfg.featWallpaper && g.embedded && !g.cfg.nativeDesk) EnterOverlay();
        if (!TidyOnChromeOverlay()) RestoreRealDesktopIconList();
    } else {
        if (g_peek) TogglePeek(false);
        g.icons.CloseLaunchpad();
        if (g.icons.IconsHidden()) ApplyDesktopIconsHidden(false);
        g.icons.SetIconsHidden(false);
        if (!g.icons.NativeDesktop()) RestoreRealDesktopIconList();
        // overlay 模式下壁纸窗口盖住了 explorer 图标：退到图标层之下，露出系统默认图标
        if (g.cfg.featWallpaper && !g.cfg.nativeDesk) EmbedWallpaperUnderIcons();
    }
    LogA(on ? "feature: tidy ON" : "feature: tidy OFF");
    WakeUi();
}

static void FeaturePetSet(bool on)
{
    if (g.cfg.featPet == on) return;
    g.cfg.featPet = on;
    SaveConfig(g.cfgPath, g.cfg);
    if (on) {
        pet::SetEnabled(true);
        // 桌面宠物是独立功能：即使动态壁纸已关闭，开启后也要立即把宠物带出来
        if (!pet::IsRunning()) LogA(pet::Start() ? "feature: pet start ok" : "feature: pet start FAILED");
    } else {
        pet::Stop();
        pet::SetEnabled(false);
    }
    LogA(on ? "feature: pet ON" : "feature: pet OFF");
    WakeUi();
}

// 桌宠右键菜单点了「退出」：把主程序功能菜单里的「桌面宠物」总开关同步关掉
static void PollPetExitRequest()
{
    if (!pet::ConsumeExitRequest()) return;
    LogA("pet: exit requested from pet menu");
    if (g.cfg.featPet) FeaturePetSet(false);
}

static void FeatureWidgetsSet(bool on)
{
    if (g.cfg.featWidgets == on) return;
    g.cfg.featWidgets = on;
    if (on) {
        SaveConfig(g.cfgPath, g.cfg);
        for (int i = 0; i < widgets::kWidgetCount; ++i)
            if (g.cfg.widgetsMask & (1 << i)) widgets::SetEnabled(i, true);
    } else {
        int mask = 0;
        for (int i = 0; i < widgets::kWidgetCount; ++i) if (widgets::IsEnabled(i)) mask |= (1 << i);
        g.cfg.widgetsMask = mask;
        SaveConfig(g.cfgPath, g.cfg);
        for (int i = 0; i < widgets::kWidgetCount; ++i) widgets::SetEnabled(i, false);
    }
    LogA(on ? "feature: widgets ON" : "feature: widgets OFF");
    WakeUi();
}

static void FeatureNavSet(bool on)
{
    if (g.cfg.featNav == on) return;
    g.cfg.featNav = on;
    SaveConfig(g.cfgPath, g.cfg);
    if (!on) nav::Close();
    else if (nav::IsPinned()) nav::Open();
    LogA(on ? "feature: nav ON" : "feature: nav OFF");
    WakeUi();
}
static volatile LONG g_layerFixReq = 0;
static volatile LONG g_clickLiftLeft = 0;   // 点击后连续校正桌面层 z 序的剩余次数（每 25ms 一次，共约 200ms）
static volatile LONG g_swallowLbUpAt = 0;   // 吃掉「桌面右键菜单·刷新」这次按下的配套松开事件
static volatile LONG g_softRefreshReq = 0;  // 1 = 桌面 F5，2 = 桌面右键菜单 刷新（键盘 E / 鼠标点击），3 = Win11 现代菜单 刷新
static bool DesktopContextMenuOpen();
static void ScheduleClickLayerLift() {
    // 80 次 × 25ms ≈ 2 秒：桌面右键「刷新」后 explorer 重排/抬起桌面壳可能持续一段时间，
    // 期间持续把小组件 / 固定网址导航压回桌面壳上方，避免刷新时闪隐藏
    InterlockedExchange(&g_clickLiftLeft, 80);
    SetTimer(nullptr, 0x51, 25, nullptr);
}

// Win10：点击桌面 / 桌面图标时 explorer 桌面壳会被激活并抬到最前，把小组件和网址导航盖住（看起来“点一下就隐藏一下”）。
// 在焦点事件回调里立刻把所有桌面层窗口异步插回桌面壳正上方（只挪 z 序，不动位置、不抢普通应用前台）。
static BOOL CALLBACK LiftDesktopLayerEnumProc(HWND w, LPARAM) {
    if (!w || !IsWindowVisible(w)) return TRUE;
    wchar_t cls[64] = {};
    if (!GetClassNameW(w, cls, 63)) return TRUE;
    if (wcscmp(cls, L"WmDesktopWidget") && wcscmp(cls, L"WmDesktopNav") &&
        wcscmp(cls, L"WmNoteEditHost") && wcscmp(cls, L"WallMotionChrome"))
        return TRUE;      // 桌宠 DesktopPetCat 不在这里处理：它由 pet::KeepOnDesktop 单独校正，且始终位于小组件上方
    // 功能弹窗/壁纸选择器展开时 Chrome 层是“普通浮动窗口”，不能被桌面点击校正重新压回桌面层；
    // 启动台全屏面板打开时 Chrome 层临时抬到桌面层最上方，同样不能在这里被压回图标宿主下面（否则面板瞬间消失）
    if (!wcscmp(cls, L"WallMotionChrome") && (wpgal::IsPanelActive() || g.icons.LaunchpadOpen())) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
    if (ex & WS_EX_TOPMOST) return TRUE;      // 未固定的置顶导航保持置顶
    HWND a = DesktopLayerAnchor(w);
    if (a == w) return TRUE;
    // 从钩子线程调用：SWP_ASYNCWINDOWPOS 投递到窗口线程，不阻塞、不跨线程 SendMessage
    SetWindowPos(w, a, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    return TRUE;
}

static void FastLiftDesktopLayer() {
    EnumWindows(LiftDesktopLayerEnumProc, 0);
    pet::KeepOnDesktop();     // 桌宠也在桌面层：刷新 / 桌面壳抬起时同步校正层级，避免闪隐藏
}

// Win10 桌面右键菜单是经典 #32768 菜单窗：用键盘 E 打开刷新已被 RefreshKeyProc 截下，
// 但用户用鼠标点「刷新(E)」时不会产生按键事件，explorer 会真的刷新桌面（抬起桌面壳 → 小组件闪一下被盖住）。
// 在低级鼠标钩子里认出光标正落在「刷新」菜单项上，吞掉这次点击并改走软刷新，explorer 完全不刷新。
static bool NameIsRefreshMenuItem(const wchar_t* s) {
    if (!s || !*s) return false;
    // OS 桌面菜单语言跟随 Windows，不跟随本程序界面语言：中英文/繁体都要认（不能只查 Tr 当前语言）
    if (wcsstr(s, L"刷新") || wcsstr(s, L"重新整理") || wcsstr(s, L"刷新屏幕")) return true;
    wchar_t low[128] = {};
    lstrcpynW(low, s, 128);
    CharLowerBuffW(low, lstrlenW(low));
    return wcsstr(low, L"refresh") != nullptr;
}

static bool NameIsAutoArrangeMenuItem(const wchar_t* s) {
    if (!s || !*s) return false;
    if (wcsstr(s, L"自动排列") || wcsstr(s, L"自動排列") || wcsstr(s, L"自動整列")) return true;
    wchar_t low[128] = {};
    lstrcpynW(low, s, 128);
    CharLowerBuffW(low, lstrlenW(low));
    return wcsstr(low, L"auto arrange") || wcsstr(low, L"autoarrange") || wcsstr(low, L"auto-arrange");
}

// 判断一个经典弹出菜单窗（#32768，含子菜单窗）是不是桌面右键菜单：
// 实测经典菜单窗 GW_OWNER 常为 0，不能靠属主窗判断；桌面右键菜单（含本程序 PostDesktopContextMenu
// 投递给 SHELLDLL_DefView 弹出的菜单）都跑在桌面列表同一线程，所以优先认线程一致；
// 其它窗口（Explorer 文件夹窗口、托盘等）只要是别的线程就排除，避免误吞它们的「刷新」。
static bool MenuWindowBelongsToDesktop(HWND menuWnd, HWND lv, DWORD deskTid, DWORD /*deskPid*/) {
    if (!menuWnd) return false;
    DWORD mpid = 0;
    const DWORD mtid = GetWindowThreadProcessId(menuWnd, &mpid);
    if (mtid && mtid == deskTid) return true;
    const HWND deskRoot = lv ? GetAncestor(lv, GA_ROOT) : nullptr;
    HWND w = menuWnd;
    for (int guard = 0; w && guard < 8; ++guard) {
        wchar_t cls[64] = {};
        if (!GetClassNameW(w, cls, 63)) break;
        if (!wcscmp(cls, L"#32768")) {
            HWND owner = GetWindow(w, GW_OWNER);
            if (!owner) break;
            w = owner;
            continue;
        }
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
            !wcscmp(cls, L"SHELLDLL_DefView") || !wcscmp(cls, L"SysListView32"))
            return true;
        if (w == lv || w == deskRoot) return true;
        if (deskRoot && GetAncestor(w, GA_ROOT) == deskRoot) return true;
        return false;
    }
    return false;
}

enum { DCMI_NONE = 0, DCMI_REFRESH = 1, DCMI_AUTOARRANGE = 2 };

// 在经典 #32768 弹出菜单窗里按屏幕坐标找命中的菜单项（只扫该窗自己的顶级项）。
// 关键点（实测 Win11 经典弹出菜单）：
//   1. 经典菜单弹出时 GetForegroundWindow() 往往还是属主窗口（Win10 桌面列表/Progman），
//      不是 #32768 菜单窗 —— 以前只认 fg 导致 Win10 点「刷新」/「自动排列图标」全部识别不到；
//   2. 子菜单（查看 → 自动排列图标）弹出的是另一个独立的 #32768 窗，它自己的 HMENU 就是子菜单，
//      直接枚举所有覆盖点击点、属主为 explorer 桌面进程的 #32768 窗即可命中，无需递归；
//   3. GetMenuItemRect 要传对应的菜单窗句柄（传 NULL 对子菜单窗取不到有效矩形）。
static int MatchClassicMenuItems(HWND menuWnd, HMENU hm, POINT pt, bool* checkedOut) {
    if (!menuWnd || !hm) return DCMI_NONE;
    const int n = GetMenuItemCount(hm);
    if (n <= 0 || n > 200) return DCMI_NONE;
    for (int i = 0; i < n; ++i) {
        if (GetSubMenu(hm, i)) continue;   // 子菜单项在它自己的弹出窗里匹配
        wchar_t txt[96] = {};
        if (GetMenuStringW(hm, i, txt, 95, MF_BYPOSITION) <= 0) continue;
        const bool refresh = NameIsRefreshMenuItem(txt);
        const bool autoArrange = !refresh && NameIsAutoArrangeMenuItem(txt);
        if (!refresh && !autoArrange) continue;
        RECT r = {};
        if (!GetMenuItemRect(menuWnd, hm, i, &r) || r.right <= r.left) {
            r = {};
            if (!GetMenuItemRect(nullptr, hm, i, &r)) continue;
        }
        if (!PtInRect(&r, pt)) continue;
        if (refresh) return DCMI_REFRESH;
        if (checkedOut) {
            const UINT st = GetMenuState(hm, i, MF_BYPOSITION);
            *checkedOut = (st != (UINT)-1) && ((st & MF_CHECKED) != 0);
        }
        return DCMI_AUTOARRANGE;
    }
    return DCMI_NONE;
}

struct ClassicMenuHitCtx {
    POINT pt;
    HWND lv;
    DWORD deskTid;
    DWORD deskPid;
    int result;
    bool checked;
    HWND menuWnd;
};

static BOOL CALLBACK ClassicMenuHitEnumProc(HWND h, LPARAM lp) {
    ClassicMenuHitCtx* c = (ClassicMenuHitCtx*)lp;
    if (!IsWindowVisible(h)) return TRUE;
    wchar_t cls[32] = {};
    if (!GetClassNameW(h, cls, 32) || wcscmp(cls, L"#32768") != 0) return TRUE;
    RECT wr = {};
    if (!GetWindowRect(h, &wr) || !PtInRect(&wr, c->pt)) return TRUE;
    if (!MenuWindowBelongsToDesktop(h, c->lv, c->deskTid, c->deskPid)) return TRUE;
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(h, 0x01E1 /* MN_GETHMENU */, 0, 0,
                             SMTO_ABORTIFHUNG | SMTO_BLOCK, 60, &res) || !res)
        return TRUE;
    bool chk = false;
    const int r = MatchClassicMenuItems(h, (HMENU)res, c->pt, &chk);
    if (r != DCMI_NONE) {
        c->result = r;
        c->checked = chk;
        c->menuWnd = h;
        return FALSE;
    }
    return TRUE;
}

static int DesktopClassicMenuItemAt(POINT pt, bool* checkedOut, HWND* menuWndOut = nullptr) {
    if (checkedOut) *checkedOut = false;
    if (menuWndOut) *menuWndOut = nullptr;
    HWND lv = FindDesktopListView();
    if (!lv) return DCMI_NONE;
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(lv, &pid);
    if (!tid) return DCMI_NONE;
    ClassicMenuHitCtx ctx = {};
    ctx.pt = pt;
    ctx.lv = lv;
    ctx.deskTid = tid;
    ctx.deskPid = pid;
    EnumWindows(ClassicMenuHitEnumProc, (LPARAM)&ctx);
    if (checkedOut) *checkedOut = ctx.checked;
    if (menuWndOut) *menuWndOut = ctx.menuWnd;
    return ctx.result;
}

// 是否存在可见的经典桌面右键菜单窗（#32768，通过属主链确认属于桌面）。
// 不依赖 GetForegroundWindow：经典菜单弹出时前台常是桌面列表/Progman 本身。
static HWND FindVisibleDesktopClassicMenu() {
    struct Ctx { HWND lv; DWORD tid; DWORD pid; HWND found; } c = { nullptr, 0, 0, nullptr };
    HWND lv = FindDesktopListView();
    if (!lv) return nullptr;
    c.lv = lv;
    c.tid = GetWindowThreadProcessId(lv, &c.pid);
    if (!c.tid) return nullptr;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        Ctx* cc = (Ctx*)lp;
        if (!IsWindowVisible(h)) return TRUE;
        wchar_t cls[32] = {};
        if (!GetClassNameW(h, cls, 32) || wcscmp(cls, L"#32768") != 0) return TRUE;
        RECT wr = {};
        if (!GetWindowRect(h, &wr) || wr.right <= wr.left || wr.bottom <= wr.top) return TRUE;
        if (!MenuWindowBelongsToDesktop(h, cc->lv, cc->tid, cc->pid)) return TRUE;
        cc->found = h;
        return FALSE;
    }, (LPARAM)&c);
    return c.found;
}


static volatile LONG g_desktopAutoArrangeReqAt = 0;   // 点击桌面菜单「自动排列图标」后的待应用时刻
static volatile LONG g_desktopAutoArrangeReqOn = -1;  // 目标勾选状态：0 关 / 1 开
static int g_syncAutoLastOn = -1;                     // SyncWindowsAutoArrange 上次看到的 Windows 勾选状态

// Win11（22H2+）桌面右键弹的是 XAML 现代菜单：顶层窗口是 XamlExplorerHostIslandWindow_WASDK /
// Xaml_WindowedPopupClass 等，不是经典 #32768 菜单窗，没有 HMENU 可读，PointOnDesktopRefreshItem
// 认不出「刷新」——用户点「刷新」只刷新了 explorer 自己的（隐藏的）桌面列表，我们的覆盖层布局
// 纹丝不动（空位还在）。
// 实测（Win11 25H2 26200）：菜单静止时 UIA 能枚举出每一项的名字和屏幕矩形（如 MenuItem「网络连接」），
// 但鼠标按下瞬间菜单项名字会变空，所以不能在点击当下去读。
// 做法：桌面右键弹出菜单后，后台线程等 XAML 菜单窗口出现，枚举它的 UIA 树，把名字含「刷新」那一项的
// 屏幕矩形记下来；低级鼠标钩子在 WM_LBUTTONDOWN 里比对坐标，命中就转成软刷新（重排桌面图标）。
static RECT g_win11RefreshRect = {};              // 菜单里「刷新」项的屏幕矩形
static volatile LONG g_win11RefreshRectTick = 0;  // 0 = 无有效矩形；否则是记录时的 tick
static RECT g_win11AutoRect = {};                 // 菜单里「自动排列图标」项的屏幕矩形（若已展开到可见）
static volatile LONG g_win11AutoRectTick = 0;
static volatile LONG g_win11AutoChecked = 0;      // 点击前该项是否勾选
static volatile LONG g_win11AutoCheckedKnown = 0;
static volatile LONG g_win11ScanBusy = 0;
static volatile LONG g_win11ScanPtX = 0;
static volatile LONG g_win11ScanPtY = 0;

struct Win11MenuScanCtx {
    LONG x, y;
    IUIAutomation* uia;
    bool found;
    RECT rc;
    bool autoFound;
    RECT autoRc;
    bool autoChecked;
    bool autoCheckedKnown;
};

static BOOL CALLBACK Win11MenuScanEnumProc(HWND h, LPARAM lp)
{
    Win11MenuScanCtx* c = (Win11MenuScanCtx*)lp;
    if (!IsWindowVisible(h)) return TRUE;
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 63);
    // Win11 25H2 实测：桌面现代菜单的宿主窗口是 Microsoft.UI.Content.PopupWindowSiteBridge（标题「主机弹出窗口」），
    // UIA 明细子树（MenuItem：查看/排序方式/刷新/…）就挂在这个窗口下；Win+X 等其它 XAML 弹窗是 Xaml* 类
    if (!wcsstr(cls, L"Xaml") && !wcsstr(cls, L"PopupWindowSiteBridge") &&
        wcscmp(cls, L"Windows.UI.Core.CoreWindow") != 0)
        return TRUE;
    RECT wr = {};
    if (!GetWindowRect(h, &wr)) return TRUE;
    if (wr.right - wr.left < 60 || wr.bottom - wr.top < 60) return TRUE;
    POINT pt = { c->x, c->y };
    // 主菜单弹在右键点附近；「查看」子菜单是紧挨主菜单弹出的另一个弹窗，不一定覆盖右键点，
    // 放宽到右键点周围 800px 内，才能扫到子菜单里的「自动排列图标」。
    if (wr.right < pt.x - 800 || wr.left > pt.x + 800 ||
        wr.bottom < pt.y - 800 || wr.top > pt.y + 800) return TRUE;
    IUIAutomationElement* root = nullptr;
    if (FAILED(c->uia->ElementFromHandle(h, &root)) || !root) return TRUE;
    IUIAutomationCondition* cond = nullptr;
    IUIAutomationElementArray* arr = nullptr;
    if (SUCCEEDED(c->uia->CreateTrueCondition(&cond)) && cond &&
        SUCCEEDED(root->FindAll(TreeScope_Descendants, cond, &arr)) && arr) {
        int n = 0;
        arr->get_Length(&n);
        RECT itemRc = {}, textRc = {};
        bool hasItem = false, hasText = false;
        for (int i = 0; i < n; ++i) {
            IUIAutomationElement* el = nullptr;
            if (FAILED(arr->GetElement(i, &el)) || !el) continue;
            BSTR nm = nullptr;
            if (SUCCEEDED(el->get_CurrentName(&nm)) && nm) {
                CONTROLTYPEID ct = 0;
                el->get_CurrentControlType(&ct);
                RECT br = {};
                const bool hasBr = SUCCEEDED(el->get_CurrentBoundingRectangle(&br)) &&
                                   br.right - br.left >= 8 && br.bottom - br.top >= 8;
                if (NameIsRefreshMenuItem(nm)) {
                    if (hasBr) {
                        if (ct == UIA_MenuItemControlTypeId) { itemRc = br; hasItem = true; }   // 整行
                        else { textRc = br; hasText = true; }                                 // 文字子块
                    }
                } else if (NameIsAutoArrangeMenuItem(nm)) {
                    if (hasBr) {
                        c->autoRc = br;
                        c->autoFound = true;
                        // 尽量读 TogglePattern 拿点击前勾选状态；读不到就在钩子里用本程序当前状态取反
                        IUnknown* pat = nullptr;
                        if (SUCCEEDED(el->GetCurrentPattern(UIA_TogglePatternId, &pat)) && pat) {
                            IUIAutomationTogglePattern* tp = nullptr;
                            if (SUCCEEDED(pat->QueryInterface(IID_IUIAutomationTogglePattern, (void**)&tp)) && tp) {
                                ToggleState ts = ToggleState_Off;
                                if (SUCCEEDED(tp->get_CurrentToggleState(&ts))) {
                                    c->autoChecked = (ts == ToggleState_On);
                                    c->autoCheckedKnown = true;
                                }
                                tp->Release();
                            }
                            pat->Release();
                        }
                    }
                }
            }
            if (nm) SysFreeString(nm);
            el->Release();
        }
        if (hasItem) { c->rc = itemRc; c->found = true; }
        else if (hasText) { c->rc = textRc; c->found = true; }
    }
    if (arr) arr->Release();
    if (cond) cond->Release();
    root->Release();
    return TRUE;
}

static DWORD WINAPI Win11RefreshScanThread(LPVOID)
{
    const LONG rx = InterlockedCompareExchange(&g_win11ScanPtX, 0, 0);
    const LONG ry = InterlockedCompareExchange(&g_win11ScanPtY, 0, 0);
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        IUIAutomation* uia = nullptr;
        if (SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_IUIAutomation, (void**)&uia)) && uia) {
            Win11MenuScanCtx ctx = {};
            ctx.x = rx; ctx.y = ry; ctx.uia = uia;
            bool refreshStored = false;
            // 「刷新」在主菜单弹出时就出现；「自动排列图标」要等用户展开「查看」子菜单后才出现，
            // 所以找到刷新后继续轻量轮询几秒等子菜单，扫到自动排列就退出。
            const DWORD startTick = GetTickCount();
            for (int attempt = 0; attempt < 48; ++attempt) {
                if (attempt) Sleep(refreshStored ? 220 : 110);
                if ((DWORD)(GetTickCount() - startTick) > 11000) break;
                ctx.found = false;
                ctx.autoFound = false;
                ctx.autoCheckedKnown = false;
                EnumWindows(Win11MenuScanEnumProc, (LPARAM)&ctx);
                if (ctx.found && !refreshStored) {
                    g_win11RefreshRect = ctx.rc;
                    InterlockedExchange(&g_win11RefreshRectTick, (LONG)GetTickCount());
                    refreshStored = true;
                    char b[160];
                    sprintf_s(b, sizeof(b), "win11 desktop menu: refresh item rect=(%ld,%ld)-(%ld,%ld)",
                              (long)ctx.rc.left, (long)ctx.rc.top, (long)ctx.rc.right, (long)ctx.rc.bottom);
                    LogA(b);
                }
                if (ctx.autoFound) {
                    g_win11AutoRect = ctx.autoRc;
                    InterlockedExchange(&g_win11AutoChecked, ctx.autoChecked ? 1 : 0);
                    InterlockedExchange(&g_win11AutoCheckedKnown, ctx.autoCheckedKnown ? 1 : 0);
                    InterlockedExchange(&g_win11AutoRectTick, (LONG)GetTickCount());
                    char b[160];
                    sprintf_s(b, sizeof(b), "win11 desktop menu: auto-arrange item rect=(%ld,%ld)-(%ld,%ld) checked=%d",
                              (long)ctx.autoRc.left, (long)ctx.autoRc.top, (long)ctx.autoRc.right, (long)ctx.autoRc.bottom,
                              ctx.autoChecked ? 1 : 0);
                    LogA(b);
                    break;
                }
            }
            if (!refreshStored) LogA("win11 desktop menu scan: refresh item not found");
            uia->Release();
        }
        CoUninitialize();
    }
    InterlockedExchange(&g_win11ScanBusy, 0);
    return 0;
}

// 桌面空白处右键弹出系统菜单后调用：后台线程把 Win11 现代菜单里「刷新」项的位置记下来
static void ScanWin11DesktopMenuRefresh(POINT screenPt)
{
    if (g.cfg.nativeDesk) return;   // 真桌面分层下被盖住的是 explorer 自己的真实图标列表
    if (InterlockedCompareExchange(&g_win11ScanBusy, 1, 0)) return;
    InterlockedExchange(&g_win11RefreshRectTick, 0);
    InterlockedExchange(&g_win11AutoRectTick, 0);
    InterlockedExchange(&g_win11AutoCheckedKnown, 0);
    InterlockedExchange(&g_win11ScanPtX, screenPt.x);
    InterlockedExchange(&g_win11ScanPtY, screenPt.y);
    HANDLE th = CreateThread(nullptr, 0, Win11RefreshScanThread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
    else InterlockedExchange(&g_win11ScanBusy, 0);
}

static void CALLBACK DesktopLayerEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                                           LONG, LONG, DWORD, DWORD) {
    if (event != EVENT_SYSTEM_FOREGROUND || !hwnd) return;
    wchar_t cls[64] = {};
    if (!GetClassNameW(hwnd, cls, 63)) return;
    const bool desk = !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
                      !wcscmp(cls, L"SysListView32") || !wcscmp(cls, L"SHELLDLL_DefView");
    const bool own = !wcscmp(cls, L"WmDesktopWidget") || !wcscmp(cls, L"WmDesktopNav") ||
                     !wcscmp(cls, L"WallMotionChrome") || !wcscmp(cls, L"WmNoteEditHost");
    if (!desk && !own) return;
    FastLiftDesktopLayer();
    InterlockedExchange(&g_layerFixReq, 1);
    WakeUi();
}

static LRESULT CALLBACK WakeKeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        // 原版图标右键菜单弹着时按 Esc：代为关掉（菜单不是真输入激活的，收不到 Esc）
        if (k->vkCode == VK_ESCAPE && InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) {
            InterlockedExchange(&g_nativeIconMenuDismissReq, 1);
            WakeUi();
        }
        // F2/F3/F4/F9/F10 等桌面热键随时唤醒；空闲时任何按键也唤醒（PollKeys 只看这一小撮键）
        if (k->vkCode == VK_F2 || k->vkCode == VK_F3 || k->vkCode == VK_F4 ||
            k->vkCode == VK_F9 || k->vkCode == VK_F10 || g_loopIdle) {
            InterlockedIncrement(&g_wkKey);
            WakeUi();
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static DWORD WINAPI MouseHookThread(LPVOID)
{
    // 独立线程安装低级鼠标钩子：钩子回调不经过主渲染线程，
    // 主线程再忙也不会拖慢系统鼠标/桌面操作。
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    g_wheelHook = SetWindowsHookExW(WH_MOUSE_LL, WheelHookProc, nullptr, 0);
    HHOOK wakeKeyHook = SetWindowsHookExW(WH_KEYBOARD_LL, WakeKeyProc, nullptr, 0);
    // 桌面壳被点击激活时（Win10）立即把小组件/网址导航重新放回桌面层，避免闪隐藏
    HWINEVENTHOOK layerEvHook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                                nullptr, DesktopLayerEventProc, 0, 0,
                                                WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (msg.hwnd == nullptr && msg.message == WM_TIMER && msg.wParam == 0x51) {
            // 点击后约 200ms 内每 25ms 校正一次：无论 explorer 是在按下还是松手后抬起桌面壳，
            // 都会立刻把小组件 / 固定网址导航放回桌面壳正上方（消除“点一下就隐藏一下”）
            FastLiftDesktopLayer();
            InterlockedExchange(&g_layerFixReq, 1);
            WakeUi();
            if (InterlockedDecrement(&g_clickLiftLeft) <= 0) {
                InterlockedExchange(&g_clickLiftLeft, 0);
                KillTimer(nullptr, 0x51);
            }
            continue;
        }
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    KillTimer(nullptr, 0x51);
    if (layerEvHook) UnhookWinEvent(layerEvHook);
    if (wakeKeyHook) UnhookWindowsHookEx(wakeKeyHook);
    if (g_wheelHook) { UnhookWindowsHookEx(g_wheelHook); g_wheelHook = nullptr; }
    return 0;
}

// 托盘菜单展开时，判断光标是否落在六个功能行之一；isPill = 落在左侧胶囊开关区
static bool HitTrayFeatureRow(POINT pt, UINT* outId, bool* isPill)
{
    // 用已捕获的一级菜单矩形与功能行矩形判定（不按类名枚举窗口：#32768 也可能是
    // 电脑工具 / 桌面整理的二级子菜单窗口，逐行偏移会误判成胶囊开关）
    if (!g_trayMenuRectOk || !PtInRect(&g_trayMenuRect, pt)) return false;
    const RECT wr = g_trayMenuRect;
    for (int i = 0; i < kFeatRowCount; ++i) {
        if (!g_featRowRectOk[i]) continue;
        const RECT& r = g_featRowRect[i];
        if (pt.y >= r.top && pt.y < r.bottom && pt.x >= wr.left + 2 && pt.x < wr.right - 2) {
            if (outId) *outId = (UINT)kFeatRows[i].id;
            if (isPill)
                *isPill = kFeatRows[i].hasSwitch && pt.x >= wr.left + 8 && pt.x < wr.left + 78;
            return true;
        }
    }
    // 「暂停壁纸动画」「开机启动」两行：整行都是一个开关（不属于 kFeatRows）
    if (g_pauseRowRectOk && PtInRect(&g_pauseRowRect, pt)) {
        if (outId) *outId = (UINT)IDM_PAUSE;
        if (isPill) *isPill = true;
        return true;
    }
    if (g_autoRowRectOk && PtInRect(&g_autoRowRect, pt)) {
        if (outId) *outId = (UINT)IDM_AUTOSTART;
        if (isPill) *isPill = true;
        return true;
    }
    // 桌面模式图标行：左半 = Windows 桌面，右半 = macOS 桌面
    if (InterlockedCompareExchange(&g_modeRowRectOk, 0, 0) && PtInRect(&g_modeRowRect, pt)) {
        if (outId) *outId = (pt.x < (g_modeRowRect.left + g_modeRowRect.right) / 2) ? IDM_MODE_WIN : IDM_MODE_MAC;
        if (isPill) *isPill = true;   // 复用胶囊分支：吞掉点击、发命令（模式切换后仍收起菜单）
        return true;
    }
    return false;
}
static LRESULT CALLBACK WheelHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;
        // 原版图标右键菜单（explorer 的 XAML 现代菜单）：点到菜单外面 / 滚轮 → 请求代为关掉（见 PollNativeIconMenu）
        if (InterlockedCompareExchange(&g_nativeIconMenuActive, 0, 0)) {
            if (wp == WM_LBUTTONDOWN || wp == WM_LBUTTONDBLCLK || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN) {
                if (!InterlockedCompareExchange(&g_nativeIconMenuRectOk, 0, 0) ||
                    !PtInRect(&g_nativeIconMenuRect, ms->pt)) {
                    InterlockedExchange(&g_nativeIconMenuDismissReq, 1);
                    WakeUi();
                }
            } else if (wp == WM_MOUSEWHEEL) {
                InterlockedExchange(&g_nativeIconMenuDismissReq, 1);
                WakeUi();
            }
        }
        if (wp == WM_MOUSEWHEEL) {
            InterlockedExchangeAdd(&g_wheelAccum, GET_WHEEL_DELTA_WPARAM(ms->mouseData));
            InterlockedIncrement(&g_wkOther);
            WakeUi();
        } else if (wp == WM_LBUTTONDOWN || wp == WM_LBUTTONDBLCLK) {
            // 托盘菜单功能行：左侧胶囊 = 切换功能开关（菜单保持展开、就地重绘 ON/OFF）；关闭态行的文字区 = 灰色不可点击（吞掉点击）
            if (InterlockedCompareExchange(&g_trayMenuOpen, 0, 0)) {
                UINT hitId = 0; bool inPill = false;
                if (HitTrayFeatureRow(ms->pt, &hitId, &inPill)) {
                    if (inPill) {
                        InterlockedExchange(&g_swallowLbUpAt, (LONG)GetTickCount());
                        if (g.trayHost) PostMessageW(g.trayHost, WM_COMMAND, (WPARAM)hitId, 0);
                        // 桌面模式（Windows/macOS）切换后照旧收起菜单；开关行（胶囊 / 暂停壁纸动画 / 开机启动）
                        // 切完不关菜单——菜单线程 WM_TIMER 会发现状态签名变了就地重绘成新的 ON/OFF
                        if (hitId == IDM_MODE_WIN || hitId == IDM_MODE_MAC) {
                            HWND mh = g_menuHostHwnd;
                            if (mh) PostMessageW(mh, WM_APP + 10, 0, 0);
                        }
                        {
                            char b[96] = {};
                            sprintf(b, "tray pill click: id=%u at (%ld,%ld)", hitId, (long)ms->pt.x, (long)ms->pt.y);
                            LogA(b);
                        }
                        return 1;
                    } else if (hitId && !FeatRowOn(hitId)) {
                        InterlockedExchange(&g_swallowLbUpAt, (LONG)GetTickCount());
                        return 1;   // 关闭态：分类灰色，点击无效
                    }
                }
            }
            // 鼠标点桌面右键菜单的「刷新」：触发软刷新，但**不吞这次点击**。
            // 1.3.9 在 Win10 上之所以正常，就是这种原生路径：点击交给 explorer 自己处理，
            // 菜单会随这次真实点击正常关闭并执行刷新；我们额外再做一次软刷新把自绘图标按模型重排。
            // 1.4.0 放宽菜单识别后把点击吞掉，导致 explorer 菜单收不到点击而一直停在屏幕上，
            // 同时残留菜单模态循环还会让「拖文件到回收站」等桌面拖放失效。
            bool classicAutoChecked = false;
            HWND classicMenuWnd = nullptr;
            const int classicItem = DesktopClassicMenuItemAt(ms->pt, &classicAutoChecked, &classicMenuWnd);
            if (classicItem == DCMI_REFRESH) {
                InterlockedExchange(&g_softRefreshReq, 2);
                LogA("desktop classic menu: refresh clicked -> soft refresh (click passed through)");
                // 点击照常交给 explorer 菜单：菜单自己收起并执行刷新，不再吞按下/松开
                FastLiftDesktopLayer();
                ScheduleClickLayerLift();
                InterlockedExchange(&g_layerFixReq, 1);
                WakeUi();
                return CallNextHookEx(nullptr, code, wp, lp);
            }
            if (classicItem == DCMI_AUTOARRANGE) {
                // Win10 经典桌面菜单「查看 → 自动排列图标」：不吞点击（让 explorer 同步它自己的勾选状态），
                // 记下点击后的目标状态，主循环立刻按目标状态重排（不依赖轮询 LVS_AUTOARRANGE 是否及时变化）
                InterlockedExchange(&g_desktopAutoArrangeReqOn, classicAutoChecked ? 0 : 1);
                InterlockedExchange(&g_desktopAutoArrangeReqAt, (LONG)GetTickCount() + 150);
                LogA(classicAutoChecked ? "desktop classic menu: auto-arrange -> OFF"
                                        : "desktop classic menu: auto-arrange -> ON");
                WakeUi();
            }
            // Win11 现代桌面右键菜单的「刷新」：菜单弹出时扫描线程已记下该项的屏幕矩形，这里比对点击坐标；
            // 不吞这次点击（让菜单正常关闭），只触发软刷新 → 重排桌面图标
            bool win11Handled = false;
            {
                const DWORD rt = (DWORD)InterlockedCompareExchange(&g_win11RefreshRectTick, 0, 0);
                if (rt && (DWORD)(GetTickCount() - rt) < 20000) {
                    RECT rc = g_win11RefreshRect;
                    if (PtInRect(&rc, ms->pt)) {
                        InterlockedExchange(&g_win11RefreshRectTick, 0);
                        InterlockedExchange(&g_win11AutoRectTick, 0);
                        LogA("win11 desktop menu: refresh clicked -> soft refresh");
                        InterlockedExchange(&g_softRefreshReq, 3);
                        FastLiftDesktopLayer();
                        ScheduleClickLayerLift();
                        InterlockedExchange(&g_layerFixReq, 1);
                        WakeUi();
                        win11Handled = true;
                    } else {
                        // 点到菜单别处 / 菜单外：菜单已关闭或点了别的项，这份矩形作废
                        InterlockedExchange(&g_win11RefreshRectTick, 0);
                    }
                }
                const DWORD at = (DWORD)InterlockedCompareExchange(&g_win11AutoRectTick, 0, 0);
                if (!win11Handled && at && (DWORD)(GetTickCount() - at) < 20000) {
                    RECT rc = g_win11AutoRect;
                    if (PtInRect(&rc, ms->pt)) {
                        const bool known = InterlockedCompareExchange(&g_win11AutoCheckedKnown, 0, 0) != 0;
                        const bool checked = known ? (InterlockedCompareExchange(&g_win11AutoChecked, 0, 0) != 0)
                                                   : g.icons.AutoArrange();
                        InterlockedExchange(&g_win11AutoRectTick, 0);
                        InterlockedExchange(&g_desktopAutoArrangeReqOn, checked ? 0 : 1);
                        InterlockedExchange(&g_desktopAutoArrangeReqAt, (LONG)GetTickCount() + 180);
                        LogA(checked ? "win11 desktop menu: auto-arrange -> OFF"
                                     : "win11 desktop menu: auto-arrange -> ON");
                        WakeUi();
                    } else {
                        InterlockedExchange(&g_win11AutoRectTick, 0);
                    }
                }
            }
            // Win10 点击桌面/图标会先把桌面壳激活抬起：点击当下立即把小组件/导航重新压回桌面壳之上
            FastLiftDesktopLayer();
            ScheduleClickLayerLift();
            InterlockedExchange(&g_layerFixReq, 1);
            // 低帧率下轮询可能漏掉快速点击：用低级钩子记下点击坐标
            InterlockedExchange(&g_hookClickX, ms->pt.x);
            InterlockedExchange(&g_hookClickY, ms->pt.y);
            InterlockedExchange(&g_hookDownTick, (LONG)ms->time);
            InterlockedExchange64(&g_hookDownQpcUs, (LONG64)(PerfNowMs() * 1000.0));
            InterlockedIncrement(&g_hookClicks);
            InterlockedExchange(&g_lbDown, 1);
            InterlockedExchange(&g_lbDrag, 0);
            InterlockedExchange(&g_lbUpX, -1);
            InterlockedExchange(&g_lbUpY, -1);
            InterlockedExchange(&g_lbDownX, ms->pt.x);
            InterlockedExchange(&g_lbDownY, ms->pt.y);
            InterlockedExchange(&g_lbCurX, ms->pt.x);
            InterlockedExchange(&g_lbCurY, ms->pt.y);
            InterlockedExchange(&g_dropCtrl, 0);
            InterlockedExchange(&g_dropShift, 0);
            InterlockedIncrement(&g_wkClick);
            WakeUi();                         // 点击立即唤醒主循环，不等帧预算睡完
        } else if (wp == WM_MOUSEMOVE) {
            if (g_lbDown) {
                InterlockedExchange(&g_lbCurX, ms->pt.x);
                InterlockedExchange(&g_lbCurY, ms->pt.y);
                if (!g_lbDrag && (labs(ms->pt.x - g_lbDownX) > 6 || labs(ms->pt.y - g_lbDownY) > 6))
                    InterlockedExchange(&g_lbDrag, 1);
            } else if (g_loopIdle) {
                InterlockedIncrement(&g_wkMove);
                WakeUi();                     // 空闲时鼠标一动力刻切到交互帧率
            }
        } else if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP || wp == WM_MBUTTONDOWN) {
            if (wp == WM_RBUTTONUP) { FastLiftDesktopLayer(); ScheduleClickLayerLift(); }
            InterlockedIncrement(&g_wkOther);
            WakeUi();
            // 光标在整理框内空白（非真图标）时吞掉右键：explorer 因此不弹系统桌面菜单，
            // 主循环只弹本程序格子菜单一份，不再两份叠加。真图标 / 桌面空白不吞，保持原生菜单。
            // 必须同时确认右键点处的顶层窗口确实是桌面/壁纸：如果格子被别的软件窗口盖住，
            // 右键属于上面的软件，绝不能吞掉或弹格子菜单（钩子线程里直接用 WindowFromPoint 判断，避免用过期标志）。
            if (wp != WM_MBUTTONDOWN && PointOnDesktopSurface(ms->pt) &&
                InterlockedCompareExchange(&g_rmbEatByFence, 0, 0)) {
                if (wp == WM_RBUTTONDOWN) {
                    InterlockedExchange(&g_rmbFenceX, ms->pt.x);
                    InterlockedExchange(&g_rmbFenceY, ms->pt.y);
                    InterlockedExchange(&g_rmbFenceClick, 1);
                }
                return 1;
            }
        } else if (wp == WM_LBUTTONUP) {
            {
                const DWORD t = (DWORD)InterlockedExchange(&g_swallowLbUpAt, 0);
                if (t && (DWORD)(GetTickCount() - t) < 900) return 1;   // 配套松开也吞掉，避免落到桌面变成一次空白点击
            }
            FastLiftDesktopLayer();         // 松手时桌面壳已激活完毕，立刻再校正一次层级
            ScheduleClickLayerLift();
            InterlockedExchange(&g_layerFixReq, 1);
            InterlockedExchange(&g_lbCurX, ms->pt.x);
            InterlockedExchange(&g_lbCurY, ms->pt.y);
            InterlockedExchange(&g_lbUpX, ms->pt.x);
            InterlockedExchange(&g_lbUpY, ms->pt.y);
            // 松手瞬间的修饰键：主循环晚几帧处理松手也能拿到「按住 Ctrl 复制 / Shift 移动」
            InterlockedExchange(&g_dropCtrl, (GetAsyncKeyState(VK_CONTROL) & 0x8000) ? 1 : 0);
            InterlockedExchange(&g_dropShift, (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1 : 0);
            InterlockedExchange(&g_lbDown, 0);
            InterlockedExchange(&g_lbDrag, 0);
            InterlockedIncrement(&g_wkClick);
            WakeUi();                         // 松手立即处理：投放/打开/双击不等下一帧
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// ---- 刷新拦截（对标 Fences / DeskGo 的处理方式）
// explorer 收到桌面「刷新」(F5 / 右键菜单 刷新(E)) 时会重排整桌图标（实测 2026-12-19 有 23 个框内图标
// 被成批冲出去）。这里用低级键盘钩子把桌面上的 F5、桌面右键菜单里的「刷新(E)」截下来，
// 换成我们自己的"软刷新"：重画 + 重扫桌面文件，一个图标位置都不动。

static bool WindowIsDesktopRoot(HWND w)
{
    if (!w) return false;
    wchar_t cls[32] = {};
    GetClassNameW(w, cls, 32);
    return !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"Progman");
}

static bool DesktopOwnsForeground()
{
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    if (WindowIsDesktopRoot(fg)) return true;
    wchar_t cls[32] = {};
    GetClassNameW(fg, cls, 32);
    return !wcscmp(cls, L"SysListView32") || !wcscmp(cls, L"SHELLDLL_DefView") ||
           !wcscmp(cls, L"WallMotionChrome") || !wcscmp(cls, L"WmDesktopWidget") ||
           !wcscmp(cls, L"DynamicWallpaperWnd");   // 自绘桌面模式下前台常是壁纸窗口本身
}

// 桌面右键菜单是否正开着：
//   1) Win10 / 经典菜单：存在属主为 explorer 桌面进程的可见 #32768 菜单窗即可
//      （经典菜单弹出时 GetForegroundWindow() 常是属主桌面窗，不是 #32768）；
//   2) 保留原有的前台 #32768 + 属主校验，覆盖个别非桌面进程窗口场景。
static bool DesktopContextMenuOpen()
{
    if (FindVisibleDesktopClassicMenu()) return true;
    HWND fg = GetForegroundWindow();
    if (!fg) return false;
    wchar_t cls[32] = {};
    GetClassNameW(fg, cls, 32);
    if (wcscmp(cls, L"#32768") != 0) return false;
    HWND lv = FindDesktopListView();
    if (!lv) return false;
    const HWND deskRoot = GetAncestor(lv, GA_ROOT);
    GUITHREADINFO gti = { sizeof(gti) };
    GetGUIThreadInfo(0, &gti);
    HWND owner = gti.hwndMenuOwner;
    if (!owner) owner = GetWindow(fg, GW_OWNER);        // 个别 Win10 版本拿不到 hwndMenuOwner
    if (!owner) return false;
    if (GetAncestor(owner, GA_ROOT) == deskRoot) return true;
    if (owner == lv || IsChild(owner, lv) || IsChild(deskRoot, owner) || IsChild(owner, deskRoot)) return true;
    // Win10 桌面右键菜单的 owner 有时直接是 Progman / WorkerW 或其子窗
    wchar_t oc[32] = {};
    GetClassNameW(owner, oc, 32);
    if (!wcscmp(oc, L"Progman") || !wcscmp(oc, L"WorkerW") || !wcscmp(oc, L"SysListView32")) return true;
    return false;
}

static LRESULT CALLBACK RefreshKeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        const bool mod = (GetKeyState(VK_CONTROL) & 0x8000) || (GetKeyState(VK_MENU) & 0x8000) ||
                         (GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000);
        if (!mod && k->vkCode == VK_F5 && DesktopOwnsForeground()) {
            InterlockedExchange(&g_softRefreshReq, 1);
            InterlockedExchange(&g_layerFixReq, 1);
            FastLiftDesktopLayer();
            return 1;
        }
        if (!mod && k->vkCode == 'E' && DesktopContextMenuOpen()) {
            InterlockedExchange(&g_softRefreshReq, 2);
            return 1;
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static HHOOK g_refreshHook = nullptr;
static void EnsureDesktopLayerWindows()
{
    widgets::SyncFenceAttachments();
    widgets::EnsureLayer();
    nav::EnsureLayer();
}

static void SyncRefreshHook()
{
    // Windows 风格桌面（真图标/自绘都算）都挂钩：F5 和右键菜单刷新统一走本程序的软刷新，
    // 不让 explorer 自己去刷新桌面（explorer 刷新会抬起桌面壳 → 壁纸/小组件被盖一下又回来，看着就是“跳动”）
    const bool want = g.icons.Style() == 0 && !g.icons.LaunchpadOpen();
    if (want && !g_refreshHook)
        g_refreshHook = SetWindowsHookExW(WH_KEYBOARD_LL, RefreshKeyProc, nullptr, 0);
    else if (!want && g_refreshHook) {
        UnhookWindowsHookEx(g_refreshHook);
        g_refreshHook = nullptr;
    }
}

static void SoftDesktopRefresh(const char* why)
{
    char b[192];
    sprintf(b, "soft refresh (%s): rescan + force reflow/sort, redraw", why);
    LogA(b);
    FastLiftDesktopLayer();          // 软刷新全程：小组件 / 网址导航始终保持在桌面壳之上
    HWND lv = FindDesktopListView();
    if (lv) {
        // 跨进程 UpdateWindow 会等 explorer 处理 WM_PAINT：explorer 忙/卡时会把本程序主循环一起拖死；
        // 只异步标脏即可，真实图标位置随后用 LVM_SETITEMPOSITION（带超时）摆过去。
        InvalidateRect(lv, nullptr, FALSE);
    }
    // 重扫桌面文件；Refresh 内部会强制按排序键重排所有格子与散放图标（manual refresh）
    g.icons.Refresh(g.renderer.Device(), g.width, g.height);
    g.icons.SyncCheck();
    if (g.cfg.nativeDesk && g.icons.NativeDesktop()) {
        // 真桌面模式：Refresh 只改模型，必须立刻把真图标摆过去；即使 Windows「自动排列」仍勾着也先关再排
        TidyRealDesktopIcons();
    }
    EnsureDesktopLayerWindows();   // 软刷新后把小组件 / 网址导航重新贴回桌面层，不重建、不改位置
}

// ---------------------------------------------------------------- 刷新率 / 场景缓存 / 输入唤醒等待
static int DisplayRefreshHz()
{
    static int cached = 0;
    if (cached > 0) return cached;
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    int hz = 60;
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency >= 30)
        hz = (int)dm.dmDisplayFrequency;
    if (hz < 30) hz = 60;
    if (hz > 240) hz = 240;
    cached = hz;
    return cached;
}

static double g_lastSceneRenderMs = -1.0;   // 上次真正渲染场景的时间（PerfNowMs）
static float  g_sceneDtAccum = 0.0f;        // 两次场景渲染之间累积的时间，交给场景 Update 保持动画速度
static int    g_cacheSceneIdx = -1;
static int    g_cacheW = 0, g_cacheH = 0;

// 场景目标帧率：视频壁纸的源帧率高于配置 fps 时（如 60fps 视频），自动跟上源帧率，
// 否则 30fps 渲染会把 60fps 视频均匀抽掉一半帧，看起来发顿。
static int EffectiveSceneFps()
{
    int fps = std::min(165, std::max(15, g.cfg.fps));
    if (g.sceneIndex == 2 && g_videoScene && g_videoScene->IsOpen()) {
        const double vf = g_videoScene->SourceFps();
        if (vf > fps + 1.0) {
            int want = (int)llround(vf);
            if (want > 120) want = 120;
            if (want > fps) fps = want;
        }
    }
    return fps;
}

// 场景此刻是否该重新渲染：静态壁纸（图片 / 本机壁纸）缓存后每 2 秒复查一次（跟随系统壁纸变化）；
// 动态壁纸按配置 fps 更新；尺寸/场景切换立即失效缓存。
static bool SceneDueNow(double nowMs, bool& animated)
{
    Scene* sc = CurrentScene();
    animated = sc ? sc->IsAnimated() : false;
    if (g_cacheSceneIdx != g.sceneIndex || g_cacheW != g.width || g_cacheH != g.height) {
        g_cacheSceneIdx = g.sceneIndex;
        g_cacheW = g.width;
        g_cacheH = g.height;
        g.renderer.InvalidateSceneCache();
        g_lastSceneRenderMs = -1.0;
    }
    if (!g.renderer.SceneCacheValid() || g_lastSceneRenderMs <= 0.0) return true;
    const int fps = EffectiveSceneFps();
    const double interval = animated ? (1000.0 / (double)fps) : 2000.0;
    return (nowMs - g_lastSceneRenderMs) >= interval - 0.5;
}

// 高精度等待：睡满 seconds，或输入事件（点击/按键/空闲时鼠标移动）到达时立刻返回 true
static bool WaitLoop(double seconds)
{
    if (seconds < 0.0005) seconds = 0.0005;
    if (seconds > 0.2) seconds = 0.2;
    HANDLE ev = g_uiWakeEv;
    if (ev && WaitForSingleObject(ev, 0) == WAIT_OBJECT_0) return true;
    static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
                                                  CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_ALL_ACCESS);
    HANDLE hs[2];
    DWORD n = 0;
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(seconds * 10000000.0);
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) hs[n++] = timer;
    }
    if (ev) hs[n++] = ev;
    if (n == 0) { Sleep((DWORD)(seconds * 1000.0)); return false; }
    const DWORD ms = (DWORD)(seconds * 1000.0) + 20;
    const DWORD r = MsgWaitForMultipleObjectsEx(n, hs, ms, QS_ALLINPUT, 0);
    if (ev && r == WAIT_OBJECT_0 + (n - 1)) return true;   // 事件在数组末尾
    return false;
}

// 鲸鱼娘捣蛋（真桌面模式）：把模型上的捣蛋偏移直接写进 explorer 真实图标位置
static void ApplyPrankToRealDesktop(int onlyIdx = -1)
{
    HWND lv = FindDesktopListView();
    if (!lv) return;
    std::vector<std::wstring> names;
    if (!LvReadItems(names, nullptr) || names.empty()) return;
    const int cnt = g.icons.Count();
    for (int i = 0; i < cnt; ++i) {
        if (onlyIdx >= 0 && i != onlyIdx) continue;
        const float dx = g.icons.PrankTargetX(i), dy = g.icons.PrankTargetY(i);
        if (dx == 0.0f && dy == 0.0f && onlyIdx < 0) continue;
        const std::wstring nm = g.icons.ItemName(i);
        if (nm.empty()) continue;
        int hit = -1;
        for (size_t k = 0; k < names.size(); ++k) if (names[k] == nm) { hit = (int)k; break; }
        if (hit < 0) continue;
        LONG nx = (LONG)llround(g.icons.ItemX(i) + dx), ny = (LONG)llround(g.icons.ItemY(i) + dy);
        if (nx < 0) nx = 0;
        if (ny < 0) ny = 0;
        LvSendTimeout(lv, LVM_SETITEMPOSITION, (WPARAM)hit, MAKELPARAM((short)nx, (short)ny), 60);
    }
}

// 鲸鱼娘·全屏溜达：把当前可被踢的图标（屏幕坐标）定期同步给宠物线程（约 150ms 一次）
static void SyncPrankIconTargets()
{
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (now - last < 150) return;
    last = now;
    std::vector<pet::PrankIconInfo> list;
    const bool visible = g.cfg.featTidy && !g.icons.IconsHidden() && !g.icons.LaunchpadOpen();
    // 一直同步（即使关闭捣蛋）：小鲸鱼 5 分钟轮换整理时需要知道哪些图标被踢乱、位置在哪
    if (visible) {
        const int n = g.icons.Count();
        list.reserve((size_t)n);
        for (int i = 0; i < n; ++i) {
            if (!g.icons.PrankIconKickable(i)) continue;
            pet::PrankIconInfo info;
            info.index = i;
            info.cx = g.icons.PrankIconCenterX(i);
            info.cy = g.icons.PrankIconCenterY(i);
            info.kicked = g.icons.PrankItemKicked(i);
            list.push_back(info);
        }
    }
    pet::SetIconTargets(list);
}

// 鲸鱼娘捣蛋：每帧取走宠物线程投递的动作（踢飞指定图标 / 复原），作用到桌面图标
static void ApplyPetPrank()
{
    const pet::PrankCommand cmd = pet::PrankPoll();
    if (cmd.action == pet::PRANK_NONE) return;
    const bool nativeReal = g.cfg.featTidy && g.cfg.nativeDesk;
    if (cmd.action == pet::PRANK_KICK_AT) {
        if (cmd.index < 0 || !g.icons.PrankKickAt(cmd.index, cmd.dirX, cmd.dirY)) return;
        if (nativeReal) ApplyPrankToRealDesktop();
    } else if (cmd.action == pet::PRANK_RESTORE) {
        if (nativeReal) { g.icons.PrankClear(); TidyRealDesktopIcons(); }
        else g.icons.PrankRestore();
    } else if (cmd.action == pet::PRANK_RESTORE_ONE) {
        if (cmd.index >= 0 && g.icons.PrankRestoreAt(cmd.index)) {
            if (nativeReal) ApplyPrankToRealDesktop(cmd.index);
        }
    }
}

static void Frame(float dt, bool renderFrame)
{
    g_perfSceneMs = g_perfIconsMs = g_perfPresentMs = 0.0;
    g_perfClickDetectMs = g_perfClickFullMs = -1.0;
    g_clickDownMs = -1.0;
    g_clickEvTick = 0;
    g.renderer.ResetDrawCalls();
    g_sceneDtAccum += dt;
    if (g_sceneDtAccum > 0.25f) g_sceneDtAccum = 0.25f;
    UpdateMouse();
    ApplyPetPrank();
    PollPetExitRequest();
    SyncPrankIconTargets();
    GuardRealDesktopIconList();
    PollNativeIconMenu();
    PollShellNewInlineRename();
    SyncChromeLayer();
    UpdateChromeHotRects();
    if (webwall::IsActive() && chrome::Hwnd()) {
        static DWORD s_wwGuardTick = 0;
        const DWORD wwNow = GetTickCount();
        if (wwNow - s_wwGuardTick >= 150) {
            s_wwGuardTick = wwNow;
            if (ChromeUnderDesktopShell()) PlaceDesktopLayerWindow(chrome::Hwnd());
        }
        webwall::KeepBelowChrome(chrome::Hwnd());
    }
    if (webwall::IsActive() && webwall::HasError()) {
        LogA("interactive wallpaper failed (WebView2 unavailable or page load error) -> fallback scene 0");
        webwall::Hide();
        g.sceneIndex = 0;
        g.cfg.scene = 0;
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        SyncChromeLayer();
    }

    // 刷新拦截：桌面 F5 / 右键菜单「刷新(E)」→ 软刷新（强制重排图标）
    {
        SyncRefreshHook();
        const LONG req = InterlockedExchange(&g_softRefreshReq, 0);
        if (req) {
            // req==2 经典菜单「刷新」：点击已原样交给 explorer，菜单会自己正常关闭，这里只做软刷新；
            // req==3（Win11 现代菜单点了刷新）：菜单已随点击关闭，不再发 ESC/CANCELMODE
            SoftDesktopRefresh(req == 1 ? "F5" : (req == 3 ? "win11 menu refresh" : "menu refresh"));
        }
        // 桌面菜单点了「自动排列图标」：稍等 explorer 关菜单/更新完状态，再按目标状态重排（Win10/Win11 通用）
        {
            const LONG at = InterlockedCompareExchange(&g_desktopAutoArrangeReqAt, 0, 0);
            if (at && (LONG)(GetTickCount() - (DWORD)at) >= 0) {
                const int wantOn = (int)InterlockedExchange(&g_desktopAutoArrangeReqOn, -1);
                InterlockedExchange(&g_desktopAutoArrangeReqAt, 0);
                if (wantOn >= 0) {
                    g_syncAutoLastOn = wantOn;
                    g.icons.SetAutoArrange(wantOn != 0);
                    if (wantOn) g.icons.AutoArrangeAll();
                    g.icons.SaveMap();
                    LogA(wantOn ? "auto-arrange: applied ON (menu) -> reflow all"
                                : "auto-arrange: applied OFF (menu)");
                    FastLiftDesktopLayer();
                    InterlockedExchange(&g_layerFixReq, 1);
                    WakeUi();
                }
            }
        }
        // 桌面刷新 / 点击激活 / Explorer 重启后：守住小组件和网址导航的桌面层 z 序（不重建窗口、不动位置）
        widgets::SyncFenceAttachments();      // 每帧同步贴边小组件，拖动/缩放格子时平滑联动
        if (InterlockedExchange(&g_layerFixReq, 0)) EnsureDesktopLayerWindows();
        static DWORD lastLayerGuard = 0;
        const DWORD lgNow = GetTickCount();
        if (lgNow - lastLayerGuard >= 150) {
            lastLayerGuard = lgNow;
            EnsureDesktopLayerWindows();
        }
    }

    // 真图标拖拽：从某个真图标格上按下并拖动时，光标悬停在哪个可见格子上就高亮哪个（投放目标提示）
    {
        static bool wasDrag = false, dragFromIcon = false;
        const bool dragging = g_lbDown && g_lbDrag;
        if (dragging && !wasDrag) dragFromIcon = PointOnRealDesktopIcon((int)g_lbDownX, (int)g_lbDownY);
        if (!dragging) dragFromIcon = false;
        wasDrag = dragging;
        int hi = -1;
        if (dragging && dragFromIcon && g.icons.NativeDesktop() && g.icons.Style() == 0 &&
            !g.icons.LaunchpadOpen() && !g.icons.IconsHidden()) {
            const int fi = g.icons.FenceAt((float)g_lbCurX, (float)g_lbCurY);
            if (fi >= 0 && g.icons.FenceVisible(fi)) hi = fi;
        } else if (!g.cfg.nativeDesk && g.dragIdx >= 0 && g.mouseDown &&
                   !g.icons.LaunchpadOpen() && !g.icons.IconsHidden() && g.icons.Style() == 0) {
            // 自绘桌面拖图标：悬停到可见整理框上也高亮，松手即归入该框
            const int fi = g.icons.FenceAt((float)g.mousePos.x, (float)g.mousePos.y);
            if (fi >= 0 && g.icons.FenceVisible(fi)) hi = fi;
        }
        g.icons.SetDropHighlight(hi);
    }

    // 真桌面归属同步：每 2s 看一眼图标位置，拖进/拖出框后自动认领（Fences 语义）
    // 2026-12-19 改用跨进程 LVM_GETITEMPOSITION 读真图标位置（和 Tidy 同一套，已验证可靠）。
    // 保护条件：拖动栅栏期间、按住鼠标期间（用户正选择/拉框/右键）不采样、不跨进程读 ListView。
    if (g.cfg.nativeDesk && g.cfg.featTidy) {
        // 真桌面守护：700ms 盯一次 explorer 的「自动排列图标」，用户一点就关掉并把图标摆回框里
        {
            static DWORD lastGuard = 0;
            const DWORD gnow = GetTickCount();
            if (gnow - lastGuard > 700 && !AnyMouseButtonHeld()) { lastGuard = gnow; GuardExplorerAutoArrange(); }
        }
        // 任何布局重算（格子拖动/缩放、自动排列、格网刷新、整理）改了模型坐标后，都要尽快把真图标摆过去；
        // 不能等下一次用户操作，否则模型与真实桌面脱节（看起来就是图标排列错乱）
        if (g.icons.LayoutDirty()) {
            static DWORD lastLayoutTidy = 0;
            const DWORD lt = GetTickCount();
            if (lt - lastLayoutTidy > 120 && g.time > 1.0f &&
                g.fenceIdx < 0 && !g.mouseDown && !AnyMouseButtonHeld() &&
                g.icons.NewAutoCount() == 0 &&
                !ExplorerAutoArrangeRecovering()) {
                lastLayoutTidy = lt;
                g.icons.ClearLayoutDirty();
                TidyRealDesktopIcons();
            }
        }
        // 自动排列守护：用户点了「自动排列图标」后（AutoArrange()==true），explorer 在视图刷新 /
        // SetCurrentFolderFlags 异步生效时，会从注册表 Bag\IconLayouts 里把旧布局恢复回来，
        // 把真图标悄悄挪回旧位置——表现就是第一列顶部空出一截（实测 2026-12-22）。
        // 定期核对真图标位置与模型目标，发现漂移就静默补摆一次（用户正在拖动/选择时不抢）。
        {
            static DWORD lastAutoWatch = 0;
            const DWORD wnow = GetTickCount();
            if (wnow - lastAutoWatch > 2500) {
                lastAutoWatch = wnow;
                if (g.icons.AutoArrange() && g.icons.Style() == 0 && g.time > 2.0f &&
                    !g.icons.LaunchpadOpen() && !g.icons.IconsHidden() &&
                    g.fenceIdx < 0 && !g.mouseDown && !AnyMouseButtonHeld() &&
                    g.icons.NewAutoCount() == 0 && !g.icons.PrankHasAny() && !ExplorerAutoArrangeRecovering())
                    MaintainAutoArrangeLayout();
            }
        }
        static DWORD lastSync = 0;
        const DWORD nowTick = GetTickCount();
        if (nowTick - lastSync > 2000) {
            lastSync = nowTick;
            if (g.time > 5.0f && !g.icons.LaunchpadOpen() && g.fenceIdx < 0 && !g.mouseDown &&
                !AnyMouseButtonHeld() &&
                g.icons.NewAutoCount() == 0 && // 有刚出现的新文件还没摆进框：先别采样，否则会被误判成散放
                !g.icons.PrankHasAny() && // 图标正被鲸鱼娘弄乱：位置不是用户拖的，等复原后再采样
                !ExplorerAutoArrangeRecovering()) // 系统自动排列被打开/还没摆回原样：这不是用户拖的，不采样
                SyncFenceMembershipFromDesktop();
        }
    } else if (g.cfg.featTidy) {
        // 自绘桌面（覆盖层）：350ms 对一次 Windows 菜单「自动排列图标」勾选状态，
        // 勾上就把每个整理格子 + 桌面散放图标自动排齐（并持续保持）
        static DWORD lastAutoChk = 0;
        const DWORD anow = GetTickCount();
        if (anow - lastAutoChk > 350) { lastAutoChk = anow; SyncWindowsAutoArrange(); }
    }
    if (g_dragTestOnce && g.time > 6.0f) {     // 调试：把散放图标搬进框，验证同步
        g_dragTestOnce = false;
        MoveOneIconForTest();
    }
    if (g_lvProbeOnce && g.time > 1.5f) {      // 调试：只读探测桌面列表视图的真实图标坐标
        g_lvProbeOnce = false;
        ProbeDesktopListView();
    }
    if (g.newFenceAtStart && g.time > 1.0f) {
        g.newFenceAtStart = false;
        POINT cp = {};
        GetCursorPos(&cp);
        g.icons.AddFenceAt((float)cp.x, (float)cp.y);
    }
    if (g.startToolAction > 0 && g.time > 0.9f) {
        const int act = g.startToolAction;
        g.startToolAction = 0;
        if (act == 1) widgets::TriggerScreenshot();
        else if (act == 2) {
            if (!g.cfg.featWidgets) FeatureWidgetsSet(true);
            widgets::AddNote();
        }
    }

    {
        const LONG wd = InterlockedExchange(&g_wheelAccum, 0);
        if (wpgal::IsPanelActive()) {
            if (wd != 0) wpgal::Wheel((int)wd);
        } else if (wd != 0 && webwall::IsActive() &&
                   WebWallCursorOverInteractive(g.mousePos.x, g.mousePos.y)) {
            webwall::Wheel((int)wd);
        } else if (wd != 0 && g.overWallpaper && !g.icons.LaunchpadOpen()) {
            g.icons.WheelAt((float)g.mousePos.x, (float)g.mousePos.y, (int)wd);
        }
    }
    // 桌面文件变化同步：目录变化事件触发（约 150ms 静默防抖），另以 350ms/900ms 周期兜底轮询
    // 鼠标按住/拖动期间完全暂停同步，避免在用户选择图标时重建桌面或跨进程打扰 Explorer
    {
        static DWORD s_lastDeskSync = 0, s_deskDirtyAt = 0;
        const DWORD nowD = GetTickCount();
        if (InterlockedExchange(&g_deskWatchDirty, 0)) s_deskDirtyAt = nowD;
        const bool idleInput = !g.mouseDown && g_lbDown == 0 && g.fenceIdx < 0 && g.dragIdx < 0 &&
                               !g.icons.DockDragActive() && !g.icons.MarqueeActive() &&
                               !AnyMouseButtonHeld();
        const bool dirtyReady = s_deskDirtyAt && (nowD - s_deskDirtyAt >= 150);
        const bool pollDue = (nowD - s_lastDeskSync >= (idleInput ? 500 : 900));
        // 正在持续写入（大文件复制）时不走周期轮询，等目录事件安静下来再由稳定签名确认刷新
        if (idleInput && (dirtyReady || (!s_deskDirtyAt && pollDue))) {
            s_lastDeskSync = nowD;
            s_deskDirtyAt = 0;
            g.icons.SyncCheck();
        }
    }
    // 新文件同步（真桌面模式）：新出现的文件/图标在模型里已追加到桌面图标最后一个位置，
    // 这里等 Explorer 列表视图里也出现该图标后立刻把它摆到目标位置并写回 icons.ini（不动其它已有图标）。
    if (g.cfg.nativeDesk && g.icons.Style() == 0 && g.icons.NewAutoCount() > 0 && g.time > 5.0f &&
        !g.icons.LaunchpadOpen() && !g.icons.IconsHidden() && g.fenceIdx < 0 && !g.mouseDown &&
        g_lbDown == 0 && !AnyMouseButtonHeld()) {
        static DWORD s_waitStart = 0, s_lastTry = 0;
        const DWORD nowA = GetTickCount();
        if (!s_waitStart) s_waitStart = nowA;
        if (nowA - s_waitStart > 15000) {
            LogA("native auto-file: waiting listview timeout, continue with desktop sync");
            g.icons.ClearNewAuto();
            s_waitStart = 0; s_lastTry = 0;
        } else if (nowA - s_lastTry >= 250) {
            // 轻量检查：只发一条 LVM_GETITEMCOUNT，不再每 90ms 全量跨进程读取所有图标名称
            HWND lv = FindDesktopListView();
            const LRESULT cnt = lv ? LvSendTimeout(lv, LVM_GETITEMCOUNT, 0, 0, 25) : -1;
            if (cnt >= g.icons.RealCount()) {
                s_lastTry = nowA;
                if (TidyRealDesktopIcons()) {
                    g.icons.SaveMap();
                    g.icons.ClearNewAuto();
                    LogA("native new item placed at end");
                    s_waitStart = 0; s_lastTry = 0;
                }
            }
        }
    }
    HandleHotkeys();
    SyncLaunchpadHook();
    {   // 搜索框编辑中：点了别处（任何窗口）或切走前台就退出编辑
        static HWND s_sbFocusFg = nullptr;
        if (g.icons.SearchBoxFocused()) {
            HWND fg = GetForegroundWindow();
            if (!s_sbFocusFg) s_sbFocusFg = fg;
            else if (fg != s_sbFocusFg) {
                if (!DesktopTypingTarget()) {
                    g.icons.SetSearchBoxFocus(false);
                    InterlockedIncrement(&g_sbDirtySeq);
                }
                s_sbFocusFg = fg;
            }
        } else s_sbFocusFg = nullptr;
    }
    if (!g.running) return;

    // 调试：--shot-bar 运行 2 秒后把菜单栏画面存成 build\bar_shot.bmp 再退出
    if (g.shotBar) {
        static int shotStep = 0;
        if (shotStep == 0 && g.time > 2.0f) {
            const std::wstring p = JoinPath(ExeDir(), L"bar_shot.bmp");
            LogA("shot: request");
            macbar::ShotNextPaint(p.c_str());
            char b[160];
            sprintf(b, "shot: file=%d tray=%d", (int)(GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES),
                    macbar::TrayCount());
            LogA(b);
            {
                const std::wstring dl = macbar::TrayDebugList();
                char u[2048] = {};
                WideCharToMultiByte(CP_UTF8, 0, dl.c_str(), -1, u, sizeof(u), nullptr, nullptr);
                LogA(u);
            }
            ++shotStep;
        } else if (shotStep == 1 && g.time > 2.8f) {
            g.running = false;
            ++shotStep;
        }
    }

    // 调试：--shot-lp 打开 Launchpad，3 秒后把整窗存成 build\lp_shot.bmp 再退出
    if (g.shotLp) {
        static int lpStep = 0;
        if (lpStep == 0 && g.time > 1.6f) { if (!g.shotDesk) g.icons.OpenLaunchpad(); ++lpStep; }
        else if (lpStep == 1 && g.time > 3.4f) { SaveWindowShot(JoinPath(ExeDir(), L"lp_shot.bmp")); ++lpStep; }
        else if (lpStep == 2 && g.time > 3.8f) { g.running = false; ++lpStep; }
    }

    // 启动 2 秒后打一条工作区状态：菜单栏开着时顶部应为 24，
    // 否则说明 AppBar 没注册成功（远程排查用）。
    static bool waLogged = false;
    if (!waLogged && g.time > 2.0f) {
        waLogged = true;
        char b[128];
        sprintf(b, "workarea top=%d nudged=%d (menu bar %s)", macbar::WorkAreaTop(),
                macbar::NudgedCount(), macbar::Visible() ? "on, expect top 24" : "off, expect top 0");
        LogA(b);
    }

    // 增量补图标位图：每帧最多 ~6ms，桌面图标在启动后 1 秒内逐步浮现，
    // 期间壁纸动画 / 菜单栏 / Dock 都不卡。鼠标按住选择/拖动期间暂停提取，优先保证桌面交互流畅。
    if (g.icons.Pending() || g.icons.HasMissingTextures()) {
        if (g_lbDown == 0 && !g.mouseDown && !AnyMouseButtonHeld())
            g.icons.TextureStep(g.renderer.Device(), 6);
    }
    if (!g.icons.Pending()) {
        static bool done = false;
        if (!done && g.icons.Count() > 0) {
            done = true;
            char buf[96];
            sprintf(buf, "icons textured n=%d/%d", g.icons.LastTextured(), g.icons.Count());
            LogA(buf);
            // 启动时桌面 Shell 可能还没准备好（IFolderView2 拿不到），图标补齐后再试一次
            if (g.icons.NativeDesktop()) TidyRealDesktopIcons();
        }
    }
    if (g_dumpItems) {
        static float s_dumpT = -10.0f;
        if (g.time - s_dumpT > 2.0f && !g.icons.Pending()) {
            s_dumpT = g.time;
            char b[1600];
            for (int i = 0; i < g.icons.Count(); ++i) {
                const std::wstring nm = g.icons.ItemName(i), pth = g.icons.ItemPath(i);
                char n8[256] = {}, p8[1024] = {};
                WideCharToMultiByte(CP_UTF8, 0, nm.c_str(), -1, n8, sizeof(n8), nullptr, nullptr);
                WideCharToMultiByte(CP_UTF8, 0, pth.c_str(), -1, p8, sizeof(p8), nullptr, nullptr);
                snprintf(b, sizeof(b), "dump item[%d] x=%.0f y=%.0f w=%d h=%d group=%d name=%s path=%s",
                         i, g.icons.ItemX(i), g.icons.ItemY(i), g.icons.GridW(), g.icons.GridH(),
                         g.icons.ItemGroup(i), n8, p8);
                LogA(b);
            }
            for (int f = 0; f < g.icons.FenceCount(); ++f) {
                RECT r = {};
                g.icons.FenceRect(f, r);
                char fn8[256] = {};
                WideCharToMultiByte(CP_UTF8, 0, g.icons.FenceName(f).c_str(), -1, fn8, sizeof(fn8), nullptr, nullptr);
                snprintf(b, sizeof(b), "dump fence[%d] (%ld,%ld)-(%ld,%ld) vis=%d portal=%d name=%s",
                         f, r.left, r.top, r.right, r.bottom,
                         g.icons.FenceVisible(f) ? 1 : 0, g.icons.FenceIsPortal(f) ? 1 : 0, fn8);
                LogA(b);
            }
        }
    }

    // 光标反馈：标题条 → 移动；右下角 → 缩放
    {
        static HCURSOR curMove = LoadCursorW(nullptr, IDC_SIZEALL);
        static HCURSOR curSize = LoadCursorW(nullptr, IDC_SIZENWSE);
        static HCURSOR curSizeNE = LoadCursorW(nullptr, IDC_SIZENESW);
        static HCURSOR curSizeWE = LoadCursorW(nullptr, IDC_SIZEWE);
        static HCURSOR curSizeNS = LoadCursorW(nullptr, IDC_SIZENS);
        static HCURSOR curHand = LoadCursorW(nullptr, IDC_HAND);
        auto applyResizeCursor = [&](int m) {
            const bool hz = (m & 3) != 0, vt = (m & 12) != 0;
            if (hz && vt) SetCursor(((m & 2) && (m & 8)) || ((m & 1) && (m & 4)) ? curSize : curSizeNE);
            else if (hz) SetCursor(curSizeWE);
            else SetCursor(curSizeNS);
        };
        const float hx = (float)g.mousePos.x, hy = (float)g.mousePos.y;
        if (wpgal::IsPanelActive()) {
            if (wpgal::GripAt(hx, hy)) SetCursor(curSize);
            else if (wpgal::HandAt(hx, hy)) SetCursor(curHand);
        }
        else if (wpgal::IsChipAt(hx, hy)) SetCursor(curHand);
        else if (g.icons.Style() == 1 && g.icons.DockArea(hx, hy)) {
            POINT cp = {};
            if (GetCursorPos(&cp) && PointOnDesktopOrTaskbar(cp)) SetCursor(curHand);
        }
        else if (g.icons.SearchBoxResizeActive()) applyResizeCursor(g.icons.SearchBoxResizeMode());
        else if (g.icons.DockDragActive() || g.icons.SearchBoxDragActive()) SetCursor(curMove);
        else if (g.overWallpaper && g.cfg.featTidy && g.icons.FenceButtonAt(hx, hy) >= 0)  SetCursor(curHand);
        else if (g.overWallpaper && g.cfg.featTidy && g.icons.SearchBoxOn()) {
            int rmode = 0;
            if (g.icons.SearchBoxResizeHitTest(hx, hy, &rmode)) applyResizeCursor(rmode);
            else if (g.icons.SearchBoxHitTest(hx, hy)) SetCursor(curHand);
        }
        else if (g.overWallpaper && g.cfg.featTidy && g.icons.FenceCornerAt(hx, hy) >= 0)  SetCursor(curSize);
        else if (g.overWallpaper && g.cfg.featTidy && g.icons.FenceTitleAt(hx, hy) >= 0)   SetCursor(curMove);
    }
    g.mouseClicked = g.mouseDown && !g.mousePrev;
    if (InterlockedExchange(&g_hookClicks, 0) > 0) {
        const LONG dtick = InterlockedCompareExchange(&g_hookDownTick, 0, 0);
        g_clickEvTick = dtick ? (DWORD)dtick : GetTickCount();
        const LONG64 qus = InterlockedCompareExchange64(&g_hookDownQpcUs, 0, 0);
        if (qus > 0) {
            g_clickDownMs = (double)qus / 1000.0;
            g_perfClickDetectMs = PerfNowMs() - g_clickDownMs;
        } else if (dtick) {
            g_perfClickDetectMs = (double)(DWORD)((DWORD)GetTickCount() - (DWORD)dtick);
        }
        POINT origin = LayerOrigin();
        // 按下点单独记下来（命中测试 / 起拖偏移用按下位置），不能拿它当"当前光标"：
        // 低帧率（别的窗口在前台时 8fps）下快速一甩，按下与松手会落在同一帧里，
        // 用按下点做投放判定就会把图标扔回原地，永远进不了整理框（实测）。
        g.hookPress.x = (LONG)g_hookClickX - origin.x;
        g.hookPress.y = (LONG)g_hookClickY - origin.y;
        g.hookPressValid = true;
        // 当前光标位置始终取真实光标：拖拽/松手投放都以松手瞬间的光标为准
        POINT cur = {};
        if (GetCursorPos(&cur)) {
            g.mousePos.x = cur.x - origin.x;
            g.mousePos.y = cur.y - origin.y;
        } else {
            g.mousePos = g.hookPress;
        }
        g.mouseInside = g.mousePos.x >= 0 && g.mousePos.y >= 0 &&
                        g.mousePos.x < g.width && g.mousePos.y < g.height;
        g.overWallpaper = CursorOverWallpaper(g);
        if (!g.mouseClicked) {
            g.mouseClicked = true;
            g.mousePrev = true;
        }
        // 点到搜索框外面（包括别的窗口）：退出搜索框编辑并清空
        if (g.icons.SearchBoxFocused() && g.icons.SearchBoxOn() &&
            !g.icons.SearchBoxHitTest((float)g.hookPress.x, (float)g.hookPress.y)) {
            g.icons.SetSearchBoxFocus(false);
            InterlockedIncrement(&g_sbDirtySeq);
        }
    }

    // ---- 壁纸选择器：展开时独占输入；最小化成浮条后只拦浮条上的点击，桌面照常交互
    if (webwall::IsActive()) {
        const bool wwOver = WebWallCursorOverInteractive(g.mousePos.x, g.mousePos.y);
        webwall::PumpMouse((float)g.mousePos.x, (float)g.mousePos.y, g.mouseDown, g.mouseClicked, wwOver);
    }
    if (wpgal::IsOpen()) wpgal::UpdateFrame(dt);
    const bool wpPanel = wpgal::IsPanelActive();
    bool wpChipClick = false;
    if (wpgal::IsMinimized() && g.mouseClicked &&
        wpgal::IsChipAt((float)g.mousePos.x, (float)g.mousePos.y)) {
        wpgal::Click((float)g.mousePos.x, (float)g.mousePos.y);
        wpChipClick = true;
    }
    bool wpOnPanel = false;
    if (wpPanel) {
        RECT pr = {};
        POINT p = { (LONG)g.mousePos.x, (LONG)g.mousePos.y };
        wpOnPanel = wpgal::PanelRect(pr) && PtInRect(&pr, p);
    }
    if (wpPanel && wpOnPanel) {
        if (g.mouseClicked) {
            chrome::SetFloating(true);   // 点弹窗本身时把它抬回最前（普通窗口行为）
            wpgal::Click((float)g.mousePos.x, (float)g.mousePos.y);
        }
        g.dragIdx = -1;
        g.fenceIdx = -1;
        g.dockSlot = -1;
    } else if (wpChipClick) {
        // 点浮条（展开/关闭）这一下不能同时落到下面的 Dock 图标或桌面图标上
        g.dragIdx = -1;
        g.fenceIdx = -1;
        g.dockSlot = -1;
    } else if (g.icons.LaunchpadOpen()) {
        if (g.icons.LaunchpadTakeSubmit() && g.icons.LaunchpadLaunch(0))
            g.icons.CloseLaunchpad();
        if (g.icons.LaunchpadOpen()) {
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) {
                g.icons.CloseLaunchpad();
            } else if (g.mouseClicked) {
                const int hit = g.icons.LaunchpadHitTest((float)g.mousePos.x, (float)g.mousePos.y);
                if (hit == -2)      g.icons.LaunchpadPage(-1);
                else if (hit == -3) g.icons.LaunchpadPage(1);
                else if (hit >= 0) {
                    g.icons.LaunchpadLaunch(hit);       // 热门应用 / 搜索结果统一按当前视图映射
                    g.icons.CloseLaunchpad();
                }
                else                g.icons.CloseLaunchpad();
            }
        }
        g.dragIdx = -1;
        g.fenceIdx = -1;
        g.dockSlot = -1;
    } else if (g.cfg.featTidy)

    // ---- 桌面图标交互：拖图标、双击打开；拖标题条移动整理框、拖右下角改大小
    {
        const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;   // 当前光标（拖拽/松手落点）
        // 按下点：优先用低级钩子记下的按下坐标，命中测试与起拖偏移都以按下瞬间为准
        const bool useHookPress = g.mouseClicked && g.hookPressValid;
        const float px = useHookPress ? (float)g.hookPress.x : mx;
        const float py = useHookPress ? (float)g.hookPress.y : my;
        static int s_renameArm = -1;   // 单击「已单独选中的图标名称」→ 松手进入重命名（原版桌面行为）
        if (g.mouseClicked) {
            g.pressPos = useHookPress ? g.hookPress : g.mousePos;
            g.hookPressValid = false;
            g.dragIdx = -1;
            g.fenceIdx = -1;
            g.fenceMode = 0;
            g.ctrlClickDeselect = -1;
            s_renameArm = -1;
            if (g.icons.SearchBoxFocused() && !g.icons.SearchBoxHitTest(px, py))
                g.icons.SetSearchBoxFocus(false);   // 点到搜索框外面：退出编辑并清空


            POINT dockCur = {};
            if (!GetCursorPos(&dockCur)) { dockCur.x = (LONG)g.mousePos.x; dockCur.y = (LONG)g.mousePos.y; }
            const bool overDock = g.icons.Style() == 1 && g.icons.DockArea(px, py);
            const bool dockTopOk = g.overWallpaper || (overDock && PointOnDesktopOrTaskbar(dockCur));
            if (dockTopOk && g.icons.DockArea(px, py)) {
                // Dock：点图标启动；按住图标可左右拖动排序、往上拖出即从 Dock 移除
                const int slot = g.icons.DockSlotHit(px, py);
                if (slot == -2)      g.icons.OpenLaunchpad();
                else if (slot == -5) OpenTransferPanel();
                else if (slot >= 0) { g.dockSlot = slot; g.icons.BeginDockDrag(slot, px, py); }
                else if (slot == -3) {                      // 运行中的软件：前置/最小化
                    const int d = g.icons.DockHitTest(px, py);
                    { char lb[96]; sprintf(lb, "dock running slot=%d d=%d", slot, d); LogA(lb); }
                    if (d <= -100) g.icons.ActivateRunning(-100 - d);
                } else if (slot == -4) {                    // 回收站
                    const int d = g.icons.DockHitTest(px, py);
                    if (d >= 0) g.icons.Launch(d);
                }
            } else if (g.overWallpaper) {
                const int btn = g.icons.FenceButtonAt(px, py);
                const int corner = (btn < 0) ? g.icons.FenceCornerAt(px, py) : -1;
                const int title  = (btn < 0 && corner < 0) ? g.icons.FenceTitleAt(px, py) : -1;

                if (btn >= 0) {
                    const int fi = btn >> 4, kind = btn & 0xF;
                    if (kind == 1)      g.icons.ToggleFenceCollapse(fi);
                    else if (kind == 2) g.icons.ToggleFenceLock(fi);
                } else if (g.icons.SearchBoxOn() &&
                           (g.icons.SearchBoxHitTest(px, py) || g.icons.SearchBoxResizeHitTest(px, py, nullptr))) {
                    int rmode = 0;
                    if (g.icons.SearchBoxResizeHitTest(px, py, &rmode))
                        g.icons.BeginSearchBoxResize(px, py, rmode);   // 拖边缘 / 角落改大小
                    else
                        g.icons.BeginSearchBoxDrag(px, py);      // 按住可拖动位置；轻点松手才打开搜索窗
                } else if (corner >= 0) {
                    g.fenceIdx = corner;
                    g.fenceMode = 2;
                    g.icons.BeginFenceResize(corner, px, py);
                    if (g.cfg.nativeDesk) {
                        char fb[96];
                        sprintf(fb, "native fence: resize begin #%d at (%.0f,%.0f)", corner, px, py);
                        LogA(fb);
                    }
                } else if (title >= 0) {
                    g.fenceIdx = title;
                    g.fenceMode = 1;
                    g.icons.BeginFenceMove(title, px, py);
                    if (g.cfg.nativeDesk) {
                        char fb[96];
                        sprintf(fb, "native fence: drag begin #%d at (%.0f,%.0f)", title, px, py);
                        LogA(fb);
                    }
                } else {
                    const int hit = g.icons.HitTest(px, py);
                    if (hit >= 0) {
                        // Ctrl+点击仍然可以起拖（和 Windows 原生桌面一致：Ctrl+拖 = 复制）。
                        // 已选中的图标先不取消，等松手确认没拖动再取消选中；未选中的立刻加入选区，
                        // 这样 Ctrl+拖动已有多选的一组会整组一起复制。
                        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                        const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                        // 原版桌面：在「已单独选中的图标的名称文字」上单击 → 进入重命名（Ctrl/Shift 点击不触发）
                        if (!ctrl && !shift && g.icons.SelectedCount() == 1 && g.icons.IsSelected(hit) &&
                            g.icons.LabelHitAt(hit, px, py))
                            s_renameArm = hit;
                        if (shift) {
                            // Shift+点击：从上一个锚点到 hit 的区间连选（对齐原生桌面）
                            g.icons.NavRangeTo(hit);
                            g.icons.SetKeyboardFocus(hit);   // NavRangeTo 内部保留锚点
                        } else if (ctrl) {
                            if (g.icons.IsSelected(hit)) g.ctrlClickDeselect = hit;
                            else                         g.icons.ToggleSelection(hit);
                            g.icons.SetKeyboardFocus(hit);
                            g.icons.SetNavAnchor(hit);
                        } else {
                            if (!g.icons.IsSelected(hit)) g.icons.SelectOnly(hit);
                            g.icons.SetKeyboardFocus(hit);
                            g.icons.SetNavAnchor(hit);
                        }
                        g.dragIdx = hit;
                        g.icons.BeginDrag(hit, px, py);   // 多选时整组一起拖
                    } else {
                        g.icons.BeginMarquee(px, py);          // 空白处按下：开始框选
                        // 主循环晚了一拍才处理这次「按下」、此刻鼠标已经松开（刚切回桌面 / explorer 忙时实测有 300ms+ 的延迟）：
                        // 钩子记下了松手点，先把框拉到松手点；否则紧接着的 EndMarquee 拿到 0 尺寸矩形 → 「只是点了一下空白」
                        // 反而把选择清掉 → 第一次框选白框。用松手点补上就等价于正常的一次拖框。
                        if (!g.mouseDown) {
                            const LONG ux = InterlockedCompareExchange(&g_lbUpX, 0, 0);
                            const LONG uy = InterlockedCompareExchange(&g_lbUpY, 0, 0);
                            if (ux >= 0 && uy >= 0) {
                                const POINT origin = LayerOrigin();
                                g.icons.MarqueeTo((float)ux - (float)origin.x, (float)uy - (float)origin.y);
                            }
                        }
                    }
                }
            }
        }

        // 框选拖拽：按住移动更新框，松开选中与框相交的图标
        if (g.icons.MarqueeActive()) {
            if (g.mouseDown) g.icons.MarqueeTo(mx, my);
            else g.icons.EndMarquee((GetKeyState(VK_CONTROL) & 0x8000) != 0);
        }

        if (g.fenceIdx >= 0) {
            if (g.fenceMode == 2) g.icons.FenceResizeTo(mx, my);
            else                  g.icons.FenceMoveTo(mx, my);
            // 真桌面模式下拖框/缩放：框里的真图标跟着框实时走（约 35ms 一次，静默不打日志）
            if (g.cfg.nativeDesk && g.mouseDown) {
                static DWORD lastFollow = 0;
                const DWORD tkFollow = GetTickCount();
                if (tkFollow - lastFollow >= 35) {
                    lastFollow = tkFollow;
                    g_tidySilent = true;
                    TidyRealDesktopIcons();
                    g_tidySilent = false;
                }
            }
            if (!g.mouseDown) {
                g.icons.EndFenceDrag();
                if (g.cfg.nativeDesk) {
                    RECT fr0 = {}; g.icons.FenceRect(g.fenceIdx >= 0 ? g.fenceIdx : 0, fr0);
                    char fb[128];
                    sprintf(fb, "native fence: end #%d rect=(%ld,%ld,%ld,%ld)", g.fenceIdx,
                            fr0.left, fr0.top, fr0.right - fr0.left, fr0.bottom - fr0.top);
                    LogA(fb);
                }
                g.fenceIdx = -1;
                g.fenceMode = 0;
                // 框挪了位置/改了大小：把框里的真图标跟着摆过去
                if (g.cfg.nativeDesk) TidyRealDesktopIcons();
            }
        }

        // Dock 图标拖动：左右拖动改顺序，往上拖出 Dock 松手 = 移除
        if (g.dockSlot >= 0) {
            g.icons.DockDragTo(mx, my);
            if (!g.mouseDown) {
                const int moved = abs(g.mousePos.x - g.pressPos.x) + abs(g.mousePos.y - g.pressPos.y);
                const int item = g.icons.DockDragItem();
                if (moved < 12) {          // Dock 上要拖够 12px 才算拖动，避免手抖把图标拖没
                    g.icons.CancelDockDrag();            // 只是点了一下 → 启动
                    { char lb[96]; sprintf(lb, "dock click item=%d", item); LogA(lb); }
                    if (item >= 0)         g.icons.Launch(item);        // 桌面上的项
                    else if (item <= -1000) g.icons.LaunchApp(-1000 - item);   // 本机软件
                } else {
                    const bool removed = g.icons.EndDockDrag(mx, my);
                    LogA(removed ? "dock remove" : "dock reorder");
                }
                g.dockSlot = -1;
            }
        }

        // 搜索框缩放：拖边缘 / 角落改大小，松手保存；位移太小视为点击不保存
        if (g.icons.SearchBoxResizeActive()) {
            g.icons.MoveSearchBoxResize(mx, my);
            if (!g.mouseDown) {
                const int moved = abs(g.mousePos.x - g.pressPos.x) + abs(g.mousePos.y - g.pressPos.y);
                g.icons.EndSearchBoxResize(moved >= 2);
            }
        }

        // 搜索框拖动：按住胶囊移动，松手保存位置；位移很小视为点击 → 打开本地搜索窗
        if (g.icons.SearchBoxDragActive()) {
            g.icons.MoveSearchBoxDrag(mx, my);
            if (!g.mouseDown) {
                const int moved = abs(g.mousePos.x - g.pressPos.x) + abs(g.mousePos.y - g.pressPos.y);
                g.icons.EndSearchBoxDrag(moved >= 5);
                if (moved < 5) g.icons.SetSearchBoxFocus(true);   // 轻点：聚焦搜索框，直接在框里输入文字
            }
        }

        // 拖出桌面到外部窗口：交给 Windows 标准 OLE 拖放，目标以原生 IDropTarget 接收 CF_HDROP。
        // 桌面内部的图标整理 / 拖进格子仍走下面的原逻辑，两条路径互斥。
        {
            static int s_oleDragTried = 0, s_prevLbDown = 0;
            if (!g_lbDown && s_prevLbDown) s_oleDragTried = 0;   // 新的一次按下，重置
            s_prevLbDown = (int)g_lbDown;

            // 注意：这里刻意不看 g_lbDrag / g_lbCurX —— 低级鼠标钩子在按键按下期间
            // 可能收不到 WM_MOUSEMOVE（实测模拟拖动时 g_lbCur 一直停在按下点），
            // 用主循环轮询的坐标 + ClientToScreen 判断目标窗口才可靠。
            if (g.dragIdx >= 0 && !s_oleDragTried && g_lbDown) {
                const int md = abs((int)mx - g.pressPos.x) + abs((int)my - g.pressPos.y);
                if (md >= 8) {
                    const POINT lo = LayerOrigin();
                    POINT opt = { lo.x + (LONG)mx, lo.y + (LONG)my };
                    HWND oh = WindowFromPoint(opt);
                    HWND oroot = oh ? GetAncestor(oh, GA_ROOT) : nullptr;
                    DWORD opid = 0;
                    if (oroot) GetWindowThreadProcessId(oroot, &opid);
                    const bool external = oroot && oroot != g.hwnd && oroot != g.trayHost &&
                                          opid && opid != GetCurrentProcessId() &&
                                          !IsShellDesktopWindow(oroot);
                    if (external) {
                        std::vector<std::wstring> oleFiles = g.icons.DraggedPaths();
                        if (!oleFiles.empty()) {
                            s_oleDragTried = 1;
                            DWORD eff = DROPEFFECT_NONE;
                            HRESULT hr = DoOleFileDrag(oleFiles, &eff);
                            char ob[256];
                            snprintf(ob, sizeof(ob), "ole dnd: hr=0x%08lx eff=%lu files=%zu",
                                     (unsigned long)hr, (unsigned long)eff, oleFiles.size());
                            LogA(ob);
                            g.icons.CancelDrag();       // 图标回原位；文件已由系统搬走的话下一步重扫会消失
                            g.dragIdx = -1;
                            g.mouseDown = false;
                            if (hr == DRAGDROP_S_DROP &&
                                (eff & (DROPEFFECT_COPY | DROPEFFECT_MOVE)))
                                g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
                        }
                    }
                }
            }
        }

        if (g.dragIdx >= 0) {
            float dragX = mx, dragY = my;
            if (!g.mouseDown) {
                // 松手瞬间的落点以低级鼠标钩子记录的光标位置为准（拖拽期间最后一次 move / up 的坐标），
                // 不依赖本帧轮询到的光标，免得低帧率下拿到延迟的位置而错过整理框。
                if (g_lbCurX != 0 || g_lbCurY != 0) {
                    POINT origin = LayerOrigin();
                    dragX = (float)((LONG)g_lbCurX - origin.x);
                    dragY = (float)((LONG)g_lbCurY - origin.y);
                }
            }
            const int moved = abs((int)dragX - g.pressPos.x) + abs((int)dragY - g.pressPos.y);
            const int idx = g.dragIdx;
            // 位移超过拖拽阈值才真的挪图标：只是单击/双击（含手抖几个像素）时图标一动不动
            if (moved >= 6) g.icons.DragTo(dragX, dragY);
            if (!g.mouseDown && moved < 6) {
                // ---- 单击 / 双击（没有拖动）：图标原地不动、不落位、不重排桌面，只处理选中 / 打开 / 重命名 ----
                g.icons.CancelDrag(false);   // 清 dragging、坐标复原；不调用 LayoutFences（否则会把整桌图标重排）
                const DWORD now = g_clickEvTick ? g_clickEvTick : GetTickCount();
                if (g.ctrlClickDeselect == idx) {
                    // Ctrl+点击已选中的图标、而且没拖动 → 取消选中
                    g.icons.ToggleSelection(idx);
                    g.ctrlClickDeselect = -1;
                    g.lastClickIdx = -1;
                } else if (g_dropCtrl || g_dropShift) {
                    // Ctrl/Shift+点击只是多选/连选，不触发双击打开
                    g.lastClickIdx = -1;
                } else if (s_renameArm == idx &&
                           !(g.lastClickIdx == idx && (DWORD)(now - g.lastClickTick) < GetDoubleClickTime())) {
                    // 单击已选中图标的名称 → 原地重命名（原版桌面同款）；快速双击的第二击仍按打开处理
                    g.lastClickIdx = -1;
                    g.icons.SelectOnly(idx);
                    g.icons.SetKeyboardFocus(idx);
                    g.icons.SetNavAnchor(idx);
                    RenameSelectedDesktopIcon(idx);
                } else if (g.lastClickIdx == idx && (DWORD)(now - g.lastClickTick) < GetDoubleClickTime()) {
                    g.icons.Launch(idx);
                    if (g_peek) TogglePeek(false);     // 速览里双击打开文件：自动收回速览
                    g.lastClickIdx = -1;
                } else {
                    // 多选里只点了一下某个已选图标（没拖动）→ 收敛成只选它
                    if (g.icons.SelectedCount() > 1 && g.icons.IsSelected(idx)) g.icons.SelectOnly(idx);
                    g.lastClickIdx = idx;
                    g.lastClickTick = now;
                }
                g.dragIdx = -1;
                s_renameArm = -1;
            } else if (!g.mouseDown) {
                // 松手点（屏幕坐标）以及光标底下是谁：桌面（我们 / explorer 桌面壳）还是别的软件窗口。
                // 窗口可能盖着底下的自绘图标和整理框，所以必须先分辨这个，不能直接拿 wallpaper 坐标去命中测试。
                LONG dsx = 0, dsy = 0;
                if (g_lbCurX != 0 || g_lbCurY != 0) { dsx = (LONG)g_lbCurX; dsy = (LONG)g_lbCurY; }
                else {
                    POINT o = LayerOrigin();
                    dsx = o.x + (LONG)dragX; dsy = o.y + (LONG)dragY;
                }
                POINT spt = { dsx, dsy };
                HWND at = WindowFromPoint(spt);
                HWND atRoot = at ? GetAncestor(at, GA_ROOT) : nullptr;
                if (!atRoot) atRoot = at;
                DWORD atPid = 0;
                if (atRoot) GetWindowThreadProcessId(atRoot, &atPid);
                const bool overOwn = !atRoot || atRoot == g.hwnd || atRoot == g.trayHost ||
                                     atPid == GetCurrentProcessId() || IsShellDesktopWindow(atRoot);

                // 松手瞬间的修饰键决定放进文件夹时是复制还是移动（同盘默认移动，跨盘默认复制）
                int dropMode = DROP_AUTO;
                if (g_dropCtrl)       dropMode = DROP_COPY;
                else if (g_dropShift) dropMode = DROP_MOVE;

                bool dropConsumed = false;    // 已由外部目标（软件 / 文件夹 / 图标）接管，不按整理框摆放
                bool movedIntoFolder = false; // 文件已放进文件夹：要重扫桌面图标
                if (!overOwn && moved >= 6) {
                    // 拖到别的软件窗口上：Explorer 文件夹窗口 = 移进该文件夹；普通软件 = 用这个软件打开文件；
                    // 不认识的窗口就松手回原位（和 Windows 桌面一致，不会悄悄归进被窗口盖住的整理框）。
                    dropConsumed = true;
                    std::vector<std::wstring> files = g.icons.DraggedPaths();
                    if (!files.empty())
                        DropFilesOnExternalWindow(atRoot, at, files, movedIntoFolder, dropMode);
                }
                if (!dropConsumed && overOwn && moved >= 6) {
                    std::vector<std::wstring> files = g.icons.DraggedPaths();
                    if (!files.empty()) {
                        // 1) 落到另一个自绘图标上：文件夹 = 移进去；软件快捷方式 = 用这个软件打开
                        const int hit = g.icons.HitTest(dragX, dragY, true);
                        if (hit >= 0) {
                            bool mv = false;
                            if (OpenFilesWithIcon(g.icons.ItemPath(hit), files, &mv, dropMode)) {
                                dropConsumed = true;
                                movedIntoFolder = mv;
                                if (mv)
                                    LogA(dropMode == DROP_COPY ? "drop -> copy into desktop folder icon"
                                                               : "drop -> move into desktop folder icon");
                                else
                                    LogA("drop -> open with desktop app icon");
                            }
                        }
                        // 2) 落到文件夹门户格子里：移进这个格子映射的文件夹（当前浏览目录）
                        if (!dropConsumed) {
                            const int pf = g.icons.FenceAt(dragX, dragY);
                            if (pf >= 0 && g.icons.FenceVisible(pf) && g.icons.FenceIsPortal(pf)) {
                                std::wstring dir = g.icons.PortalView(pf);
                                if (dir.empty()) dir = g.icons.PortalPath(pf);
                                if (DropDraggedFilesInto(files, dir, dropMode)) {
                                    dropConsumed = true;
                                    movedIntoFolder = true;
                                    LogA(dropMode == DROP_COPY ? "drop -> copy into portal folder"
                                                               : "drop -> move into portal folder");
                                }
                            }
                        }
                    }
                }

                // 拖到回收站（Dock 回收站 / 桌面回收站图标）松手 = 移到回收站；
                // 拖的本身就是回收站图标时不算「拖到回收站」，否则双击回收站会被当成删除操作而打不开。
                const bool onRecycle = overOwn && g.icons.IsRecycleAt(dragX, dragY) && !g.icons.IsRecycleItem(idx);
                // 拖到 Dock 面板上松手 = 把这个桌面图标加进 Dock（图标本身仍留在桌面）
                const bool onDock = overOwn && g.icons.DockOn() && g.icons.Style() == 1 && g.icons.DockArea(dragX, dragY);
                {
                    char db[260];
                    sprintf(db, "icon drag end idx=%d press=(%ld,%ld) drop=(%.0f,%.0f) fence=%d moved=%d ctrl=%ld shift=%ld mode=%d overOwn=%d consumed=%d",
                            idx, (long)g.pressPos.x, (long)g.pressPos.y, dragX, dragY,
                            g.icons.FenceAt(dragX, dragY), moved, (long)g_dropCtrl, (long)g_dropShift, dropMode,
                            overOwn ? 1 : 0, dropConsumed ? 1 : 0);
                    LogA(db);
                }
                if (dropConsumed) {
                    g.icons.CancelDrag();    // 图标回到原位（文件已移走的话马上重扫就会消失）
                    if (movedIntoFolder) g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
                } else if (onRecycle) {
                    // 拖进回收站：先把图标原位复位再删除，避免落点交换逻辑把回收站图标换走
                    g.icons.CancelDrag(false);
                    if (g.icons.IsSelected(idx) && g.icons.SelectedCount() > 1) g.icons.DeleteSelected();
                    else g.icons.DeleteAt(idx);
                    LogA("desktop move to recycle bin");
                } else {
                    g.icons.EndDrag(dragX, dragY);
                    if (onDock && g.icons.AddToDock(idx, dragX, dragY)) {
                        LogA("dock add");
                    }
                }
                g.dragIdx = -1;
                s_renameArm = -1;
            }
        }
    }

    if (!g.paused) g.time += dt;

    // 自动壁纸：每 kAutoWallpaperSec 秒换一张联网精选美图；
    // 没有就绪图片时后台下载并等待最多 10 秒，仍不可用则回退内置动态壁纸。
    if (g.cfg.autoWallpaper && !g.paused && !g.icons.LaunchpadOpen() && !wpgal::IsPanelActive()) {
        if (g.autoPending) {
            g.autoOnlineWait += dt;
            if (TrySwitchToOnlinePhoto()) {
                g.autoPending = false;
                g.autoOnlineWait = 0.0f;
                g.autoWpTimer = 0.0f;
            } else if (!onlinephotos::IsFetching() || g.autoOnlineWait >= 10.0f) {
                g.autoPending = false;
                g.autoOnlineWait = 0.0f;
                AutoNextProcedural();
            }
        } else {
            g.autoWpTimer += dt;
            if (g.autoWpTimer >= kAutoWallpaperSec) {
                g.autoWpTimer = 0.0f;
                onlinephotos::Prefetch();     // 缓存齐全时为空操作；超过 6 小时会后台刷新每日新图
                if (TrySwitchToOnlinePhoto()) {
                    // 已切到下一张在线美图
                } else if (onlinephotos::RecentFailure() && onlinephotos::ReadyCount() == 0) {
                    AutoNextProcedural();
                } else {
                    onlinephotos::Prefetch();
                    g.autoPending = true;
                    g.autoOnlineWait = 0.0f;
                }
            }
        }
    } else if (!g.cfg.autoWallpaper) {
        g.autoWpTimer = 0.0f;
        g.autoPending = false;
        g.autoOnlineWait = 0.0f;
    } else if (g.autoPending) {
        g.autoPending = false;            // 暂停动画 / Launchpad 打开：先挂起
    }

    // 桌面右键：图标上 → 分类菜单；空白处 → 交还给系统桌面（原生 刷新/查看/个性化 菜单）
    // 面板展开时右键落在面板外：先关掉面板，再把这次右键交给桌面原生菜单（否则右键像没反应）
    // 真桌面分层下，格子空白处的右键被低级钩子吞掉并记到这里，只弹本程序的一份格子菜单。
    if (InterlockedExchange(&g_rmbFenceClick, 0)) {
        POINT cp = {};
        GetCursorPos(&cp);
        const int f = PointOnDesktopSurface(cp) ? g.icons.FenceAt((float)cp.x, (float)cp.y) : -1;
        if (f >= 0 && !g.icons.LaunchpadOpen()) ShowFenceMenu(f);
    }
    if (g.overWallpaper && !g.icons.LaunchpadOpen() &&
        !wpgal::IsChipAt((float)g.mousePos.x, (float)g.mousePos.y)) {
        const bool rmb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        if (rmb && !g.rmbPrev) {
            if (wpgal::IsPanelActive()) {
                if (wpgal::CloseIfOutside((float)g.mousePos.x, (float)g.mousePos.y))
                    PostDesktopContextMenu(g.mousePos);
            } else {
                // 右键只认图标本体/名称；格子内空白处弹格子菜单，桌面空白处弹系统桌面菜单
                const int hit = g.icons.HitVisualAt((float)g.mousePos.x, (float)g.mousePos.y);
                const int fence = (hit >= 0) ? -1 : g.icons.FenceAt((float)g.mousePos.x, (float)g.mousePos.y);
                const int dock  = (hit >= 0 || fence >= 0) ? -1 : g.icons.DockHitTest((float)g.mousePos.x, (float)g.mousePos.y);
                // 真桌面分层：真图标右键完全交给 explorer 的原生文件菜单，本程序一律不弹
                // （否则格子内的真图标会同时出 explorer 文件菜单 + 本程序格子菜单两份）。
                const bool onRealIcon = g.cfg.nativeDesk &&
                                        PointOnRealDesktopIcon(g.mousePos.x, g.mousePos.y);
                {
                    char rb[240];
                    sprintf_s(rb, sizeof(rb), "desktop rmb at (%d,%d) hit=%d hitTest=%d fence=%d dock=%d sel=%d over=%d style=%d",
                              (int)g.mousePos.x, (int)g.mousePos.y, hit,
                              g.icons.HitTest((float)g.mousePos.x, (float)g.mousePos.y), fence, dock,
                              g.icons.SelectedCount(), (int)g.overWallpaper, g.icons.Style());
                    LogA(rb);
                }
                if (onRealIcon) {
                    // 交给 explorer
                } else if (hit >= 0) {
                    // 对齐原版桌面：右键未选中的图标 → 先单选它；右键多选组内的图标 → 保持整组选中，
                    // 菜单里的「打开 / 删除 / 剪切 / 复制 / 属性」对整个选区生效（见 ShowShellMenu 多选菜单）
                    if (!g.icons.IsSelected(hit)) {
                        g.icons.SelectOnly(hit);
                        g.icons.SetKeyboardFocus(hit);
                        g.icons.SetNavAnchor(hit);
                    } else if (g.icons.SelectedOrFocused() != hit) {
                        g.icons.SetKeyboardFocus(hit);
                        g.icons.SetNavAnchor(hit);
                    }
                    // 图标右键 = Windows 原版（Win11 现代样式）菜单：交给 explorer 的桌面列表弹它自己的菜单；
                    // 走不通（找不到同名真图标 / 会话未结束等）才退回经典 shell 菜单
                    {
                        const POINT lo = LayerOrigin();
                        POINT scrPt = { lo.x + (LONG)g.mousePos.x, lo.y + (LONG)g.mousePos.y };
                        if (!TryShowNativeDesktopIconMenu(hit, scrPt))
                            g.icons.ShowShellMenu(hit, g.trayHost);
                    }
                } else if (fence >= 0) {
                    if (!g.cfg.nativeDesk) ShowFenceMenu(fence); // 真桌面分层下由钩子事件路径弹出，避免重复弹两份
                } else if (dock >= 0) {
                    g.icons.ShowShellMenu(dock, g.trayHost);  // Dock 图标右键同样是原生菜单
                } else {
                    // 桌面空白处右键：对齐原版桌面，先清空当前选区，再弹 Windows 原版右键菜单
                    g.icons.ClearSelection();
                    PostDesktopContextMenu(g.mousePos);
                    // Win11 的桌面菜单是 XAML 现代菜单：后台记下菜单里「刷新」项的位置，点它时转成软刷新重排
                    {
                        POINT sp = {};
                        GetCursorPos(&sp);
                        ScanWin11DesktopMenuRefresh(sp);
                    }
                }
            }
        }
        g.rmbPrev = rmb;
    }

    // 守护 z 序：别被别的窗口顶到前面去（也防止自己跑到图标之上）；速览期间保持置顶不动
    g.sinkTimer += dt;
    if (!g.embedded && g.sinkTimer > 3.0f) {
        g.sinkTimer = 0.0f;
        if (!g_peek) SinkAboveDesktop();
    }

    SceneInput in;
    in.dt      = g.paused ? 0.0f : dt;
    in.time    = g.time;
    in.mx      = (float)g.mousePos.x;
    in.my      = (float)g.mousePos.y;
    in.inside  = g.mouseInside;
    in.held    = g.mouseDown;
    in.clicked = g.mouseClicked;
    in.width   = g.width;
    in.height  = g.height;

    // 场景帧率（默认 30fps）低于主循环：把落在 UI 帧里的左键点击暂存到下一次场景更新，
    // 避免快速点击 / 点鱼时丢输入（只保留最近一次点击位置）。
    static bool  s_sceneClickPending = false;
    static float s_sceneClickX = 0.0f, s_sceneClickY = 0.0f;
    if (g.mouseClicked && g.mouseInside) {
        s_sceneClickPending = true;
        s_sceneClickX = (float)g.mousePos.x;
        s_sceneClickY = (float)g.mousePos.y;
    }

    const bool nativeShell = g.icons.NativeDesktop();
    if (renderFrame) {
        double tRender0 = PerfNowMs();
        if (Scene* sc = CurrentScene()) {
            bool sceneAnimated = false;
            const bool sceneDue = SceneDueNow(tRender0, sceneAnimated);
            const bool cached = !sceneDue && g.renderer.DrawCachedScene();
            if (!cached) {
                // 场景帧：按累积时间推进（UI 帧不渲染场景也能保持动画速度一致）
                in.dt = g.paused ? 0.0f : g_sceneDtAccum;
                if (s_sceneClickPending) {
                    in.clicked = true;
                    in.inside  = true;
                    in.mx      = s_sceneClickX;
                    in.my      = s_sceneClickY;
                }
                sc->Update(in);
                sc->Render(g.renderer, in);
                s_sceneClickPending = false;
                g.renderer.CaptureSceneCache();
                g_lastSceneRenderMs = PerfNowMs();
                g_sceneDtAccum = 0.0f;
            }
        }
        double tRender1 = PerfNowMs();
        g_perfSceneMs = tRender1 - tRender0;

        // 壁纸 Logo（文字 / 图片）：画在壁纸之上、桌面图标与界面之下，随配置实时生效
        walllogo::Draw(g.renderer, g.width, g.height, g.cfg);
        if (g.cfg.featTidy) {
            g.icons.Draw(g.renderer, g.width, g.height);
            if (g.icons.SearchBoxOn() && !g.icons.LaunchpadOpen())
                g.icons.DrawSearchBox(g.renderer, g.width, g.height);
            if (!nativeShell) {
                g.icons.RefreshRunningApps(g.renderer.Device());   // 每 2 秒枚举一次运行中的软件（内部节流）
                g.icons.DrawDock(g.renderer, g.width, g.height);
                if (g.icons.LaunchpadOpen())
                    g.icons.DrawLaunchpad(g.renderer, g.width, g.height);
            }
        }
        if (wpgal::IsOpen() && !nativeShell && !chrome::Visible())
            wpgal::Draw(g.renderer, g.width, g.height);
        double tRender2 = PerfNowMs();
        g_perfIconsMs = tRender2 - tRender1;
        g_pfDraws.add((double)g.renderer.DrawCalls());
        g.renderer.ResetDrawCalls();
        g.renderer.Present();
        double tRender3 = PerfNowMs();
        g_perfPresentMs = tRender3 - tRender2;
        if (g_clickDownMs > 0.0 && g_perfClickDetectMs >= 0.0)
            g_perfClickFullMs = PerfNowMs() - g_clickDownMs;

        // Chrome 层：壁纸已经上屏，再把"桌面之上"的那一层合成上去（预乘 alpha，空白处透明）
        if (chrome::Visible()) {
            chrome::Draw(g.renderer, g.width, g.height, g.time);
            if (chrome::TestBadge() && g.time > 9.0f) g.running = false;   // 自检模式自动退出
        }
    }
    {
        static int  diagN = 0;
        static long diagPrev = 1;
        long hr = g.renderer.LastHr();
        if (hr != diagPrev && diagN < 20) {
            char buf[128];
            sprintf(buf, "present hr=0x%08lX", hr);
            LogA(buf);
            diagPrev = hr;
            ++diagN;
        }
    }

    g.mousePrev = g.mouseDown || g.mouseClicked;   // 钩子报过点击（按住跨帧）时别让下一帧的轮询边沿再触发一次
}

// 启动后立刻渲染一帧「纯壁纸」并呈现，让画面先上屏；桌面图标 / 菜单栏等
// 耗时初始化放在这一帧之后，用户感知到的是「壁纸秒开」而不是卡 1 秒。
static void PresentFirstWallpaperFrame()
{
    SceneInput in = {};
    in.dt = 0.0f;
    in.time = 0.0f;
    in.width = g.width;
    in.height = g.height;
    if (Scene* sc = CurrentScene()) sc->Render(g.renderer, in);
    g.renderer.CaptureSceneCache();
    walllogo::Draw(g.renderer, g.width, g.height, g.cfg);   // 首帧也要带 Logo；缓存里不烘 Logo，避免叠画两次
    g_lastSceneRenderMs = PerfNowMs();
    g_sceneDtAccum = 0.0f;
    g.renderer.Present();
}

// 资源管理器把文件拖到桌面上松手（壁纸窗口 / 关闭壁纸后的 Chrome 桌面层共用）：
//   拖到「回收站」图标 = 移入回收站（可还原，和原桌面一致）
//   拖到程序/快捷方式/文件夹图标 = 用该程序打开 / 移进该文件夹
//   拖到门户格子 = 移进格子映射的文件夹；拖到普通整理框 = 放到桌面并归进这个框
//   拖到空白 = 同盘移动 / 跨盘复制（Ctrl 复制、Shift 移动）
static void HandleExternalDropFiles(HWND hwnd, const std::vector<std::wstring>& files, POINT pt)
{
    bool handled = false;
    const int hit = g.icons.HitTest((float)pt.x, (float)pt.y);
    int dropFence = g.icons.FenceAt((float)pt.x, (float)pt.y);
    if (dropFence >= 0 && !g.icons.FenceVisible(dropFence)) dropFence = -1;
    {
        char lb[512] = {};
        char nm[160] = {};
        if (hit >= 0) {
            const std::wstring hn = g.icons.ItemName(hit);
            WideCharToMultiByte(CP_UTF8, 0, hn.c_str(), -1, nm, sizeof(nm), nullptr, nullptr);
        }
        snprintf(lb, sizeof(lb), "external drop at (%ld,%ld) files=%d hit=%d name=%s fence=%d portal=%d ctrl=%d shift=%d",
                 pt.x, pt.y, (int)files.size(), hit, hit >= 0 ? nm : "-", dropFence,
                 (hit >= 0 && g.icons.ItemIsPortal(hit)) ? 1 : 0,
                 (GetAsyncKeyState(VK_CONTROL) & 0x8000) ? 1 : 0,
                 (GetAsyncKeyState(VK_SHIFT) & 0x8000) ? 1 : 0);
        LogA(lb);
    }
    if (!files.empty()) {
        char fb[600] = {};
        WideCharToMultiByte(CP_UTF8, 0, files[0].c_str(), -1, fb, sizeof(fb) - 1, nullptr, nullptr);
        std::string fl = "external drop first path: ";
        fl += fb;
        LogA(fl.c_str());
    }
    if (!files.empty() && hit >= 0) {
        if (g.icons.IsRecycleItem(hit)) {
            // 拖到回收站图标：移入回收站（资源管理器原桌面行为：直接进回收站，不再弹确认）
            const int cnt = SendFilesToRecycleBin(files);
            LogA(cnt > 0 ? "drop -> recycle bin: moved files to Recycle Bin" : "drop -> recycle bin failed");
            handled = true;
            g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
        } else {
            handled = OpenFilesWithIcon(g.icons.ItemPath(hit), files);
            if (handled) g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
            if (!handled && g.icons.ItemIsNamespace(hit))
                handled = true;      // 此电脑 / 网络等系统图标：松手不处理（不能像空白那样丢到桌面）
        }
    }
    if (!handled && !files.empty() && dropFence >= 0 && g.icons.FenceIsPortal(dropFence)) {
        // 门户格子（映射的文件夹）：直接移进/复制进它映射的目录
        std::wstring dir = g.icons.PortalView(dropFence);
        if (dir.empty()) dir = g.icons.PortalPath(dropFence);
        if (!dir.empty()) {
            DropFilesToFolder(files, dir);
            handled = true;
            g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
            LogA("drop -> portal fence folder");
        }
    }
    if (!handled && !files.empty()) {
        // 普通整理框 / 空白桌面：放到桌面目录；落在整理框里则顺带归到这个框
        wchar_t desk[MAX_PATH] = {};
        if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) == S_OK) {
            std::vector<std::wstring> destPaths;
            for (const std::wstring& f : files) {
                const size_t slash = f.find_last_of(L"\\/");
                std::wstring base = (slash == std::wstring::npos) ? f : f.substr(slash + 1);
                if (IsRecycleItemPath(f)) {
                    std::wstring orig;
                    if (ReadRecycleOriginalPath(f, orig)) {
                        const std::wstring ob = PathBaseName(orig);
                        if (!ob.empty()) base = ob;
                    }
                }
                if (!base.empty()) destPaths.push_back(std::wstring(desk) + L"\\" + base);
            }
            DropFilesToFolder(files, desk);
            g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height);
            if (dropFence >= 0) {
                RECT fr = {};
                g.icons.FenceRect(dropFence, fr);
                const float fx = (float)(fr.left + fr.right) / 2.0f, fy = (float)(fr.top + fr.bottom) / 2.0f;
                bool any = false;
                for (int i = 0; i < g.icons.Count(); ++i) {
                    const std::wstring ip = g.icons.ItemPath(i);
                    if (ip.empty()) continue;
                    for (const std::wstring& dp : destPaths) {
                        if (_wcsicmp(ip.c_str(), dp.c_str()) == 0) {
                            g.icons.SetItemFence(i, dropFence, fx, fy);
                            any = true;
                            break;
                        }
                    }
                }
                if (any) {
                    g.icons.SaveMap();
                    if (g.cfg.nativeDesk) TidyRealDesktopIcons();
                    LogA("drop files into fence");
                }
            }
        }
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

static void HandleExternalDrop(HWND hwnd, HDROP hd)
{
    const UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
    std::vector<std::wstring> files;
    for (UINT i = 0; i < n; ++i) {
        wchar_t path[MAX_PATH * 4] = {};
        if (DragQueryFileW(hd, i, path, MAX_PATH * 4)) files.push_back(path);
    }
    POINT pt = {};
    DragQueryPoint(hd, &pt);
    ClientToScreen(hwnd, &pt);
    HandleExternalDropFiles(hwnd, files, pt);
    DragFinish(hd);
}

// ---------------------------------------------------------------- 自定义 OLE 拖放目标
// DragAcceptFiles 只接受 CF_HDROP，而「从回收站拖文件到桌面」资源管理器提供的是
// Shell IDList Array（没有 CF_HDROP），默认拖放目标会直接拒绝，连 WM_DROPFILES 都不会来。
// 这里注册自己的 IDropTarget，同时支持 CF_HDROP 和 Shell IDList Array，拖进来再走同一套桌面投放逻辑。
static bool DropDataHasFormat(IDataObject* data, CLIPFORMAT cf)
{
    if (!data || !cf) return false;
    FORMATETC fe = { cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    return data->QueryGetData(&fe) == S_OK;
}

static void LogDropDataFormats(IDataObject* data)
{
    if (!data) return;
    IEnumFORMATETC* en = nullptr;
    if (FAILED(data->EnumFormatEtc(DATADIR_GET, &en)) || !en) return;
    std::string names;
    FORMATETC fe = {};
    ULONG got = 0;
    int guard = 0;
    while (en->Next(1, &fe, &got) == S_OK && guard++ < 40) {
        wchar_t wn[160] = {};
        if (fe.cfFormat >= 0xC000) {
            if (!GetClipboardFormatNameW(fe.cfFormat, wn, 160)) swprintf(wn, 160, L"cf_%u", (unsigned)fe.cfFormat);
        } else {
            swprintf(wn, 160, L"cf_%u", (unsigned)fe.cfFormat);
        }
        char an[200] = {};
        WideCharToMultiByte(CP_UTF8, 0, wn, -1, an, sizeof(an) - 1, nullptr, nullptr);
        if (!names.empty()) names += ", ";
        names += an;
    }
    en->Release();
    LogA(("ole drop unsupported formats: " + names).c_str());
}

static bool ExtractHDropFiles(IDataObject* data, std::vector<std::wstring>& out)
{
    if (!data) return false;
    FORMATETC fe = { CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = {};
    if (FAILED(data->GetData(&fe, &sm))) return false;
    bool any = false;
    HDROP hd = (HDROP)GlobalLock(sm.hGlobal);
    if (hd) {
        const UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        for (UINT i = 0; i < n && i < 4096; ++i) {
            wchar_t buf[MAX_PATH * 4] = {};
            if (DragQueryFileW(hd, i, buf, MAX_PATH * 4)) {
                out.emplace_back(buf);
                any = true;
            }
        }
        GlobalUnlock(sm.hGlobal);
    }
    ReleaseStgMedium(&sm);
    return any;
}

static bool ExtractShellIdListFiles(IDataObject* data, std::vector<std::wstring>& out)
{
    if (!data) return false;
    const UINT cfShellIdList = RegisterClipboardFormatW(L"Shell IDList Array");
    const UINT cfFileGroup = RegisterClipboardFormatW(L"FileGroupDescriptorW");
    (void)cfFileGroup;
    if (!cfShellIdList) return false;
    FORMATETC fe = { (CLIPFORMAT)cfShellIdList, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL };
    STGMEDIUM sm = {};
    if (FAILED(data->GetData(&fe, &sm))) return false;
    bool any = false;
    const CIDA* cida = (const CIDA*)GlobalLock(sm.hGlobal);
    if (cida && cida->cidl > 0 && cida->cidl < 4096) {
        const BYTE* base = (const BYTE*)cida;
        const ITEMIDLIST* parent = (const ITEMIDLIST*)(base + cida->aoffset[0]);
        for (UINT i = 0; i < cida->cidl; ++i) {
            const ITEMIDLIST* child = (const ITEMIDLIST*)(base + cida->aoffset[i + 1]);
            PIDLIST_ABSOLUTE full = ILCombine((PCIDLIST_ABSOLUTE)parent, (PCUIDLIST_RELATIVE)child);
            if (!full) continue;
            wchar_t buf[MAX_PATH * 4] = {};
            bool ok = SHGetPathFromIDListEx(full, buf, MAX_PATH * 4, GPFIDL_DEFAULT) != 0;
            if (!ok) {
                PWSTR name = nullptr;
                if (SUCCEEDED(SHGetNameFromIDList(full, SIGDN_FILESYSPATH, &name)) && name) {
                    wcsncpy(buf, name, MAX_PATH * 4 - 1);
                    ok = true;
                    CoTaskMemFree(name);
                }
            }
            if (ok && buf[0]) {
                out.emplace_back(buf);
                any = true;
            }
            ILFree(full);
        }
        GlobalUnlock(sm.hGlobal);
    }
    ReleaseStgMedium(&sm);
    return any;
}

static bool WallDropWindowAccept(HWND hwnd)
{
    return hwnd && GetPropW(hwnd, L"WallDropAccept") != nullptr;
}

class WallDropTarget : public IDropTarget
{
public:
    explicit WallDropTarget(HWND hwnd) : m_hwnd(hwnd) {}
    virtual ~WallDropTarget() = default;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override
    {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override
    {
        ULONG r = (ULONG)InterlockedDecrement(&m_ref);
        if (r == 0) delete this;
        return r;
    }

    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override
    {
        (void)pt;
        if (!effect) return E_POINTER;
        if (m_data) { m_data->Release(); m_data = nullptr; }
        m_data = data;
        if (m_data) m_data->AddRef();
        const bool hasHdrop = DropDataHasFormat(data, CF_HDROP);
        const bool hasShell = DropDataHasFormat(data, (CLIPFORMAT)RegisterClipboardFormatW(L"Shell IDList Array"));
        if (!WallDropWindowAccept(m_hwnd) || (!hasHdrop && !hasShell)) {
            *effect = DROPEFFECT_NONE;
            return S_OK;
        }
        *effect = DropEffectForKeys(keyState);
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragOver(DWORD keyState, POINTL pt, DWORD* effect) override
    {
        (void)pt;
        if (!effect) return E_POINTER;
        *effect = (m_data && WallDropWindowAccept(m_hwnd)) ? DropEffectForKeys(keyState) : DROPEFFECT_NONE;
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE DragLeave() override
    {
        if (m_data) { m_data->Release(); m_data = nullptr; }
        return S_OK;
    }

    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD keyState, POINTL pt, DWORD* effect) override
    {
        if (!effect) return E_POINTER;
        *effect = DROPEFFECT_NONE;
        if (!WallDropWindowAccept(m_hwnd)) return S_OK;
        std::vector<std::wstring> files;
        if (!ExtractHDropFiles(data, files)) ExtractShellIdListFiles(data, files);
        if (files.empty()) {
            LogDropDataFormats(data);
            return S_OK;
        }
        DWORD eff = DropEffectForKeys(keyState);
        // DropEffectForKeys 返回 COPY|MOVE 时给源一个明确的结果：按住 Ctrl 是复制，否则按移动/还原处理
        if (eff & DROPEFFECT_COPY) eff = (keyState & MK_CONTROL) ? DROPEFFECT_COPY : DROPEFFECT_MOVE;
        POINT p = { pt.x, pt.y };
        HandleExternalDropFiles(m_hwnd, files, p);
        *effect = eff;
        if (m_data) { m_data->Release(); m_data = nullptr; }
        return S_OK;
    }

private:
    static DWORD DropEffectForKeys(DWORD keyState)
    {
        if (keyState & MK_CONTROL) return DROPEFFECT_COPY;
        if (keyState & MK_SHIFT) return DROPEFFECT_MOVE;
        return DROPEFFECT_COPY | DROPEFFECT_MOVE;
    }

    LONG m_ref = 1;
    HWND m_hwnd = nullptr;
    IDataObject* m_data = nullptr;
};

bool WallDropTargetRegister(HWND h, bool acceptDefault)
{
    if (!h) return false;
    WallDropTargetSetAccept(h, acceptDefault);
    if (GetPropW(h, L"WallDropRegistered")) return true;
    RevokeDragDrop(h);
    WallDropTarget* target = new WallDropTarget(h);
    const HRESULT hr = RegisterDragDrop(h, target);
    target->Release();
    if (SUCCEEDED(hr)) {
        SetPropW(h, L"WallDropRegistered", (HANDLE)1);
        LogA("ole drop target registered");
        return true;
    }
    LogA("ole drop target register FAILED");
    return false;
}

void WallDropTargetSetAccept(HWND h, bool on)
{
    if (!h) return;
    SetPropW(h, L"WallDropAccept", on ? (HANDLE)1 : nullptr);
}

// ---------------------------------------------------------------- 壁纸窗口
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT psPaint;
        BeginPaint(hwnd, &psPaint);
        EndPaint(hwnd, &psPaint);
        return 0;
    }
    case WM_SIZE: {
        const int w = LOWORD(lp), h = HIWORD(lp);
        if (w > 0 && h > 0 && (w != g.width || h != g.height)) NotifyResize(w, h);
        return 0;
    }
    case WM_DISPLAYCHANGE:
        EnterOverlay();
        return 0;
    case WM_HOTKEY:
        if (wp == 2 || wp == 6) dwsearch::OpenWindow(g.inst, nullptr);
        else if (wp == 3) TogglePeek(!g_peek);
        else if (wp == 4) { if (g.cfg.featWidgets) widgets::TriggerScreenshot(); }
        else if (wp == 5) {   // Ctrl+Alt+Q：打开屏幕录像（已开着就直接前置，不重复开一个窗口）
            HWND rw = FindWindowW(L"WmScreenRecorder", nullptr);
            if (rw && IsWindow(rw)) {
                if (IsIconic(rw)) ShowWindow(rw, SW_RESTORE);
                ShowWindow(rw, SW_SHOW);
                SetForegroundWindow(rw);
            } else {
                components::OpenScreenRecorder(g.trayHost, Utf8ToWide(g.cfg.shotDir));
            }
            LogA("recorder hotkey (Ctrl+Alt+Q)");
        }
        return 0;
    case WM_DROPFILES:
        HandleExternalDrop(hwnd, (HDROP)wp);
        return 0;
    case WM_APP + 77:          // 第二实例 / 桌面右键「打开 3A 桌面整理」：弹出主菜单
        ShowTrayMenu(false);
        return 0;
    case WM_APP + 86: {        // 桌面快捷方式：--tool-shot 截图 / --tool-note 新建便签
        const int act = (int)wp;
        if (act == 1) widgets::TriggerScreenshot();
        else if (act == 2) {
            if (!g.cfg.featWidgets) FeatureWidgetsSet(true);
            widgets::AddNote();
        }
        return 0;
    }
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    case WM_DESTROY:
        // 窗口被外部销毁（显示驱动重置 / 桌面重建）时不退出，主循环会重建窗口继续跑
        g.hwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void PollKeys()
{
    memcpy(g.keyPrev, g.keyNow, sizeof(g.keyNow));
    memset(g.keyNow, 0, sizeof(g.keyNow));
    // 只轮询真正会被读取的键（HandleHotkeys / KeyPressed）：原来每轮 256 次 GetAsyncKeyState，
    // 空闲等待被子窗口 WM_TIMER 唤醒时白调 250 多次；现在缩到热键 + 配色键 + 桌面导航键。
    static const int kPolled[] = {
        VK_ESCAPE, VK_F2, VK_F3, VK_F4, VK_F9, VK_F10, VK_SPACE, VK_DELETE,
        VK_LEFT, VK_UP, VK_RIGHT, VK_DOWN, VK_HOME, VK_END, VK_RETURN, VK_TAB, VK_BACK,
        VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL,
        VK_MENU, VK_LMENU, VK_RMENU, VK_APPS
    };
    for (int vk : kPolled) {
        if (GetAsyncKeyState(vk) & 0x8000) g.keyNow[vk] = 0x80;
    }
    for (int i = 0; i < kPaletteCount && i < 10; ++i) {
        const int vk = '1' + i;
        if (GetAsyncKeyState(vk) & 0x8000) g.keyNow[vk] = 0x80;
    }
    // 桌面首字母跳转 A-Z + Ctrl+C/X/V 剪贴板键：自绘桌面且光标在桌面上时读，
    // 成本 = 26 次 GetAsyncKeyState/帧，可忽略。覆盖层窗口 NOACTIVATE 前台未必是 Progman，
    // 所以用 overWallpaper 放宽门槛，避免剪贴板快捷键失效。
    if (!g.icons.NativeDesktop() && !g.icons.LaunchpadOpen() &&
        (DesktopOwnsForeground() || g.overWallpaper)) {
        for (int c = (int)'A'; c <= (int)'Z'; ++c) {
            if (GetAsyncKeyState(c) & 0x8000) g.keyNow[c] = 0x80;
        }
    }
    g.mouseDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
}

// ---------------------------------------------------------------- 省电 / 省 GPU
// 精确节流：Sleep 的默认精度是 15.6ms，按 16.6ms 睡会被抬到 ~31ms（60fps 变 32fps），
// 按 33ms 睡会变 47ms（30fps 变 21fps）。高精度可等待定时器不受这个精度限制。
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif
static void PreciseSleep(double seconds)
{
    if (seconds <= 0.0) return;
    if (seconds > 0.2) seconds = 0.2;
    static HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr,
                                                  CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
                                                  TIMER_ALL_ACCESS);
    if (!timer) { Sleep((DWORD)(seconds * 1000.0)); return; }
    LARGE_INTEGER due;
    due.QuadPart = -(LONGLONG)(seconds * 10000000.0);
    if (!SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
        Sleep((DWORD)(seconds * 1000.0));
        return;
    }
    // 定时器可能被别处改过，最多等到截止时间就返回
    WaitForSingleObject(timer, (DWORD)(seconds * 1000.0) + 20);
}

// 壁纸窗口「一个像素都看不见」吗？
// 桌面被一个整屏不透明的窗口盖住（最大化浏览器、游戏、播放器、远程桌面）时，
// 壁纸再画 60fps 也只是在烧显卡，画面没人看得见。这里从最顶层往下扫，
// 碰到第一个覆盖整块屏幕的普通窗口就算被挡住；走到我们自己的窗口说明上面都不挡。
static char g_coverWhy[160] = {};      // 诊断：这次为什么判定成「看不见」

static bool WallpaperHidden()
{
    g_coverWhy[0] = 0;
    if (!g.hwnd) { strcpy(g_coverWhy, "no hwnd"); return true; }
    if (!IsWindowVisible(g.hwnd)) { strcpy(g_coverWhy, "window invisible"); return true; }

    // 桌面分层模式：壁纸已经嵌进 Progman，图标层本来就会压在上面——
    // 用「命中测试」判断永远会得出「被盖住」。这里改成看前台窗口：
    // 只有前台是一个铺满屏幕的普通应用，才算真的看不见，否则都在画。
    if (g.cfg.nativeDesk) {
        HWND fg = GetForegroundWindow();
        if (!fg || !IsWindowVisible(fg) || IsIconic(fg)) return false;
        wchar_t k[64] = {};
        GetClassNameW(fg, k, 64);
        if (!wcscmp(k, L"Progman") || !wcscmp(k, L"WorkerW") ||
            !wcscmp(k, L"SHELLDLL_DefView") || !wcscmp(k, L"SysListView32") ||
            !wcscmp(k, L"WallMotionChrome")) return false;
        if (GetWindowLongW(fg, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) return false;
        RECT r = {};
        if (GetWindowRect(fg, &r) &&
            (r.right - r.left) >= g.width && (r.bottom - r.top) >= g.height) {
            sprintf(g_coverWhy, "foreground fullscreen %ls", k);
            return true;
        }
        return false;
    }

    // 用命中测试来判断，别去看窗口 z 序和类名：
    // 系统里有一堆「整屏、可见、但其实是透明的」XAML 壳窗口
    // （Windows.UI.Core.CoreWindow 之类），按矩形判断会把它们当成遮挡，壁纸直接不画了。
    // WindowFromPoint 走的是真正会被点到的窗口，透明 / 点击穿透的自然就被跳过了。
    // 采 5 个点（中心 + 四角内缩）：只要有一个点落在我们自己的窗口上，就说明壁纸露着。
    const DWORD selfPid = GetCurrentProcessId();
    const int inset = 6;
    const POINT pts[5] = {
        { g.width / 2,    g.height / 2 },
        { inset,          inset },
        { g.width - inset, inset },
        { inset,          g.height - inset },
        { g.width - inset, g.height - inset },
    };
    for (int i = 0; i < 5; ++i) {
        HWND at = WindowFromPoint(pts[i]);
        if (!at) return false;                      // 判不明白就当可见，宁可多画一帧
        DWORD apid = 0;
        GetWindowThreadProcessId(at, &apid);
        if (apid != selfPid) {
            // 桌面壳（Progman / WorkerW / DefView / SysListView32，含 Win+D 顶到前面的原生桌面）：
            // 我们的覆盖层是点击穿透的，命中测试拿到的永远是 explorer 的桌面图标视图；
            // 这正说明壁纸本来就露着（不能算遮挡），否则会把整机壁纸误判成 hidden 直接停画，
            // 点击/拖动都不再响应，Win+D 后也再也恢复不了。
            if (IsShellDesktopWindow(at)) return false;
            continue;                               // 其它程序窗口盖住了这个采样点，继续看剩下的点
        }
        // 落在菜单栏（顶部那条 24px）不算「壁纸露着」：最大化窗口正好压在它下面，
        // 壁纸其实被盖得严严实实，这时候还按 30fps 画就是纯浪费。
        RECT ar = {};
        if (GetWindowRect(at, &ar) &&
            (ar.bottom - ar.top) <= 30 && (ar.right - ar.left) >= g.width / 2) continue;
        return false;                               // 这个点落在我们自己的壁纸 / Dock / 弹窗上
    }
    strcpy(g_coverWhy, "all sample points covered");
    return true;
}

// 读取系统桌面当前「排序方式」（名称/大小/项目类型/日期 + 升降序），供整理格子里图标跟随排序
static bool QueryDesktopSort(int& key, bool& desc)
{
    key = -1; desc = false;
    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_IShellWindows,
                                (void**)&windows)) || !windows) return false;
    bool ok = false;
    VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = CSIDL_DESKTOP;
    VARIANT e; VariantInit(&e);
    long hwnd = 0;
    IDispatch* disp = nullptr;
    if (SUCCEEDED(windows->FindWindowSW(&v, &e, SWC_DESKTOP, &hwnd, SWFO_NEEDDISPATCH, &disp)) && disp) {
        IServiceProvider* sp = nullptr;
        if (SUCCEEDED(disp->QueryInterface(IID_IServiceProvider, (void**)&sp)) && sp) {
            IShellBrowser* sb = nullptr;
            if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, (void**)&sb)) && sb) {
                IShellView* sv = nullptr;
                if (SUCCEEDED(sb->QueryActiveShellView(&sv)) && sv) {
                    IFolderView2* fv = nullptr;
                    if (SUCCEEDED(sv->QueryInterface(IID_IFolderView2, (void**)&fv)) && fv) {
                        SORTCOLUMN cols[4] = {};
                        const HRESULT shr = fv->GetSortColumns(cols, 1);
                        if (SUCCEEDED(shr)) {
                            static const GUID gName = {0xB725F130,0x47EF,0x101A,{0xA5,0xF1,0x02,0x60,0x8C,0x9E,0xEB,0xAC}};
                            static const GUID gType = {0x28636AA6,0x953D,0x11D2,{0xB5,0xD6,0x00,0xC0,0x4F,0xD9,0x18,0xD0}};
                            const PROPERTYKEY& pk = cols[0].propkey;
                            if (IsEqualGUID(pk.fmtid, gName)) {
                                if (pk.pid == 10) key = 0;
                                else if (pk.pid == 12) key = 1;
                                else if (pk.pid == 14) key = 3;
                            } else if (IsEqualGUID(pk.fmtid, gType) && (pk.pid == 4 || pk.pid == 7)) {
                                key = 2;
                            }
                            desc = (cols[0].direction == SORT_DESCENDING);
                            ok = (key >= 0);
                        }
                        fv->Release();
                    }
                    sv->Release();
                }
                sb->Release();
            }
            sp->Release();
        }
        disp->Release();
    }
    windows->Release();
    return ok;
}

// 桌面分层：把栅栏里登记的图标摆回真桌面的对应位置（Fences 语义——挪图标，不动文件）。
// 系统默认「自动排列」会立刻把图标收回自己的网格，所以先关掉它；对齐网格可以保留。
// 【旧实现，保留参考】走 IFolderView2::SelectAndPositionItems —— 本机实测返回 S_OK 但图标不动。
static void TidyRealDesktopIconsViaFolderView()
{
    if (!g.cfg.nativeDesk || g.icons.Count() <= 0) return;

    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                IID_IShellWindows, (void**)&windows)) || !windows) {
        LogA("native tidy: no shellwindows");
        return;
    }

    VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = CSIDL_DESKTOP;
    VARIANT e; VariantInit(&e);
    long desk = 0;
    IDispatch* disp = nullptr;
    IFolderView2* fv = nullptr;
    HRESULT hrFind = windows->FindWindowSW(&v, &e, SWC_DESKTOP, &desk, SWFO_NEEDDISPATCH, &disp);
    if (SUCCEEDED(hrFind) && disp) {
        IServiceProvider* sp = nullptr;
        if (SUCCEEDED(disp->QueryInterface(IID_IServiceProvider, (void**)&sp)) && sp) {
            IShellBrowser* sb = nullptr;
            if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, (void**)&sb)) && sb) {
                IShellView* sv = nullptr;
                if (SUCCEEDED(sb->QueryActiveShellView(&sv)) && sv) {
                    sv->QueryInterface(IID_IFolderView2, (void**)&fv);
                    sv->Release();
                }
                sb->Release();
            }
            sp->Release();
        }
        disp->Release();
    }
    windows->Release();
    if (!fv) {
        char b[128];
        sprintf(b, "native tidy: no folder view hr=0x%08X", (unsigned)hrFind);
        LogA(b);
        return;
    }

    HRESULT hrFlags = fv->SetCurrentFolderFlags(FWF_AUTOARRANGE, 0);
    {
        DWORD fl = 0;
        const HRESULT hrGet = fv->GetCurrentFolderFlags(&fl);
        char fb[160];
        sprintf(fb, "native tidy: flags hr=0x%08X get=0x%08X fl=0x%08lX (autoarrange=%d)", (unsigned)hrFlags,
                (unsigned)hrGet, (unsigned long)fl, (fl & FWF_AUTOARRANGE) ? 1 : 0);
        LogA(fb);
    }

    // 关掉图标视图自身的自动排列（LVS_AUTOARRANGE）。只清 folder flag 不够——
    // 老系统上列表视图还留着这个样式，SetItemPosition 设完立刻被排回左上角一列。
    {
        HWND defview = FindWindowExW(FindWindowW(L"Progman", nullptr), nullptr, L"SHELLDLL_DefView", nullptr);
        if (!defview) {
            struct Ctx { HWND found; } ctx = { nullptr };
            EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                Ctx* c = (Ctx*)lp;
                if (HWND d = FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr)) { c->found = d; return FALSE; }
                return TRUE;
            }, (LPARAM)&ctx);
            defview = ctx.found;
        }
        if (defview) {
            HWND lv = FindWindowExW(defview, nullptr, L"SysListView32", nullptr);
            if (lv) {
                LONG st = GetWindowLongW(lv, GWL_STYLE);
                if ((st & LVS_AUTOARRANGE) && SetWindowLongW(lv, GWL_STYLE, st & ~LVS_AUTOARRANGE)) {
                    InvalidateRect(lv, nullptr, TRUE);
                    LogA("native tidy: auto-arrange off (LVS_AUTOARRANGE cleared)");
                }
            }
        }
    }

    IShellFolder* deskFolder = nullptr;
    if (FAILED(fv->GetFolder(IID_IShellFolder, (void**)&deskFolder)) || !deskFolder) {
        fv->Release();
        LogA("native tidy: no folder");
        return;
    }

    int placed = 0, tried = 0;
    for (int i = 0; i < g.icons.Count(); ++i) {
        if (!g.icons.ItemInFence(i)) continue;
        const std::wstring path = g.icons.ItemPath(i);
        if (path.empty()) continue;               // 此电脑 / 回收站这类虚拟项没有路径，交给系统自己摆
        ++tried;
        PIDLIST_RELATIVE pidl = nullptr;
        DWORD eaten = 0;
        if (FAILED(deskFolder->ParseDisplayName(nullptr, nullptr, (LPWSTR)path.c_str(),
                                                &eaten, &pidl, nullptr)) || !pidl) continue;
        POINT pt = { (LONG)g.icons.ItemX(i), (LONG)g.icons.ItemY(i) };
        if (SUCCEEDED(fv->SelectAndPositionItems(1, (PCUITEMID_CHILD_ARRAY)&pidl, &pt, SVSI_POSITIONITEM)))
            ++placed;
        CoTaskMemFree(pidl);
    }
    char buf[128];
    sprintf(buf, "native tidy: placed %d/%d", placed, tried);
    LogA(buf);

    {   // 调试：摆放完成后立刻回读一下 explorer 记录的位置（必须用视图自己的 pidl 查）
        static int readBackN = 0;
        if (readBackN < 0) {
            int cnt = 0;
            fv->ItemCount(SVGIO_ALLVIEW, &cnt);
            for (int i = 0; i < cnt && readBackN < 20; ++i) {
                PITEMID_CHILD vp = nullptr;
                if (FAILED(fv->Item(i, &vp)) || !vp) continue;
                POINT rp = { 0, 0 };
                if (SUCCEEDED(fv->GetItemPosition(vp, &rp))) {
                    wchar_t pbuf[1024] = {};
                    STRRET sr; ZeroMemory(&sr, sizeof(sr));
                    if (SUCCEEDED(deskFolder->GetDisplayNameOf(vp, SHGDN_FORPARSING, &sr)) &&
                        SUCCEEDED(StrRetToBufW(&sr, vp, pbuf, 1024))) {
                        const int idx = g.icons.ItemIndexByPath(pbuf);
                        if (idx >= 0 && g.icons.ItemInFence(idx)) {
                            char d[200];
                            sprintf(d, "tidy readback idx=%d grp=%d want=(%d,%d) got=(%ld,%ld)", idx,
                                    g.icons.ItemGroup(idx), (int)g.icons.ItemX(idx), (int)g.icons.ItemY(idx), rp.x, rp.y);
                            LogA(d);
                            ++readBackN;
                        }
                    }
                }
                CoTaskMemFree(vp);
            }
        }
    }

    deskFolder->Release();
    fv->Release();
}

static bool GetDeskFolderView(IFolderView2** fvOut, IShellFolder** folderOut);

// 系统桌面若开着「自动排列图标」(FWF_AUTOARRANGE)，explorer 会把所有图标强行收进它自己的
// 密集网格，我们设的任何坐标都会被立刻冲掉（实测 2026-12-19）。同时也要关掉「将图标与网格对齐」
// (FWF_SNAPTOGRID)：勾着它时 LVM_SETITEMPOSITION 的任意坐标会被 explorer 吸附到它的格网上，
// 真桌面模式就没法像自绘模式那样把框/标题条摆到屏幕最顶部（会空出一整行网格，实测）。
static void EnsureDesktopAutoArrangeOff()
{
    IFolderView2* fv = nullptr;
    if (!GetDeskFolderView(&fv, nullptr) || !fv) return;
    DWORD fl = 0;
    const DWORD kRelayoutFlags = FWF_AUTOARRANGE | FWF_SNAPTOGRID;
    if (SUCCEEDED(fv->GetCurrentFolderFlags(&fl)) && (fl & kRelayoutFlags)) {
        const HRESULT hr = fv->SetCurrentFolderFlags(kRelayoutFlags, 0);
        DWORD now = 0;
        fv->GetCurrentFolderFlags(&now);
        char fb[176];
        sprintf(fb, "native tidy: auto-arrange/snap off hr=0x%08X flags 0x%08lX -> 0x%08lX", (unsigned)hr,
                (unsigned long)fl, (unsigned long)now);
        LogA(fb);
        // 顺手写回注册表里的桌面视图 Bag，免得 explorer 重启后又从旧值恢复「自动排列 / 对齐网格」
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\Shell\\Bags\\1\\Desktop",
                          0, KEY_READ | KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            DWORD v = fl & ~(DWORD)kRelayoutFlags;
            RegSetValueExW(k, L"FFlags", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
            RegCloseKey(k);
        }
    }
    fv->Release();
}

// 系统桌面此刻是否处于"自动排列 / 排序"状态（LVS_AUTOARRANGE，或 LVS_SORTASCENDING/DESCENDING）。
// 用户点「查看 → 自动排列图标」，或点「排序方式 → 名称/大小/项目类型/修改日期」，explorer 都会
// 立刻把全桌图标重排成左上角密集网格（框里的真图标被整体拽出来）。两种都靠样式位识别，不碰 COM。
static const LONG kExplorerRelayoutStyles = LVS_AUTOARRANGE | LVS_SORTASCENDING | LVS_SORTDESCENDING;
static bool ExplorerAutoArrangeOn()
{
    HWND lv = FindDesktopListView();
    return lv && (GetWindowLongW(lv, GWL_STYLE) & kExplorerRelayoutStyles) != 0;
}

// 只认「自动排列图标」这一项勾选（LVS_AUTOARRANGE）；「排序方式」的样式位不算
static bool ExplorerAutoArrangeBit()
{
    HWND lv = FindDesktopListView();
    return lv && (GetWindowLongW(lv, GWL_STYLE) & LVS_AUTOARRANGE) != 0;
}

// 真桌面守护：用户在 Windows 桌面右键「查看 → 自动排列图标」时，explorer 会当场把所有图标
// 冲成左上角密集网格——框里的真图标全被拽出来；若不拦截，900ms 后的归属同步会把它们当成
// "被拖出框"写回散放，框就变空了（实测 2026-12-19 用户反馈）。这里高频盯 LVS_AUTOARRANGE：
// 一发现就关掉（含写回注册表 Bag），不动归属，并把真图标摆回模型位置 → 框里的图标原样保留。
// 恢复期：从发现系统自动排列到真图标全部摆回模型位置之间，归属同步一律不采样
static DWORD g_arrGuardUntil = 0;
static DWORD g_arrGuardLastTry = 0;
static bool g_tidyRetry;               // 定义见后文（explorer 重启/格网被改后待重新整理真图标）
static void ApplyExplorerGridMetrics();   // 实测 explorer 图标格网（间距 + 原点）并让模型重排
static bool ExplorerAutoArrangeRecovering()
{
    if (ExplorerAutoArrangeOn()) return true;
    if (g_arrGuardUntil) {
        if ((LONG)(GetTickCount() - g_arrGuardUntil) < 0) return true;
        g_arrGuardUntil = 0;
    }
    return false;
}

static void GuardExplorerAutoArrange()
{
    if (!g.cfg.featTidy) return;
    if (!g.cfg.nativeDesk || g.icons.Style() != 0 || g.icons.LaunchpadOpen() || g.icons.IconsHidden()) return;
    if (g.icons.Count() <= 0) return;
    // 外部程序（如腾讯桌面整理）会把真图标的 SysListView32 藏起来、换成它自己的自绘虚拟图标层；
    // 它一退出，真图标就一直是隐藏的（桌面空白）。我们处于"显示图标"状态时发现列表被藏了就立刻恢复。
    {
        static bool lvShownLogged = false;
        HWND lv0 = FindDesktopListView();
        if (lv0 && !IsWindowVisible(lv0)) {
            ShowWindowAsync(lv0, SW_SHOW);
            if (!lvShownLogged) { lvShownLogged = true; LogA("native guard: desktop icon list hidden externally -> shown again"); }
        }
    }
    // 工作区/任务栏/菜单栏变化时 explorer 会重算图标间距（实测 76x98 → 76x102）并把图标重吸附到新格网：
    // 模型格网必须跟着换，再把图标摆回框里，否则框和图标会错位半格。
    {
        static DWORD lastGridChk = 0;
        const DWORD tk = GetTickCount();
        if ((DWORD)(tk - lastGridChk) >= 1000) {
            lastGridChk = tk;
            HWND lvg = FindDesktopListView();
            if (lvg) {
                const LRESULT sp = LvSendTimeout(lvg, LVM_GETITEMSPACING, 0, 0, 30);
                if (sp >= 0) {
                const int gw = (int)(sp & 0xFFFF), gh = (int)((sp >> 16) & 0xFFFF);
                if (gw >= 48 && gh >= 48 && g.icons.ExplorerGridValid() &&
                    (gw != g.icons.GridW() || gh != g.icons.GridH())) {
                    char gb[144];
                    sprintf(gb, "native grid: explorer spacing %dx%d -> %dx%d, re-align",
                            g.icons.GridW(), g.icons.GridH(), gw, gh);
                    LogA(gb);
                    ApplyExplorerGridMetrics();
                    g.icons.SaveMap();
                    g_tidySilent = true;
                    TidyRealDesktopIcons();
                    g_tidySilent = false;
                    return;
                }
                }
            }
        }
    }
    // 用户单独把「将图标与网格对齐」勾回来（没有触发自动排列样式位）时也要关掉：
    // 真桌面的顶部布局依赖任意坐标，一旦被 explorer 吸附就会整体错位。
    if (!ExplorerAutoArrangeOn()) {
        static DWORD lastFlagChk = 0;
        const DWORD tf = GetTickCount();
        if ((DWORD)(tf - lastFlagChk) >= 1000) {
            lastFlagChk = tf;
            IFolderView2* fv = nullptr;
            if (GetDeskFolderView(&fv, nullptr) && fv) {
                DWORD fl = 0;
                const bool bad = SUCCEEDED(fv->GetCurrentFolderFlags(&fl)) && (fl & (FWF_AUTOARRANGE | FWF_SNAPTOGRID));
                fv->Release();
                if (bad) {
                    EnsureDesktopAutoArrangeOff();
                    g_tidyRetry = true;
                    LogA("native guard: explorer auto-arrange/snap flag re-enabled -> off, re-tidy scheduled");
                    return;
                }
            }
        }
    }
    const DWORD now = GetTickCount();
    if (ExplorerAutoArrangeOn()) {
        HWND lv0 = FindDesktopListView();
        const LONG st0 = lv0 ? GetWindowLongW(lv0, GWL_STYLE) : 0;
        char gb[192];
        sprintf(gb, "native guard: explorer relayout style 0x%lX (auto-arrange/sort) ON -> off, keep fence membership",
                (unsigned long)(st0 & kExplorerRelayoutStyles));
        LogA(gb);
        if (st0 & LVS_AUTOARRANGE) {
            // 用户点了「查看 → 自动排列图标」不是要它把图标冲出框：先把每个格子和散放图标按它自动排齐，
            // 再关掉 explorer 的自动排列（否则 explorer 会一直把真图标拽回自己的密集网格），最后摆回新布局
            g.icons.SetAutoArrange(true);
            g.icons.AutoArrangeAll();
            g.icons.SaveMap();
            LogA("native guard: auto-arrange ON -> fences + loose icons arranged");
        }
        EnsureDesktopAutoArrangeOff();
        HWND lv = FindDesktopListView();
        if (lv) {
            const LONG st = GetWindowLongW(lv, GWL_STYLE);
            if (st & kExplorerRelayoutStyles) {
                SetWindowLongW(lv, GWL_STYLE, st & ~kExplorerRelayoutStyles);
                InvalidateRect(lv, nullptr, TRUE);
            }
        }
        g_arrGuardUntil = now + 8000;   // 给 explorer 一点时间稳定下来，期间反复摆回
        g_arrGuardLastTry = 0;
    }
    if (g_arrGuardUntil == 0) return;
    if ((LONG)(now - g_arrGuardUntil) >= 0) { g_arrGuardUntil = 0; LogA("native guard: restore timeout"); return; }
    if (g.fenceIdx >= 0 || g.mouseDown || (g_lbDown && g_lbDrag)) return;   // 用户正操作，稍后再说
    if (g_arrGuardLastTry && now - g_arrGuardLastTry < 400) return;
    g_arrGuardLastTry = now;
    if (TidyRealDesktopIcons()) {          // 收敛（全部落回目标格）才算还原完成
        g_arrGuardUntil = 0;
        LogA("native guard: icons restored, fence membership kept");
    }
}

// 自动排列后的持续守护：核对真桌面图标是否仍落在模型算好的目标坐标上。
// explorer 在「自动排列图标」关掉后的异步刷新里，会从注册表 Bag\IconLayouts 恢复旧的手动布局，
// 把散放图标挪回旧位置（第一列顶部空出一截）；发现漂移就静默重摆一次，直到真图标与模型一致。
static void MaintainAutoArrangeLayout()
{
    if (!g.cfg.featTidy) return;
    if (!g.cfg.nativeDesk || g.icons.Count() <= 0) return;
    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts) || names.empty()) return;

    const int cnt = g.icons.Count();
    int checked = 0, off = 0;
    for (int i = 0; i < cnt; ++i) {
        const std::wstring nm = g.icons.ItemName(i);
        if (nm.empty()) continue;
        const LONG tx = (LONG)llround(g.icons.ItemX(i));
        const LONG ty = (LONG)llround(g.icons.ItemY(i));
        if (tx <= 0 && ty <= 0) continue;
        for (size_t k = 0; k < names.size(); ++k) {
            if (names[k] != nm) continue;
            ++checked;
            if (pts[k].x != tx || pts[k].y != ty) ++off;
            break;
        }
    }
    if (checked <= 0 || off == 0) return;      // 没有漂移：不动桌面
    // 连续补摆退避：若 explorer 反复把布局改回去，不要每 1.2s 就抢一次（会让桌面图标一直闪/像卡住）
    static DWORD s_lastRestore = 0, s_winStart = 0;
    static int s_restoresInWin = 0;
    const DWORD tnow = GetTickCount();
    if (s_restoresInWin >= 4 && (DWORD)(tnow - s_lastRestore) < 1200) {
        if ((DWORD)(tnow - s_winStart) < 20000) return;   // 20s 内最多补摆 4 次，之后歇 15s
        s_winStart = tnow; s_restoresInWin = 0;
    }
    if (!s_winStart || (DWORD)(tnow - s_winStart) > 20000) { s_winStart = tnow; s_restoresInWin = 0; }
    s_lastRestore = tnow;
    ++s_restoresInWin;
    g_tidySilent = true;
    const bool ok = TidyRealDesktopIcons();
    g_tidySilent = false;
    if (ok) {
        char b[128];
        sprintf(b, "native auto-arrange watch: %d icon(s) drifted -> restored", off);
        LogA(b);
    }
}

// 自绘桌面（覆盖层）模式：图标是我们自己画的，Windows 菜单「自动排列图标」只改了 explorer 的样式位，
// 画面上毫无反应（用户反馈「自动排列没有自动排列图标」）。这里 ~350ms 对一次勾选状态：
//   勾上 → 每个整理格子按排序键排齐 + 桌面散放图标列优先紧凑排齐，并持续保持（之后每次布局都自动排）
//   取消 → 交还手动摆放（拖动后留空位）
static void SyncWindowsAutoArrange()
{
    if (!g.cfg.featTidy) return;
    if (g.icons.Style() != 0 || g.icons.LaunchpadOpen() || g.icons.IconsHidden()) return;
    const bool on = ExplorerAutoArrangeBit();
    if (g_syncAutoLastOn == (int)on) return;
    // 正在拖图标 / 拖框：等松手后再排，别把正在拖的东西弹走
    if (on && (g.mouseDown || g.fenceIdx >= 0 || (g_lbDown && g_lbDrag))) return;
    const int prev = g_syncAutoLastOn;
    g_syncAutoLastOn = (int)on;
    {
        char b[160];
        if (prev < 0) sprintf(b, "auto-arrange: Windows menu %s at startup", on ? "checked" : "unchecked");
        else          sprintf(b, "auto-arrange: Windows menu %s -> %s", prev ? "checked" : "unchecked", on ? "checked" : "unchecked");
        LogA(b);
    }
    g.icons.SetAutoArrange(on);
    // 只有用户刚刚把「自动排列图标」勾上（0 → 1）才整体排一次；启动时（prev < 0）只记录状态不重排，
    // 桌面上已有的布局 / 追加在末尾的新文件都保持原样（用户：不要重新排布，除非刷新）
    if (on && prev == 0) {
        g.icons.AutoArrangeAll();
        g.icons.SaveMap();
        LogA("auto-arrange: every fence + loose icons arranged");
    }
}

static bool g_gridLogged = false;
// 把模型网格对齐到 explorer 真实的图标格：间距 (LVM_GETITEMSPACING) + 格网原点（图标坐标对格距的余数）。
// explorer 手动摆放时会把坐标吸附到 ox + gw*k / oy + gh*r；模型必须用同一套格点，否则每个图标
// 都会被 explorer 再吸偏一次（框内左右留白不对称、两列吸进同一格、Tidy 反复挪不收敛）。
// 注意：自动排列/排序开着时读回来的坐标是自动排版相位（本机 (0,5)），关掉后才是手动摆放相位 (14,2)，
// 所以这里先把重排样式清掉再读。
static void ApplyExplorerGridMetrics()
{
    HWND lv = FindDesktopListView();
    if (!lv) return;
    // 真桌面模式才去关 explorer 自己的「自动排列 / 对齐网格」；自绘桌面（覆盖层）只读取它的图标间距，
    // 不动用户的 Windows 桌面设置（自动排列图标勾选状态由 SyncWindowsAutoArrange 镜像）
    const bool nativeMode = g.cfg.nativeDesk && g.icons.NativeDesktop();
    if (nativeMode) {
        EnsureDesktopAutoArrangeOff();
        const LONG st = GetWindowLongW(lv, GWL_STYLE);
        if (st & kExplorerRelayoutStyles) {
            SetWindowLongW(lv, GWL_STYLE, st & ~kExplorerRelayoutStyles);
            InvalidateRect(lv, nullptr, TRUE);
        }
    }
    const LRESULT r = LvSendTimeout(lv, LVM_GETITEMSPACING, 0, 0, 100);
    if (r < 0) return;
    const int cx = (int)(r & 0xFFFF), cy = (int)((r >> 16) & 0xFFFF);
    if (cx < 48 || cx > 240 || cy < 48 || cy > 260) return;

    // 格网原点 = 散放图标坐标对格距的余数的众数（个别图标被挤歪也不会带偏全盘）。
    // 注意只统计散放图标：框内图标坐标是我们按模型摆的，不一定是 explorer 格点相位，
    // 掺进来会让众数被框内坐标带偏（实测出现过 (3,50)/(4,79) 这种假原点）。
    int ox = 0, oy = 0;
    {
        std::vector<std::wstring> names;
        std::vector<POINT> pts;
        if (LvReadItems(names, &pts) && !pts.empty()) {
            std::map<int, int> histX, histY;
            int samples = 0;
            for (size_t k = 0; k < pts.size(); ++k) {
                int idx = -1;
                for (int i = 0; i < g.icons.Count(); ++i)
                    if (g.icons.ItemName(i) == names[k]) { idx = i; break; }
                if (idx < 0 || g.icons.ItemGroup(idx) >= 0 || g.icons.ItemPortal(idx)) continue;
                ++histX[((pts[k].x % cx) + cx) % cx];
                ++histY[((pts[k].y % cy) + cy) % cy];
                ++samples;
            }
            if (samples > 0) {
                int best = 0;
                for (const auto& kv : histX) if (kv.second > best) { best = kv.second; ox = kv.first; }
                best = 0;
                for (const auto& kv : histY) if (kv.second > best) { best = kv.second; oy = kv.first; }
            }
        }
    }
    g.icons.SetExplorerGrid(ox, oy, cx, cy);   // 内部会按新格网重排模型（框 + 散放图标）
    if (!g_gridLogged) {
        g_gridLogged = true;
        char b[144];
        sprintf(b, "grid: explorer cell %dx%d origin (%d,%d) native=%d", cx, cy, ox, oy, nativeMode ? 1 : 0);
        LogA(b);
    }
}

// 新版整理：走跨进程列表视图消息
//   LVM_GETITEMTEXTW     读每个 index 的显示名（和模型里的显示名对上）
//   LVM_SETITEMPOSITION  把图标摆到模型坐标（SelectAndPositionItems 在本机不生效，这个是实测有效的）
static bool TidyRealDesktopIcons()
{
    if (!g.cfg.featTidy) return true;
    if (!g.cfg.nativeDesk || g.icons.Count() <= 0) return true;

    // 先关系统「自动排列图标」，否则摆完立刻被 explorer 冲回密集网格
    EnsureDesktopAutoArrangeOff();
    ApplyExplorerGridMetrics();

    HWND lv = FindDesktopListView();
    if (!lv) { LogA("native tidy: no SysListView32"); return false; }

    // 关掉图标视图自身的自动排列 / 排序样式，否则设完位置可能立刻被排回网格
    LONG st = GetWindowLongW(lv, GWL_STYLE);
    if ((st & kExplorerRelayoutStyles) && SetWindowLongW(lv, GWL_STYLE, st & ~kExplorerRelayoutStyles)) {
        InvalidateRect(lv, nullptr, TRUE);
        LogA("native tidy: auto-arrange/sort style cleared");
    }

    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts) || names.empty()) { LogA("native tidy: lv read failed"); return false; }
    // 一次性校准：清掉模型里 explorer 实际没有的散放幽灵项（Win11 默认隐藏的「网络 / 用户文件夹」），
    // 它们占着 icons.ini 的 @new 坐标会让桌面第一列出现空洞。缺失集合连续两次一致才清，避免同步抖动期误删。
    {
        static bool s_pruned = false;
        static std::vector<std::wstring> s_missing;
        if (!s_pruned && names.size() >= 10 && g.icons.Count() > (int)names.size()) {
            std::vector<std::wstring> missing;
            for (int i = 0; i < g.icons.Count(); ++i) {
                const std::wstring nm = g.icons.ItemName(i);
                if (nm.empty() || g.icons.ItemGroup(i) >= 0 || g.icons.ItemPortal(i)) continue;  // 只清散放项，框内/门户不动
                bool found = false;
                for (size_t k = 0; k < names.size(); ++k) if (names[k] == nm) { found = true; break; }
                if (!found) missing.push_back(nm);
            }
            std::sort(missing.begin(), missing.end());
            if (!missing.empty() && missing == s_missing) {
                if (g.icons.PruneGhostLoose(names)) {
                    s_pruned = true;
                    LogA("native tidy: ghost loose items pruned");
                    return TidyRealDesktopIcons();   // 模型已重排，按新布局重新摆一遍
                }
            } else {
                s_missing = missing;
            }
        }
    }
    // explorer 的自动排列与「对齐网格」都已关闭（EnsureDesktopAutoArrangeOff），模型坐标直接写过去即可，
    // 不能再吸附到 explorer 的旧格点：那会把框整体压回下一行（顶部空一整行）。
    const int gw = g.icons.GridW(), gh = g.icons.GridH();
    const int ox = g.icons.GridOriginX(), oy = g.icons.GridOriginY();

    int placed = 0, tried = 0, nomatch = 0;
    const int cnt = g.icons.Count();
    std::vector<LONG> tx((size_t)cnt, -1), ty((size_t)cnt, -1);
    for (int i = 0; i < cnt; ++i) {
        const std::wstring nm = g.icons.ItemName(i);
        if (nm.empty()) continue;
        LONG wx = (LONG)llround(g.icons.ItemX(i)), wy = (LONG)llround(g.icons.ItemY(i));
        if (wx < 0) wx = 0;
        if (wy < 0) wy = 0;
        if (wx == 0 && wy == 0) continue;          // 没布过位置的不动
        int hit = -1;
        for (size_t k = 0; k < names.size(); ++k) if (names[k] == nm) { hit = (int)k; break; }
        if (hit < 0) { ++nomatch; continue; }
        ++tried;
        tx[(size_t)i] = wx; ty[(size_t)i] = wy;
    }

    // 摆放策略（一次算完，少挪不乱跳）：系统重排后框内图标全被冲到外面、目标格上可能还压着别的图标。
    // 老办法是 12 趟反复"盲摆"（实测 105+140 次移动、看得到图标飞 2.5 秒）。改成先建占位表：
    //   阶段1：目标格空着的直接摆过去（反复扫到没有进展）；
    //   阶段2：互相占位的（换位/环）先把其中一个临时挪到一个空格，腾出它的格子再回阶段1；
    // 最后复核落位数。本来都已在位时一次 SendMessage 都不会发。
    std::vector<int> lvIdx((size_t)cnt, -1);        // 模型下标 → 列表视图下标（-1 = 桌面上没这个图标）
    for (int i = 0; i < cnt; ++i) {
        if (tx[(size_t)i] < 0) continue;
        const std::wstring nm = g.icons.ItemName(i);
        for (size_t k = 0; k < names.size(); ++k)
            if (names[k] == nm) { lvIdx[(size_t)i] = (int)k; break; }
    }
    auto cellOf = [](LONG x, LONG y) { return std::make_pair(x / 4, y / 4); };
    std::map<std::pair<LONG, LONG>, int> occ;        // 占位表：格子 → 列表视图下标
    for (size_t k = 0; k < names.size(); ++k) occ[cellOf(pts[k].x, pts[k].y)] = (int)k;

    int moved = 0;
    auto moveItem = [&](int hit, LONG nx, LONG ny) {
        LvSendTimeout(lv, LVM_SETITEMPOSITION, (WPARAM)hit, MAKELPARAM((short)nx, (short)ny), 60);
        ++moved;
        auto it = occ.find(cellOf(pts[hit].x, pts[hit].y));
        if (it != occ.end() && it->second == hit) occ.erase(it);
        pts[hit].x = nx; pts[hit].y = ny;
        occ[cellOf(nx, ny)] = hit;
    };
    std::vector<int> pend;
    for (int i = 0; i < cnt; ++i) {
        if (lvIdx[(size_t)i] < 0) continue;
        const int k = lvIdx[(size_t)i];
        if (pts[k].x == tx[(size_t)i] && pts[k].y == ty[(size_t)i]) continue;   // 已在位
        pend.push_back(i);
    }
    std::vector<char> done(pend.size(), 0);
    int remain = (int)pend.size();
    auto drain = [&]() {
        for (bool prog = true; prog && remain > 0; ) {
            prog = false;
            for (size_t p = 0; p < pend.size(); ++p) {
                if (done[p]) continue;
                const int i = pend[p];
                if (occ.find(cellOf(tx[(size_t)i], ty[(size_t)i])) == occ.end()) {
                    moveItem(lvIdx[(size_t)i], tx[(size_t)i], ty[(size_t)i]);
                    done[p] = 1; --remain; prog = true;
                }
            }
        }
    };
    drain();
    const LONG scrW = GetSystemMetrics(SM_CXSCREEN), scrH = GetSystemMetrics(SM_CYSCREEN);
    for (int guard = 0; remain > 0 && guard < 128; ++guard) {
        // 找屏幕内的一个空格（从右下往左上扫 explorer 网格），临时停放一个待挪图标
        LONG fx = -1, fy = -1;
        if (gw >= 48 && gh >= 48) {
            for (LONG cy = oy + gh * ((scrH - oy - 1) / gh); cy >= oy && fx < 0; cy -= gh)
                for (LONG cx = ox + gw * ((scrW - ox - 1) / gw); cx >= ox; cx -= gw)
                    if (occ.find(cellOf(cx, cy)) == occ.end()) { fx = cx; fy = cy; break; }
        }
        if (fx < 0) break;                           // 桌面满了（极少见）：交给下一次同步
        size_t p0 = 0;
        while (p0 < pend.size() && done[p0]) ++p0;
        if (p0 >= pend.size()) break;
        moveItem(lvIdx[(size_t)pend[p0]], fx, fy);
        drain();
    }
    placed = moved;
    (void)placed;
    // 收尾复核：数一遍最终真正落在目标格上的图标（moves 是跨趟累计的移动次数，多趟换位时会大于图标数）
    int ok = 0;
    if (LvReadItems(names, &pts)) {
        for (int i = 0; i < cnt; ++i) {
            if (tx[(size_t)i] < 0) continue;
            const std::wstring nm = g.icons.ItemName(i);
            for (size_t k = 0; k < names.size(); ++k)
                if (names[k] == nm) { if (pts[k].x == tx[(size_t)i] && pts[k].y == ty[(size_t)i]) ++ok; break; }
        }
    }
    char buf[160];
    sprintf(buf, "native tidy: lv placed %d/%d (nomatch %d, moves %d)", ok, tried, nomatch, placed);
    if (!g_tidySilent) LogA(buf);
    return tried > 0 && ok >= tried;   // 只有全部落在目标格才算收敛（自动排列守护靠它判断是否还原完成）
}

// ---------------------------------------------------------------- 真桌面归属同步
// 语义（对标 Fences / NoFences）：图标始终是桌面上的真图标，我们只记「它属于哪个框」。
// 用户把图标拖进框 → 记归属并排放整齐；拖出框 → 取消归属，留在原地。

static bool GetDeskFolderView(IFolderView2** fvOut, IShellFolder** folderOut)
{
    *fvOut = nullptr; if (folderOut) *folderOut = nullptr;
    IShellWindows* windows = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL,
                                IID_IShellWindows, (void**)&windows)) || !windows) return false;
    VARIANT v; VariantInit(&v); v.vt = VT_I4; v.lVal = CSIDL_DESKTOP;   // 必须 CSIDL_DESKTOP，不是 SWC_DESKTOP
    VARIANT e; VariantInit(&e);
    long desk = 0;
    IDispatch* disp = nullptr;
    IFolderView2* fv = nullptr;
    if (SUCCEEDED(windows->FindWindowSW(&v, &e, SWC_DESKTOP, &desk, SWFO_NEEDDISPATCH, &disp)) && disp) {
        IServiceProvider* sp = nullptr;
        if (SUCCEEDED(disp->QueryInterface(IID_IServiceProvider, (void**)&sp)) && sp) {
            IShellBrowser* sb = nullptr;
            if (SUCCEEDED(sp->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, (void**)&sb)) && sb) {
                IShellView* sv = nullptr;
                if (SUCCEEDED(sb->QueryActiveShellView(&sv)) && sv) {
                    sv->QueryInterface(IID_IFolderView2, (void**)&fv);
                    sv->Release();
                }
                sb->Release();
            }
            sp->Release();
        }
        disp->Release();
    }
    windows->Release();
    if (!fv) return false;
    if (folderOut) {
        IShellFolder* f = nullptr;
        if (FAILED(fv->GetFolder(IID_IShellFolder, (void**)&f)) || !f) {
            fv->Release();
            return false;
        }
        *folderOut = f;
    }
    *fvOut = fv;
    return true;
}

// 返回 icon 尺寸（拿不到就按 32 估）
static int DeskIconExtent()
{
    int cx = 32;
    HDC dc = GetDC(nullptr);
    if (dc) {
        cx = GetDeviceCaps(dc, LOGPIXELSX);
        ReleaseDC(nullptr, dc);
    }
    int e = MulDiv(24, cx > 0 ? cx : 96, 96);
    if (e < 16) e = 16;
    return e;
}

// 扫一遍真桌面图标位置（跨进程 LVM 读位，和 Tidy 用同一套），把「在哪个框里」同步成归属；返回改动的条数
static int SyncFenceMembershipFromDesktop()
{
    if (!g.cfg.nativeDesk || g.icons.Count() <= 0) return 0;
    const int fc = g.icons.FenceCount();
    if (fc <= 0) return 0;

    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts) || names.empty()) return 0;

    std::vector<RECT> fr(fc);
    for (int i = 0; i < fc; ++i) {
        // 只在"看得见的框"里找投放目标（默认分类里没内容的框是隐形的，不能当投放目标）
        if (!g.icons.FenceVisible(i)) { SetRectEmpty(&fr[i]); continue; }
        g.icons.FenceRect(i, fr[i]);
    }

    // 图标格的归属判定用格子中心：取 explorer 实测的格子尺寸（不再写死 76x101）
    const int hx = g.icons.GridW() / 2, hy = g.icons.GridH() / 2;
    struct PendChg { int idx; int hit; POINT c; };
    std::vector<PendChg> pend;
    int toLoose = 0;                 // 框内 → 框外 的条数
    for (size_t k = 0; k < names.size(); ++k) {
        if (names[k].empty()) continue;
        int idx = -1;
        for (int i = 0; i < g.icons.Count(); ++i)
            if (g.icons.ItemName(i) == names[k]) { idx = i; break; }
        if (idx < 0) continue;
        const int cur = g.icons.ItemGroup(idx);
        const POINT c = { pts[k].x + hx, pts[k].y + hy };
        int hit = -1;
        for (int f = 0; f < fc; ++f) {
            if (IsRectEmpty(&fr[f])) continue;
            RECT r = fr[f];
            InflateRect(&r, 16, 16);     // 贴边摆放允许差几个像素
            if (PtInRect(&r, c)) { hit = f; break; }
        }
        if (hit == cur) continue;        // 归属一致：不折腾（位置是否合规交给 Tidy）
        if (hit < 0 && cur >= 0) ++toLoose;
        pend.push_back({ idx, hit, c });
    }
    // 整桌被 explorer 重排（右键排序方式 / 刷新 / 自动排列）时，框内图标会成批被挪到框外——
    // 这不是用户拖的，不能按"拖出框"写回散放（否则一刷新框就空了）。成批（≥3）一律认定是重排：
    // 不改归属，关掉重排样式，把真图标摆回框里。
    if (toLoose >= 3) {
        char b[640];
        int off = sprintf(b, "native sync: bulk relayout detected (%d in-fence icons displaced) -> keep membership, restore", toLoose);
        int shown = 0;
        for (const PendChg& p : pend) {
            if (p.hit >= 0 || shown >= 3) continue;
            char u8[128] = {};
            WideCharToMultiByte(CP_UTF8, 0, g.icons.ItemName(p.idx).c_str(), -1, u8, sizeof(u8), nullptr, nullptr);
            off += sprintf(b + off, "%s'%s'@(%d,%d)", shown ? ", " : " sample: ", u8, (int)p.c.x, (int)p.c.y);
            ++shown;
        }
        LogA(b);
        EnsureDesktopAutoArrangeOff();
        if (!TidyRealDesktopIcons()) {          // 一趟没摆完（被挤走的图标要互相让位）：交给守护的恢复期接着摆
            const DWORD nowG = GetTickCount();
            g_arrGuardUntil = nowG + 8000;
            g_arrGuardLastTry = nowG;
        }
        return 0;
    }
    int changed = 0;
    for (const PendChg& p : pend) {
        // 散放→拖进框 / 框→另一框 / 框内→拖出框
        g.icons.SetItemFence(p.idx, p.hit, (float)p.c.x, (float)p.c.y);
        ++changed;
        char b[256];
        sprintf(b, "native sync: item %d -> %s%d", p.idx, p.hit >= 0 ? "fence " : "loose ", p.hit >= 0 ? p.hit : 0);
        LogA(b);
    }
    if (changed) {
        g.icons.SaveMap();
        TidyRealDesktopIcons();
    }
    return changed;
}

// ---------------------------------------------------------------- 桌面列表视图只读探针
// 跨进程 LVM_GETITEMPOSITION / LVM_GETITEMTEXTW 读桌面 SysListView32 的真实图标坐标。
// 之前 IFolderView2::GetItemPosition 读回来的坐标与屏幕不符，先用这条路只读验证。
static HWND FindDesktopListView()
{
    static HWND s_cached = nullptr;
    if (s_cached && IsWindow(s_cached)) return s_cached;
    HWND defview = FindWindowExW(FindWindowW(L"Progman", nullptr), nullptr, L"SHELLDLL_DefView", nullptr);
    if (!defview) {
        struct Ctx { HWND found; } ctx = { nullptr };
        EnumWindows([](HWND h, LPARAM lp) -> BOOL {
            Ctx* c = (Ctx*)lp;
            if (HWND d = FindWindowExW(h, nullptr, L"SHELLDLL_DefView", nullptr)) { c->found = d; return FALSE; }
            return TRUE;
        }, (LPARAM)&ctx);
        defview = ctx.found;
    }
    if (!defview) { s_cached = nullptr; return nullptr; }
    s_cached = FindWindowExW(defview, nullptr, L"SysListView32", nullptr);
    return s_cached;
}

static bool ProbeDesktopListView()
{
    std::vector<std::wstring> names;
    std::vector<POINT> pts;
    if (!LvReadItems(names, &pts)) return false;
    char b[128];
    sprintf(b, "lv probe: items=%d", (int)names.size());
    LogA(b);
    for (size_t i = 0; i < names.size(); ++i) {
        char u8[780] = {};
        WideCharToMultiByte(CP_UTF8, 0, names[i].c_str(), -1, u8, sizeof(u8), nullptr, nullptr);
        char line[1024];
        sprintf(line, "lv probe idx=%d pt=(%ld,%ld) name='%s'", (int)i, pts[i].x, pts[i].y, u8);
        LogA(line);
    }
    return true;
}

// 跨进程发给 explorer 桌面列表视图的消息必须带超时：explorer 正忙（打开文件、刷新缩略图、
// 刚启动/重启等）时，阻塞式 SendMessage 会把主线程卡住，表现为桌面点击/右键/拖动长时间无响应。
// 超时就返回 -1 放弃本轮，等下一个轮询周期再读。
static LRESULT LvSendTimeout(HWND lv, UINT msg, WPARAM wp, LPARAM lp, DWORD ms)
{
    if (!lv) return -1;
    DWORD_PTR res = 0;
    if (!SendMessageTimeoutW(lv, msg, wp, lp, SMTO_ABORTIFHUNG | SMTO_BLOCK, ms, &res)) {
        static DWORD lastLog = 0;
        const DWORD now = GetTickCount();
        if (now - lastLog > 3000) {
            lastLog = now;
            LogA("lv: explorer busy -> message timed out, skipped");
        }
        return -1;
    }
    return (LRESULT)res;
}

// 跨进程读桌面 SysListView32：names[i] = 第 i 项显示名；pts[i] = 该项左上角（屏幕坐标）
static bool LvReadItems(std::vector<std::wstring>& names, std::vector<POINT>* pts)
{
    names.clear();
    if (pts) pts->clear();
    HWND lv = FindDesktopListView();
    if (!lv) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(lv, &pid);
    HANDLE hp = OpenProcess(PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_QUERY_INFORMATION,
                            FALSE, pid);
    if (!hp) return false;

    // 远程内存布局：[LVITEMW][文本 260 wchar][POINT]
    const SIZE_T kTextBytes = 260 * sizeof(wchar_t);
    const SIZE_T kTotal = sizeof(LVITEMW) + kTextBytes + 64;
    BYTE* remote = (BYTE*)VirtualAllocEx(hp, nullptr, kTotal, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote) { CloseHandle(hp); return false; }
    const SIZE_T offText = sizeof(LVITEMW);
    const SIZE_T offPt = offText + kTextBytes;
    POINT origin = { 0, 0 };
    MapWindowPoints(lv, nullptr, &origin, 1);
    const LRESULT cnt = LvSendTimeout(lv, LVM_GETITEMCOUNT, 0, 0, 40);
    if (cnt <= 0) {
        VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
        CloseHandle(hp);
        return false;
    }
    const int count = (int)cnt;
    const DWORD tStart = GetTickCount();

    names.reserve(count);
    if (pts) pts->reserve(count);
    bool ok = true;
    for (int i = 0; i < count; ++i) {
        if ((DWORD)(GetTickCount() - tStart) > (DWORD)160) { ok = false; break; }   // 总预算：不拖住主线程
        LVITEMW li; ZeroMemory(&li, sizeof(li));
        li.mask = LVIF_TEXT; li.iItem = i; li.iSubItem = 0;
        li.pszText = (LPWSTR)(remote + offText);
        li.cchTextMax = 260;
        WriteProcessMemory(hp, remote, &li, sizeof(li), nullptr);
        wchar_t name[260] = {};
        const LRESULT tlen = LvSendTimeout(lv, LVM_GETITEMTEXTW, (WPARAM)i, (LPARAM)remote, 40);
        if (tlen > 0) ReadProcessMemory(hp, remote + offText, name, kTextBytes, nullptr);
        names.push_back(name);
        POINT pt = { -9999, -9999 };
        const LRESULT pr = LvSendTimeout(lv, LVM_GETITEMPOSITION, (WPARAM)i, (LPARAM)(remote + offPt), 40);
        if (pr != TRUE) { ok = false; break; }
        ReadProcessMemory(hp, remote + offPt, &pt, sizeof(pt), nullptr);
        if (pts) {
            POINT sp = { origin.x + pt.x, origin.y + pt.y };
            pts->push_back(sp);
        }
    }
    VirtualFreeEx(hp, remote, 0, MEM_RELEASE);
    CloseHandle(hp);
    if (!ok) { names.clear(); if (pts) pts->clear(); return false; }   // 半截数据不可用
    return true;
}

// 调试：把第一个「散放」的桌面图标搬进 0 号框，用来验证上面的同步逻辑
static bool MoveOneIconForTest()
{
    if (!g.cfg.nativeDesk) return false;
    const int fc = g.icons.FenceCount();
    if (fc <= 0) return false;
    IFolderView2* fv = nullptr;
    IShellFolder* folder = nullptr;
    if (!GetDeskFolderView(&fv, &folder)) return false;
    RECT fr = {};
    g.icons.FenceRect(0, fr);
    POINT target = { (fr.left + fr.right) / 2, (fr.top + fr.bottom) / 2 };

    bool done = false;
    for (int i = 0; i < g.icons.Count() && !done; ++i) {
        if (g.icons.ItemGroup(i) >= 0) continue;
        const std::wstring path = g.icons.ItemPath(i);
        if (path.empty()) continue;
        PIDLIST_RELATIVE pidl = nullptr;
        DWORD eaten = 0;
        if (FAILED(folder->ParseDisplayName(nullptr, nullptr, (LPWSTR)path.c_str(),
                                            &eaten, &pidl, nullptr)) || !pidl) continue;
        if (SUCCEEDED(fv->SelectAndPositionItems(1, (PCUITEMID_CHILD_ARRAY)&pidl, &target, SVSI_POSITIONITEM))) {
            char b[256];
            sprintf(b, "native sync test: moved '%ls' to (%ld,%ld)", path.c_str(), target.x, target.y);
            LogA(b);
            done = true;
        }
        CoTaskMemFree(pidl);
    }
    folder->Release();
    fv->Release();
    return done;
}

static HANDLE g_deskWatchStop = nullptr;

// 桌面 / 公共桌面目录变化监听：新建、删除、改名、文件大小/修改时间变化都会立刻唤醒主循环，
// 桌面图标和「新文件追加到末尾」不再等 2 秒轮询，基本在 Explorer 出现新图标后的下一帧就跟上。
static DWORD WINAPI DeskWatchThread(LPVOID) {
    PWSTR p = nullptr;
    std::wstring dirs[2];
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) && p) { dirs[0] = p; CoTaskMemFree(p); }
    p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDesktop, 0, nullptr, &p)) && p) { dirs[1] = p; CoTaskMemFree(p); }
    HANDLE hs[2] = { INVALID_HANDLE_VALUE, INVALID_HANDLE_VALUE };
    const DWORD filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME |
                         FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_CREATION;
    for (int i = 0; i < 2; ++i) {
        if (!dirs[i].empty())
            hs[i] = FindFirstChangeNotificationW(dirs[i].c_str(), FALSE, filter);
    }
    for (;;) {
        HANDLE wait[3] = {}; int hi[3] = {}; int n = 0;
        for (int i = 0; i < 2; ++i) if (hs[i] != INVALID_HANDLE_VALUE) { wait[n] = hs[i]; hi[n] = i; ++n; }
        if (g_deskWatchStop) { wait[n] = g_deskWatchStop; hi[n] = -1; ++n; }
        if (n <= (g_deskWatchStop ? 1 : 0)) { Sleep(300); continue; }
        const DWORD w = WaitForMultipleObjects((DWORD)n, wait, FALSE, 800);
        if (w == WAIT_TIMEOUT || w == WAIT_FAILED) continue;
        if (w >= (DWORD)n) continue;
        if (hi[w] < 0) break;                       // 退出信号
        InterlockedExchange(&g_deskWatchDirty, 1);
        FindNextChangeNotification(hs[hi[w]]);
    }
    for (int i = 0; i < 2; ++i) if (hs[i] != INVALID_HANDLE_VALUE) FindCloseChangeNotification(hs[i]);
    return 0;
}

static DWORD WINAPI SortWatchThread(LPVOID){
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        if (g.trayHost) {
            int k = -1; bool d = false;
            if (QueryDesktopSort(k, d))
                PostMessageW(g.trayHost, WM_APP + 82, (WPARAM)k, (LPARAM)(d ? 1 : 0));
        }
        Sleep(1500);
    }
    return 0;
}

static bool OtherAppForeground()
{
    HWND fg = GetForegroundWindow();
    if (!fg || fg == g.hwnd) return false;
    wchar_t cls[64] = {};
    GetClassNameW(fg, cls, 64);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"Shell_SecondaryTrayWnd") ||
        !wcscmp(cls, L"Windows.UI.Core.CoreWindow")) return false;
    return true;
}

// 告诉任务栏：本全屏窗口不是「全屏应用」，点击时系统不要把任务栏缩下去再弹出来
static void MarkNotFullscreenApp(HWND h)
{
    ITaskbarList2* tbl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_ALL,
                                   IID_ITaskbarList2, (void**)&tbl)) && tbl) {
        tbl->HrInit();
        tbl->MarkFullscreenWindow(h, FALSE);
        tbl->Release();
    }
}

// 任务栏置顶守护：Win11 会把铺满整屏的顶层窗口（我们的壁纸窗口 / Chrome 层）当「全屏应用」，
// 自动摘掉 Shell_TrayWnd 的 WS_EX_TOPMOST。任务栏一旦掉出置顶层，就会被满屏的壁纸窗口压住：
// 开始菜单/任务栏按钮点了没反应（实测本机 Win11 26200）。显示后立即 MarkFullscreenWindow(FALSE)
// 一般就能把任务栏留在置顶层，但切焦点 / 最小化 / Win+D / 恢复窗口后系统可能再次摘掉，这里每 400ms 守一次。
static void GuardTaskbarTopmost()
{
    static DWORD last = 0;
    static DWORD lastLog = 0;
    const DWORD nowTick = GetTickCount();
    if (nowTick - last < 400) return;
    last = nowTick;
    HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tb || !IsWindowVisible(tb)) return;
    if (GetWindowLongW(tb, GWL_EXSTYLE) & WS_EX_TOPMOST) return;
    if (g.hwnd && IsWindowVisible(g.hwnd) && !g.embedded) MarkNotFullscreenApp(g.hwnd);
    if (chrome::Hwnd() && chrome::Visible()) MarkNotFullscreenApp(chrome::Hwnd());
    if (nowTick - lastLog > 5000) {
        lastLog = nowTick;
        LogA("taskbar guard: taskbar lost topmost -> re-marked wallpaper windows not-fullscreen");
    }
}

static bool CreateWallpaperWindow()
{
    POINT origin = { 0, 0 };
    HMONITOR mon = MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi = { sizeof(MONITORINFO) };
    GetMonitorInfoW(mon, &mi);
    g.width  = mi.rcMonitor.right - mi.rcMonitor.left;
    g.height = mi.rcMonitor.bottom - mi.rcMonitor.top;

    HWND h = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kClassName, kAppTitle, WS_POPUP,
        mi.rcMonitor.left, mi.rcMonitor.top, g.width, g.height,
        nullptr, nullptr, g.inst, nullptr);
    if (!h) return false;
    WallDropTargetRegister(h, true);
    MarkNotFullscreenApp(h);
    ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(h, 0x0049 /*WM_COPYGLOBALDATA*/, MSGFLT_ALLOW, nullptr);
    g.hwnd = h;
    g.embedded = false;
    return true;
}

// 用 explorer.exe 的令牌（普通权限）重启自己，返回 true 表示已交给子进程
static bool RelaunchAsShell()
{
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) { LogA("rel: no token"); return false; }
    TOKEN_ELEVATION te = {};
    DWORD need = 0;
    const BOOL q = GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &need);
    CloseHandle(tok);
    if (!q || !te.TokenIsElevated) { LogA("rel: not elevated"); return false; }

    HWND progman = FindTopByClass(L"Progman");
    if (!progman) { HWND shell = GetShellWindow(); progman = shell ? shell : nullptr; }
    DWORD pid = 0;
    if (!progman || !GetWindowThreadProcessId(progman, &pid) || !pid) { LogA("rel: no progman"); return false; }

    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) { LogA("rel: openprocess"); return false; }
    HANDLE ht = nullptr;
    if (!OpenProcessToken(hp, TOKEN_DUPLICATE | TOKEN_QUERY, &ht)) { CloseHandle(hp); LogA("rel: optok"); return false; }
    CloseHandle(hp);

    HANDLE hd = nullptr;
    if (!DuplicateTokenEx(ht, MAXIMUM_ALLOWED, nullptr, SecurityImpersonation,
                          TokenPrimary, &hd)) { CloseHandle(ht); LogA("rel: dup"); return false; }
    CloseHandle(ht);

    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring wd = ExeDir();
    // 重启时必须把原命令行参数带上（--overlay-test / --shot-* 这类调试开关全靠它），
    // 之前写死成 "--deelevated"，导致带参数启动时参数丢掉、调试模式静默失效。
    std::wstring tail;
    {
        const std::wstring cl = GetCommandLineW();
        size_t i = 0;
        if (!cl.empty() && cl[0] == L'"') {
            const size_t e = cl.find(L'"', 1);
            i = (e == std::wstring::npos) ? cl.size() : e + 1;
        } else {
            const size_t sp = cl.find(L' ');
            i = (sp == std::wstring::npos) ? cl.size() : sp;
        }
        tail = cl.substr(i);
        if (tail.find(L"--deelevated") != std::wstring::npos) tail.clear();
    }
    std::wstring cmd = std::wstring(L"\"") + path + L"\" --deelevated" + tail;

    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    // 优先尝试脱离父进程所在的作业对象（CREATE_BREAKAWAY_FROM_JOB）：
    // 从脚本/终端/IDE 启动时父进程常被包在作业里，作业结束时会把子进程一起杀掉；
    // 作业不允许 breakaway 时（绝大多数情况）会自动回退到普通创建方式。
    BOOL ok = CreateProcessWithTokenW(hd, LOGON_WITH_PROFILE, path, &cmd[0],
                                      CREATE_UNICODE_ENVIRONMENT | CREATE_BREAKAWAY_FROM_JOB, nullptr,
                                      wd.c_str(), &si, &pi);
    if (!ok) {
        si = STARTUPINFOW{ sizeof(si) };
        pi = PROCESS_INFORMATION{};
        ok = CreateProcessWithTokenW(hd, LOGON_WITH_PROFILE, path, &cmd[0],
                                     CREATE_UNICODE_ENVIRONMENT, nullptr,
                                     wd.c_str(), &si, &pi);
    }
    CloseHandle(hd);
    if (ok) { CloseHandle(pi.hThread); CloseHandle(pi.hProcess); LogA("relaunched as shell token"); }
    else    { LogA("relaunch failed"); }
    return ok != FALSE;
}

// g_tidyRetry（explorer 重启后等新桌面视图建好再重新整理真图标）已在上面声明
static void RecoverWindow()
{
    LogA("recover window");
    if (!CreateWallpaperWindow()) { g.running = false; return; }
    if (!g.renderer.RecreateSwapChain(g.hwnd, g.width, g.height)) { g.running = false; return; }
    for (Scene* s : g.scenes) s->Resize(g.renderer, g.width, g.height);
    EnterOverlay();          // 内含 PlaceAboveProgman → 重新挂进新的背景 WorkerW（会重发 0x052C 拆层）
    chrome::ReapplyZOrder(); // Chrome 层重新贴到新的图标宿主下面
    EnsureDesktopLayerWindows(); // 桌面重建后把小组件 / 网址导航重新贴回桌面层（保持原位置）
    SyncTrayIconWithMacBar();// explorer 重启后通知区图标要重新加回
    RegisterHotKey(g.hwnd, 2, MOD_CONTROL | MOD_ALT, 'F');   // 热键绑在窗口上，换窗口要重注册
    RegisterHotKey(g.hwnd, 6, 0, VK_F3);                  // F3 本地搜索
    RegisterHotKey(g.hwnd, 3, MOD_CONTROL | MOD_ALT, VK_SPACE);   // Ctrl+Alt+Space 速览栅栏
    if (!RegisterHotKey(g.hwnd, 4, MOD_CONTROL | MOD_ALT, 'A')) {   // Ctrl+Alt+A 区域截图
        if (RegisterHotKey(g.hwnd, 4, MOD_ALT, 'A')) {
            LogA("shot hotkey: Ctrl+Alt+A occupied, fallback Alt+A");
            widgets::SetShotHotkey(L"Alt+A");
        } else LogA("shot hotkey: register FAILED");
    }
    if (!RegisterHotKey(g.hwnd, 5, MOD_CONTROL | MOD_ALT, 'Q')) LogA("recorder hotkey: Ctrl+Alt+Q register FAILED");

    // 桌面被重建（explorer 重启）后，新 explorer 把图标放回它自己的默认位置，
    // 「自动排列」也可能从注册表恢复成开。新的桌面视图（SysListView32）要等一两秒才建好，
    // 所以这里只挂个待办，由主循环重试到成功为止（见 g_tidyRetry）。
    if (g.cfg.nativeDesk && g.icons.NativeDesktop()) g_tidyRetry = true;
}

static void RetryRecoverTidy()
{
    if (!g_tidyRetry) return;
    static DWORD lastTry = 0;
    const DWORD tk = GetTickCount();
    if (tk - lastTry < 700) return;
    lastTry = tk;
    if (!FindDesktopListView()) return;          // 新 explorer 的桌面视图还没建好
    EnsureDesktopAutoArrangeOff();
    ApplyExplorerGridMetrics();
    g.icons.Relayout();
    g.icons.SaveMap();
    if (TidyRealDesktopIcons()) {
        g_tidyRetry = false;
        LogA("recover tidy: desktop icons re-tidied after shell restart");
    }
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    // 内置屏幕录像：主程序 exe 带 --recorder 启动时，直接进入录像功能（不初始化桌面，不占单实例）
    if (wcsstr(GetCommandLineW(), L"--recorder")) {
        extern int WINAPI WmRecorderMain(HINSTANCE, HINSTANCE, PWSTR, int);
        return WmRecorderMain(inst, nullptr, nullptr, 0);
    }
    // 提权隐藏执行辅助进程：--elev-run "<退出结果文件>" "<exe>" [args...]
    // 自身是 GUI 子系统程序（没有控制台），用 runas 启动自身不会弹黑窗，再在内部用 CREATE_NO_WINDOW 跑控制台程序
    {
        const wchar_t* cl = GetCommandLineW();
        const wchar_t* er = wcsstr(cl, L"--elev-run");
        if (er && (er == cl || er[-1] == L' ' || er[-1] == L'\t')) {
            return components::RunElevatedHelper(std::wstring(er + wcslen(L"--elev-run")));
        }
    }
    // 投屏接收端：--cast-viewer "<ip>" <port>，独立全屏窗口，只显示投屏内容
    if (wcsstr(GetCommandLineW(), L"--cast-viewer")) {
        SetProcessDPIAware();
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        return casting::RunViewerFromCommandLine();
    }
    // 电脑工具独立进程：--tool-uninstaller / --tool-driver / --tool-shutdown
    // 右键菜单入口：--force-uninstall / --monitor-install 也打开卸载工具
    {
        const wchar_t* rawcl = GetCommandLineW();
        if (wcsstr(rawcl, L"--tool-") || wcsstr(rawcl, L"--force-uninstall") || wcsstr(rawcl, L"--monitor-install")) {
            const std::wstring cl = rawcl;
            std::wstring tool;
            if (cl.find(L"--tool-uninstaller") != std::wstring::npos ||
                cl.find(L"--force-uninstall") != std::wstring::npos ||
                cl.find(L"--monitor-install") != std::wstring::npos) tool = L"uninstaller";
            else if (cl.find(L"--tool-driver") != std::wstring::npos) tool = L"driver";
            else if (cl.find(L"--tool-shutdown") != std::wstring::npos) tool = L"shutdown";
            else if (cl.find(L"--tool-vault") != std::wstring::npos) tool = L"vault";
            else if (cl.find(L"--tool-cast") != std::wstring::npos) tool = L"cast";
            if (!tool.empty()) {
                SetProcessDPIAware();
                return components::RunStandaloneTool(tool);
            }
        }
    }
    // 图标右键系统菜单独立子进程：--icon-menu 由主进程在右键时拉起，在一次性子进程里构建并弹出 shell 菜单。
    // Win10 上旧式 shell 扩展在 IContextMenu 里崩溃时只带走这个子进程，桌面本体不受影响（见 icons.cpp）。
    if (wcsstr(GetCommandLineW(), L"--icon-menu")) {
        SetProcessDPIAware();
        return DesktopIcons_RunMenuChild(wcsstr(GetCommandLineW(), L"--icon-menu") + wcslen(L"--icon-menu"));
    }
    { std::wstring lp = JoinPath(ExeDir(), L"wallpaper_log.txt"); _wremove(lp.c_str()); }
    LogA("boot");
    g_mainTid = GetCurrentThreadId();
    g.inst = inst;
    g.shotBar = (wcsstr(GetCommandLineW(), L"--shot-bar") != nullptr);
    g.shotLp  = (wcsstr(GetCommandLineW(), L"--shot-lp") != nullptr) ||
                (wcsstr(GetCommandLineW(), L"--shot-desk") != nullptr);
    g.shotDesk = (wcsstr(GetCommandLineW(), L"--shot-desk") != nullptr);
    g.newFenceAtStart = (wcsstr(GetCommandLineW(), L"--new-fence") != nullptr);
    g.startToolAction = wcsstr(GetCommandLineW(), L"--tool-shot") ? 1
                      : (wcsstr(GetCommandLineW(), L"--tool-note") ? 2 : 0);
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // 资源管理器把文件/回收站项拖到桌面需要 OLE 拖放目标（DragAcceptFiles 内部走 RegisterDragDrop）；
    // 只调 CoInitializeEx 不初始化 OLE，窗口虽有 WS_EX_ACCEPTFILES 也收不到 WM_DROPFILES / 外部投放。
    HRESULT hrOleInit = OleInitialize(nullptr);
    (void)hrOleInit;

    // 自动更新：新下载的 exe 被以 `--apply-update "<旧exe>" <旧pid>` 启动
    // → 等旧进程退出 → 覆盖旧 exe → 重启它（实现在 update.cpp）
    {
        const wchar_t* cl = GetCommandLineW();
        const wchar_t* au = wcsstr(cl, L"--apply-update");
        if (au) {
            std::wstring rest = au + wcslen(L"--apply-update");
            int rc = wmupd::RunApplyUpdate(rest);
            CoUninitialize();
            return rc;
        }
    }

    // 构建后预编译着色器缓存：DynamicWallpaper.exe --precompile-shaders
    // 只创建 D3D 设备并把管线编译结果写进 shader_cache\，随后立即退出。
    if (wcsstr(GetCommandLineW(), L"--precompile-shaders")) {
        Renderer r;
        const bool ok = r.PrecompileShaders();
        LogA(ok ? "precompile shaders ok" : "precompile shaders FAILED");
        CoUninitialize();
        return ok ? 0 : 1;
    }

    // 维护用：--restore-desk-flags 恢复真桌面图标的「自动排列图标 / 对齐网格」标志。
    // （原版图标右键菜单会临时关掉这两个视图标志以便挪图标，进程在会话中被强杀时会留在关闭状态；重启一次本参数即可复原。）
    if (wcsstr(GetCommandLineW(), L"--restore-desk-flags")) {
        IFolderView2* fv = nullptr;
        int rc = 1;
        if (GetDeskFolderView(&fv, nullptr) && fv) {
            DWORD fl = 0;
            if (SUCCEEDED(fv->GetCurrentFolderFlags(&fl))) {
                fv->SetCurrentFolderFlags(FWF_AUTOARRANGE | FWF_SNAPTOGRID, FWF_AUTOARRANGE | FWF_SNAPTOGRID);
                rc = 0;
            }
            fv->Release();
        }
        CoUninitialize();
        return rc;
    }

    // 清理更新缓存与旧版残留：%LOCALAPPDATA%\3A WallMotion\updates\3A-WallMotion.exe 是上一次
    // 下载的更新包（更新完还留着，下次更新若被当作"已下载的新版"直接安装，就会装回旧版/坏文件）；
    // 同目录的 *.new / *.old / *.new 是覆盖替换旧 exe 时的临时文件。
    {
        wchar_t selfPath[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, selfPath, MAX_PATH);
        const std::wstring cache = wmupd::NewExePath();
        if (_wcsicmp(cache.c_str(), selfPath) != 0) {
            DeleteFileW(cache.c_str());
            DeleteFileW((cache + L".part").c_str());
            DeleteFileW((cache + L".state").c_str());
            DeleteFileW((cache + L".part.state").c_str());
        }
        const std::wstring se = selfPath;
        DeleteFileW((se + L".new").c_str());
        DeleteFileW((se + L".old").c_str());
    }

    // 管理员权限下无法把窗口挂到桌面（explorer 是普通权限，跨进程 SetParent 会被拦），
    // 因此检测到提权就先以资源管理器同权限重启自己。
    if (!wcsstr(GetCommandLineW(), L"--deelevated") && RelaunchAsShell()) return 0;

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Global\\3A_WallMotion_SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        // 已经有一个实例在跑（比如从桌面右键「打开 3A 桌面整理」）：把它的菜单弹出来
        if (HWND existing = FindWindowW(kClassName, nullptr)) {
            if (g.startToolAction > 0) PostMessageW(existing, WM_APP + 86, (WPARAM)g.startToolAction, 0);
            else PostMessageW(existing, g.newFenceAtStart ? (WM_APP + 81) : (WM_APP + 77), 0, 0);
            return 0;
        }
        MessageBoxW(nullptr, Tr(L"3A动态桌面已经在运行（右下角托盘图标或右上角白色小鱼图标）。", L"3A Dynamic Desktop is already running (tray icon at bottom-right or white fish icon at top-right)."),
                    kAppTitle, MB_ICONINFORMATION | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        return 0;
    }

    RemoveDesktopNewFenceVerb();
    RepairTxtShellNew();
    g.cfgPath = UserCfgFile(L"wallpaper.ini");
    LoadConfig(g.cfgPath, g.cfg);
    g_uiLang = (g.cfg.lang == 1) ? 1 : 0;
    g.cfg.featTransfer = true;   // 文件互传已取消开关，始终可用
    g.cfg.featNav = true;        // 网址导航已取消开关，始终可用
    // 退出/异常退出时兜底：把被覆盖层隐藏的 explorer 真实桌面图标列表恢复显示
    std::atexit(RestoreRealDesktopIconList);
    SetUnhandledExceptionFilter(CrashRestoreDesktopIconsFilter);

    // 开机启动项已开启时顺便刷新为当前 exe 路径；桌面右键菜单同样每次刷新
    if (IsAutoStartEnabled()) SetAutoStart(true);
    RegisterShellContextMenu();
    RegisterVaultFileAssoc();

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClassName;
    RegisterClassExW(&wc);

    if (!CreateWallpaperWindow()) return 0;
    LogA("window ok");

    if (!g.renderer.Init(g.hwnd, g.width, g.height)) {
        LogA("d3d init FAILED");
        MessageBoxW(nullptr, Tr(L"Direct3D 11 初始化失败，无法运行。", L"Direct3D 11 initialization failed. Cannot run."), kAppTitle, MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
        return 0;
    }
    LogA("d3d init ok");
    g.renderer.SetBgScaleLive(g.cfg.bgScale);

    // Chrome 层（P0 基础设施）：独立透明合成目标。
    // Dock / 菜单栏 / 桌面搜索框 / 容器标题栏以后都迁到这里，壁纸层只负责画面。
    if (chrome::Init(inst, &g.renderer, g.width, g.height)) {
        LogA("chrome layer ok");
        chrome::SetTestBadge(wcsstr(GetCommandLineW(), L"--overlay-test") != nullptr);
        chrome::SetDrawHook(ChromeLayerDraw);
        chrome::SetDropHook(HandleExternalDrop);
        if (chrome::TestBadge()) chrome::SetVisible(true);
        if (wcsstr(GetCommandLineW(), L"--launchpad")) g.icons.OpenLaunchpad();   // 调试：开机即开启动台
    } else {
        LogA("chrome layer FAILED");
    }

    // ---- 壁纸注册表（下标：0 海底世界 / 1 星云磁场 / 2 视频壁纸 / 3 图片壁纸
    //                   4 极光雪原 / 5 樱色黄昏 / 6 赛博霓虹 / 7 萤火森林
    //                   8 本机壁纸 / 9 星球日出 / 10 狼啸月）
    g.scenes.push_back(new OceanScene());
    g.scenes.push_back(new NebulaScene());
    g_videoScene = new VideoScene();
    g.scenes.push_back(g_videoScene);
    g_imageScene = new PictureScene();
    g.scenes.push_back(g_imageScene);
    g.scenes.push_back(new AuroraScene());
    g.scenes.push_back(new SakuraScene());
    g.scenes.push_back(new CyberScene());
    g.scenes.push_back(new ForestScene());
    g_desktopScene = new DesktopWallpaperScene();
    g.scenes.push_back(g_desktopScene);
    g.scenes.push_back(new SpaceSunriseScene());
    g.scenes.push_back(new WolfHowlScene());
    g.scenes.push_back(webwall::CreatePlaceholderScene());   // 11 交互壁纸

    for (Scene* s : g.scenes) {
        s->SetDensity(g.cfg.density);
        s->SetPalette(g.cfg.palette);
        s->Resize(g.renderer, g.width, g.height);
    }
    LogA("scenes ok");

    // 视频壁纸 / 图片壁纸 / 自动壁纸在线美图：配置了文件才启用，否则回退默认壁纸
    onlinephotos::Init(JoinPath(ExeDir(), L"online_cache"));
    {
        bool videoOk = false;
        if (!g.cfg.video.empty()) {
            if (g.cfg.scene == 2) {
                videoOk = g_videoScene->Open(Utf8ToWide(g.cfg.video));
                LogA(videoOk ? "video wallpaper ok" : "video wallpaper open FAILED");
            } else {
                // 其它壁纸用不到视频解码器：不打开，等用户真的切到「视频壁纸」时再按需打开（ApplyScene 里处理）
                videoOk = true;
                LogA("video wallpaper lazy (decoder not opened: active scene is not video)");
            }
        }
        bool imageOk = false;
        if (g.cfg.scene == 3 && !g.cfg.autoPhoto.empty()) {
            const std::wstring ap = Utf8ToWide(g.cfg.autoPhoto);
            if (GetFileAttributesW(ap.c_str()) != INVALID_FILE_ATTRIBUTES) {
                imageOk = g_imageScene->Open(g.renderer, ap);
                LogA(imageOk ? "online wallpaper restored" : "online wallpaper restore FAILED");
            }
        }
        if (!imageOk && g.cfg.scene == 3 && g.cfg.autoWallpaper) {
            std::wstring next;
            if (onlinephotos::NextReady(L"", next) && g_imageScene->Open(g.renderer, next)) {
                imageOk = true;
                g.cfg.autoPhoto = WideToUtf8(next);
                LogA("online wallpaper picked from cache");
            }
        }
        if (!imageOk && !g.cfg.image.empty()) {
            imageOk = g_imageScene->Open(g.renderer, Utf8ToWide(g.cfg.image));
            LogA(imageOk ? "image wallpaper ok" : "image wallpaper open FAILED");
        }
        if (g.cfg.scene == 2 && !videoOk) g.cfg.scene = 0;
        if (g.cfg.scene == 3 && !imageOk) g.cfg.scene = 0;
        if (g.cfg.scene == kInteractiveScene) {
            std::wstring html;
            if (g.cfg.interactive.empty() || !webwall::ResolveEntry(Utf8ToWide(g.cfg.interactive), html, nullptr)) {
                g.cfg.scene = 0;
            } else if (html != Utf8ToWide(g.cfg.interactive)) {
                g.cfg.interactive = WideToUtf8(html);
            }
        }
        if (g.cfg.scene < 0 || g.cfg.scene >= (int)g.scenes.size()) g.cfg.scene = 0;
        if (g.cfg.autoWallpaper) onlinephotos::Prefetch();
    }

    // 先按配置的场景立刻渲染一帧纯壁纸并上屏，避免图标/菜单栏初始化拖慢首屏。
    g.sceneIndex = g.cfg.scene;
    EnterOverlay();
    PresentFirstWallpaperFrame();
    LogA("first wallpaper frame");

    // 桌面图标层（画在壁纸里，可拖拽 / 整理）
    // 这里只枚举 + 布局（毫秒级），图标位图交给主循环每帧增量提取，
    // 否则启动时 Shell 提取 40+ 个图标的位图会一次卡住半秒。
    // 桌面分层：只在 Windows 桌面（栅栏收纳）模式下生效；macOS 桌面是整套自绘壳，仍走原路径
    g.icons.SetStartupStyle(macbar::PersistedVisible() ? 1 : 0);   // 启动即读对应的桌面配置档（icons.ini / icons_mac.ini）
    g.icons.SetTidyOn(g.cfg.featTidy);
    g.icons.SetNativeDesktop(g.cfg.nativeDesk && g.icons.Style() == 0);
    if (g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height)) {
        char buf[128];
        sprintf(buf, "icons begin n=%d apps=%d", g.icons.Count(), g.icons.AppCount());
        LogA(buf);
        // 真桌面分层模式必须对齐 explorer 的实际格网（LVM_GETITEMSPACING），否则真图标被吸偏；
        // 自绘桌面（覆盖层）改用紧凑格网 76×90：之前沿用 explorer 的 104×104，整理框里图标间距太大太松散。
        if (g.icons.Style() == 0) {
            if (g.icons.NativeDesktop()) ApplyExplorerGridMetrics();
            else g.icons.EnsureCompactGrid(76, 90);
        }
        if (g.icons.NativeDesktop()) {
            // 再按实测格网重算框内/散放坐标
            g.icons.Relayout();
            // 启动时把散放图标收进绕开整理框的空网格（之前遗留的旧坐标会和框重叠）
            g.icons.ReflowLoose();
            g.icons.SaveMap();
            TidyRealDesktopIcons();   // 把真图标摆回各自的栅栏
        } else if (g.icons.Style() == 0) {
            g.icons.SaveMap();
        }
    } else {
        char buf[96];
        sprintf(buf, "icons empty seen=%d", g.icons.LastSeen());
        LogA(buf);
    }

    ApplyScene(g.cfg.scene);
    LogA("scene applied");
    InitTray(inst);
    LogA("tray ok");
    if (!g_uiWakeEv) g_uiWakeEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    { HANDLE st = CreateThread(nullptr, 0, SortWatchThread, nullptr, 0, nullptr); if (st) CloseHandle(st); }
    g_deskWatchStop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    { HANDLE dw = CreateThread(nullptr, 0, DeskWatchThread, nullptr, 0, nullptr); if (dw) CloseHandle(dw); }
    { HANDLE mh = CreateThread(nullptr, 0, MouseHookThread, nullptr, 0, nullptr); if (mh) CloseHandle(mh); }
    macbar::Init(inst, OnMacBarClick);
    if (g.shotBar) { macbar::SetVisible(true); g.icons.SetStyle(1); }
    SyncTrayIconWithMacBar();        // 菜单栏可见时收起右下角托盘图标（macOS 只在右上角显示）
    LogA("macbar ok");
    if (macbar::Visible()) g.icons.Relayout();   // 菜单栏保留工作区后重排，避免顶部图标被压住
    RegisterHotKey(g.hwnd, 2, MOD_CONTROL | MOD_ALT, 'F');   // Ctrl+Alt+F 本地搜索
    RegisterHotKey(g.hwnd, 6, 0, VK_F3);                  // F3 本地搜索
    RegisterHotKey(g.hwnd, 3, MOD_CONTROL | MOD_ALT, VK_SPACE);   // Ctrl+Alt+Space 速览栅栏
    if (!RegisterHotKey(g.hwnd, 4, MOD_CONTROL | MOD_ALT, 'A')) {   // Ctrl+Alt+A 区域截图
        if (RegisterHotKey(g.hwnd, 4, MOD_ALT, 'A')) {
            LogA("shot hotkey: Ctrl+Alt+A occupied, fallback Alt+A");
            widgets::SetShotHotkey(L"Alt+A");
        } else LogA("shot hotkey: register FAILED");
    }
    if (!RegisterHotKey(g.hwnd, 5, MOD_CONTROL | MOD_ALT, 'Q')) LogA("recorder hotkey: Ctrl+Alt+Q register FAILED");
    dwsearch::EnsureIndex();                                 // 开机就在后台把索引备好（有缓存则秒开）
    // 内置桌面宠物：随主程序一起启动；在「桌面宠物 ▸ 退出桌面宠物」关掉后，下次启动不再自动带出
    if (g.cfg.featPet && pet::Enabled()) LogA(pet::Start() ? "pet ok" : "pet start FAILED");
    {
        std::wstring wdir = g.cfgPath;
        size_t sl = wdir.find_last_of(L"\\/");
        if (sl != std::wstring::npos) wdir.resize(sl);
        widgets::SetDesktopMode(macbar::Visible());   // 启动读取当前桌面的独立小组件配置（widgets.ini / widgets_mac.ini）
        widgets::Init(inst, wdir);
        // 向小组件提供桌面整理「格子」实时矩形：拖动时吸附到格子边上，格子移动/缩放/折叠时一起联动
        widgets::SetFenceSnapProvider([](std::vector<widgets::FenceSnapRect>& out) {
            out.clear();
            if (!g.icons.TidyOn() || g.icons.IconsHidden()) return;
            const int n = g.icons.FenceCount();
            out.reserve((size_t)n);
            for (int i = 0; i < n; ++i) {
                if (!g.icons.FenceVisible(i)) continue;
                RECT fr = {};
                g.icons.FenceRect(i, fr);
                if (fr.right <= fr.left || fr.bottom <= fr.top) continue;
                widgets::FenceSnapRect r;
                r.id = i;
                r.name = g.icons.FenceName(i);
                r.left = fr.left; r.top = fr.top; r.right = fr.right; r.bottom = fr.bottom;
                out.push_back(r);
            }
        });
        if (!g.cfg.featWidgets) {
            // 小组件功能已关闭：不显示任何小组件（上次开启组合已记在 cfg.widgetsMask，重新开启时恢复）
            for (int i = 0; i < widgets::kWidgetCount; ++i) if (widgets::IsEnabled(i)) widgets::SetEnabled(i, false);
        }
        widgets::SetShotSaveDir(Utf8ToWide(g.cfg.shotDir));   // 上次另存为的目录（空 = 默认 图片\Screenshots）
        // 截图「另存为」里换了目录时记住它：写入配置并传给录像保存目录等复用
        widgets::SetShotDirSaver([](const std::wstring& d) {
            std::wstring dir = d;
            while (dir.size() > 3 && (dir.back() == L'\\' || dir.back() == L'/')) dir.pop_back();
            g.cfg.shotDir = WideToUtf8(dir);
            SaveConfig(g.cfgPath, g.cfg);
            widgets::SetShotSaveDir(dir);
            LogA("shot: save dir remembered");
        });
        nav::Init(inst, wdir);
        if (g.cfg.featNav && nav::IsPinned()) LogA("nav: pinned state kept, not auto-opened at startup");
        LogA("widgets init ok");
    }
    if (!g.cfg.featWallpaper) {
        if (g.hwnd) ShowWindow(g.hwnd, SW_HIDE);
        if (!TidyOnChromeOverlay()) RestoreRealDesktopIconList();
        LogA(TidyOnChromeOverlay() ? "feature: wallpaper OFF at startup (tidy on chrome overlay)"
                                   : "feature: wallpaper OFF at startup (native desktop)");
    }
    LogA("ready");

    LARGE_INTEGER freq, prev;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&prev);

    bool  idleHidden  = false;                 // 当前是否因为「桌面被盖住」而在空转
    DWORD lastMoveTick = GetTickCount();
    POINT lastCursor = { -32000, -32000 };

    bool wokeInput = false;
    while (g.running) {
        bool hadMsg = false;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            g_perfLastMsg = (int)msg.message;
            if (msg.message == WM_QUIT) {
                g.running = false;
                break;
            }
            // 只有这些消息可能改变画面（尺寸/主题/显示设置）；WM_TIMER 等周期消息不触发出帧
            if (msg.message == WM_SIZE || msg.message == WM_DISPLAYCHANGE ||
                msg.message == WM_DPICHANGED || msg.message == WM_THEMECHANGED ||
                msg.message == WM_SETTINGCHANGE || msg.message == WM_POWERBROADCAST)
                hadMsg = true;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!g.running) break;
        if (g_uiWakeEv && WaitForSingleObject(g_uiWakeEv, 0) == WAIT_OBJECT_0) wokeInput = true;
        if (!g.cfg.featWallpaper) {
            // 动态壁纸已关闭：不渲染壁纸，但桌面整理等桌面层功能保持独立运行
            PollPetExitRequest();   // 桌宠右键「退出」在这里也同步关闭桌面宠物开关（不依赖 Frame 是否运行）
            if (g.cfg.featTidy) {
                static LARGE_INTEGER offPrev = {};
                LARGE_INTEGER nowOff;
                QueryPerformanceCounter(&nowOff);
                float odt = offPrev.QuadPart
                    ? (float)((double)(nowOff.QuadPart - offPrev.QuadPart) / (double)freq.QuadPart)
                    : 0.05f;
                offPrev = nowOff;
                if (odt > 0.25f) odt = 0.25f;
                if (TidyOnChromeOverlay() && ChromeUnderDesktopShell()) PlaceDesktopLayerWindow(chrome::Hwnd());
                PollKeys();                                       // 关闭壁纸分支也要刷新鼠标按键/键盘状态，否则无法点击选中/框选/移动图标
                Frame(odt, false);                                // 只跑鼠标/整理框交互逻辑，不出壁纸帧
                if (chrome::Visible()) chrome::Draw(g.renderer, g.width, g.height, g.time);
            } else {
                SyncChromeLayer();
                // 动态壁纸和桌面整理都关闭：Frame 不再运行，但小组件 / 网址导航仍是可用的桌面层窗口。
                // 补上原 Frame 里的轻量守护（钩子记下的 z 序修复请求立刻处理 + 每 150ms 巡检一次），
                // 否则点击桌面后 explorer 激活把桌面壳抬到前面，小组件会被压到桌面下面（看不见、点不到）。
                PollKeys();          // 鼠标按键/修饰键状态照常刷新，避免 g_lbDown 等停在旧值
                InterlockedExchange(&g_rmbEatByFence, 0);   // 此状态没有自绘整理框，别吞桌面右键
                InterlockedExchange(&g_rmbFenceClick, 0);
                static DWORD lastOffLayerGuard = 0;
                const bool needLayerFix = InterlockedExchange(&g_layerFixReq, 0) != 0;
                const DWORD tkOff = GetTickCount();
                if (needLayerFix || (DWORD)(tkOff - lastOffLayerGuard) >= 150) {
                    lastOffLayerGuard = tkOff;
                    EnsureDesktopLayerWindows();     // 把可见的小组件 / 网址导航留在桌面壳正上方
                }
                // Chrome 层弹窗（托盘「小组件」→ 小组件样式面板、「电脑工具」等）画在透明 Chrome 层上：
                // 以前这一分支从不跑 Frame / chrome::Draw，SyncChromeLayer 又把 Chrome 显示出来，
                // 结果是「点小组件没弹窗」，且一张残留窗口区域的透明 Chrome 窗挂在前台把桌面点击全吃掉
                // （桌面变不可操作）。弹窗打开期间照常跑 Frame + 绘制，关掉后回到轻量守护。
                static LARGE_INTEGER offChPrev = {};
                if (wpgal::IsOpen() || chrome::Visible()) {
                    LARGE_INTEGER nowCh;
                    QueryPerformanceCounter(&nowCh);
                    float cdt = offChPrev.QuadPart
                        ? (float)((double)(nowCh.QuadPart - offChPrev.QuadPart) / (double)freq.QuadPart)
                        : 0.05f;
                    offChPrev = nowCh;
                    if (cdt > 0.25f) cdt = 0.25f;
                    Frame(cdt, false);
                    if (chrome::Visible()) chrome::Draw(g.renderer, g.width, g.height, g.time);
                } else {
                    offChPrev.QuadPart = 0;
                }
            }
            WaitLoop(0.05);
            continue;
        }
        g_perfLoops++;

        // 自愈：explorer 重启/桌面重建时，旧 WorkerW 连同挂在它下面的壁纸窗口一起被销毁，
        // 我们手里的 hwnd 变成失效句柄（进程还在、画面和栅栏全没了）。探测到就重建窗口。
        if (g.hwnd) {
            static DWORD lastAliveCheck = 0;
            const DWORD tkAlive = GetTickCount();
            if (tkAlive - lastAliveCheck > 500) {
                lastAliveCheck = tkAlive;
                const HWND par = GetParent(g.hwnd);
                const bool dead = !IsWindow(g.hwnd) || (par && !IsWindow(par)) || (g.embedded && !par);
                if (dead) {
                    LogA("heal: shell window gone (explorer restarted), rebuild wallpaper window");
                    g.hwnd = nullptr;
                    g.embedded = false;
                    // 新 explorer 的图标列表是可见的：隐藏状态作废，避免状态与画面不一致
                    if (g.icons.IconsHidden()) g.icons.SetIconsHidden(false);
                    g_realLvHiddenByUs = false;
                }
            }
        }
        if (!g.hwnd) { RecoverWindow(); if (!g.running) break; }
        RetryRecoverTidy();

        // 自愈：窗口尺寸/挂载变化后（挂进 WorkerW、explorer 重启、改分辨率）
        // 后端缓冲必须跟着走，否则会呈现一片空白。
        {
            RECT rc = {};
            if (GetClientRect(g.hwnd, &rc) && rc.right > 0 && rc.bottom > 0 &&
                (rc.right != g.width || rc.bottom != g.height)) {
                NotifyResize(rc.right, rc.bottom);
            }
        }

        PollKeys();
        UpdateToastTick();         // 自动升级：后台检测新版本 → 桌面提示（idle 时也要跑）
        if (!g_peek) GuardTaskbarTopmost();
        {   // Win+D / 显示桌面：系统把 explorer 桌面壳顶到覆盖层前面时，立刻把壁纸窗口插回它正上方
            static DWORD lastRaiseChk = 0;
            const DWORD tkRaise = GetTickCount();
            if ((DWORD)(tkRaise - lastRaiseChk) >= 120) {
                lastRaiseChk = tkRaise;
                static bool raiseLogged = false;
                if (!g_peek && KeepWallpaperAboveDesktop()) {
                    if (!raiseLogged) { raiseLogged = true; LogA("shell: desktop shell above wallpaper -> overlay raised back"); }
                } else if (!g_peek) {
                    raiseLogged = false;
                }
            }
        }
        {   // 切换回 Windows 桌面时重新声明非全屏应用，避免任务栏被系统闪缩
            static int lastMacVis = -1;
            const int mv = macbar::Visible() ? 1 : 0;
            if (mv != lastMacVis) {
                lastMacVis = mv;
                if (!mv) MarkNotFullscreenApp(g.hwnd);
            }
        }

        // ---- 节奏控制：交互期间按显示器刷新率出帧；静态壁纸静止时零重绘零 Present，等输入唤醒 ----
        POINT cur = {};
        if (GetCursorPos(&cur)) {
            if (cur.x != lastCursor.x || cur.y != lastCursor.y) {
                lastCursor = cur;
                lastMoveTick = GetTickCount();
            }
        }
        // 只有前台是别的窗口「且光标在别的窗口上」时才认为桌面不在交互；
        // 光标在桌面上（即便别的窗口仍是前台，因为本窗口是 NOACTIVATE 不会抢前台）保持交互帧率
        const bool otherFgSlow = OtherAppForeground() && !g.overWallpaper;
        const bool cursorActive = (DWORD)(GetTickCount() - lastMoveTick) < 1200;

        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        // 整屏窗口盖住桌面（最大化浏览器 / 游戏 / 播放器）：一个像素都看不见，一帧都不画；
        // 但正在拖桌面图标时除外——要接住松手，才能把文件拖进这个全屏/最大化窗口里打开。
        if (WallpaperHidden() && g.dragIdx < 0) {
            if (!idleHidden) {
                char b[220];
                sprintf(b, "power: wallpaper hidden -> idle (%s)", g_coverWhy);
                LogA(b);
                idleHidden = true;
            }
            g.fpsFrames = 0;
            g.fpsTimer  = 0.0f;
            prev = now;                       // 恢复时不要拿一段巨大的 dt 去补动画
            wokeInput = false;
            // 桌面被整屏窗口盖住时壁纸不画，但托盘菜单 / 小组件面板等 Chrome 层弹窗仍要能用：
            // 以前这里直接 continue，SyncChromeLayer / Frame / chrome::Draw 全跳过 → 点托盘「小组件」
            // 后状态已是 open（日志有 featurepanel: open），但 Chrome 层窗口永不显示、点击也不处理，
            // 表现就是「点托盘里的按钮没反应 / 开关按不动」。这里照「关闭壁纸」分支的做法补上。
            SyncChromeLayer();
            static LARGE_INTEGER idleChPrev = {};
            if (wpgal::IsOpen() || chrome::Visible()) {
                LARGE_INTEGER nowCh;
                QueryPerformanceCounter(&nowCh);
                float cdt = idleChPrev.QuadPart
                    ? (float)((double)(nowCh.QuadPart - idleChPrev.QuadPart) / (double)freq.QuadPart)
                    : 0.05f;
                idleChPrev = nowCh;
                if (cdt > 0.25f) cdt = 0.25f;
                Frame(cdt, false);            // 只跑鼠标/面板交互逻辑，不出壁纸帧
                if (chrome::Visible()) chrome::Draw(g.renderer, g.width, g.height, g.time);
            } else {
                idleChPrev.QuadPart = 0;
            }
            g_loopIdle = 1;
            WaitLoop(0.05);
            g_loopIdle = 0;
            continue;
        }
        if (idleHidden) {
            LogA("power: wallpaper visible -> resume");
            idleHidden = false;
            prev = now;
        }

        float dt = (float)((double)(now.QuadPart - prev.QuadPart) / (double)freq.QuadPart);
        prev = now;
        if (dt > 0.25f) dt = 0.25f;

        const double nowMs = PerfNowMs();
        bool sceneAnimated = false;
        const bool sceneDue = SceneDueNow(nowMs, sceneAnimated);
        static LONG s_seenSbSeq = 0;
        const LONG sbSeqNow = InterlockedCompareExchange(&g_sbDirtySeq, 0, 0);
        const bool sbChanged = sbSeqNow != s_seenSbSeq;
        if (sbChanged) s_seenSbSeq = sbSeqNow;
        const bool uiBusy = g.dragIdx >= 0 || g.fenceIdx >= 0 || g.icons.MarqueeActive() ||
                            g.icons.LaunchpadOpen() || wpgal::IsOpen() || wpgal::IsMinimized() ||
                            g.icons.SearchBoxFocused() || sbChanged ||
                            g.icons.Pending() || g.icons.PrankAnimating() ||
                            g.mouseDown || g_lbDown != 0 || g.time < 4.0f;
        const bool uiActive = uiBusy || (cursorActive && g.overWallpaper);
        const bool needRender = sceneDue || uiActive || wokeInput || hadMsg;
        if (needRender) {
            if (sceneDue) ++g_rzScene;
            if (uiActive) ++g_rzUi;
            if (wokeInput) ++g_rzWoke;
            if (hadMsg) ++g_rzMsg;
        }

        const double tFrameStart = PerfNowMs();
        Frame(dt, needRender);
        if (needRender) {
            if (g_perfPrevFrameStart > 0.0) g_pfGap.add(tFrameStart - g_perfPrevFrameStart);
            g_perfPrevFrameStart = tFrameStart;
            g_pfWork.add(PerfNowMs() - tFrameStart);
            if (g_perfSceneMs > 0.0 || g_perfIconsMs > 0.0 || g_perfPresentMs > 0.0) {
                g_pfScene.add(g_perfSceneMs);
                g_pfIcons.add(g_perfIconsMs);
                g_pfPresent.add(g_perfPresentMs);
                g_pfRenders.add(1.0);
            }
            if (g_perfClickDetectMs >= 0.0) g_pfClickDetect.add(g_perfClickDetectMs);
            if (g_perfClickFullMs >= 0.0) g_pfClickFull.add(g_perfClickFullMs);
        } else {
            const double iw = PerfNowMs() - tFrameStart;
            g_pfIdleWork.add(iw);
            g_idleWorkSum += iw;
        }
        PerfMaybeLog();

        if (!needRender) {
            // 空闲：静态壁纸不重绘、不 Present，靠输入事件唤醒；动态壁纸按场景帧率醒来
            double waitMs = 100.0;
            if (sceneAnimated) {
                const int sfps = EffectiveSceneFps();
                const double next = g_lastSceneRenderMs + 1000.0 / (double)sfps - PerfNowMs();
                if (next < 1.0) waitMs = 0.001;
                else if (next < waitMs) waitMs = next;
            }
            g_loopIdle = 1;
            POINT cp2 = {};
            const bool moved = GetCursorPos(&cp2) &&
                               (cp2.x != lastCursor.x || cp2.y != lastCursor.y);
            if (moved) {
                lastCursor = cp2;
                lastMoveTick = GetTickCount();
                wokeInput = false;            // 下一轮 cursorActive=true 自然会出帧
                g_loopIdle = 0;
            } else if (waitMs > 1.0) {
                wokeInput = WaitLoop(waitMs / 1000.0);
                g_loopIdle = 0;
            } else {
                wokeInput = false;
                g_loopIdle = 0;
            }
        } else {
            const int baseFps = EffectiveSceneFps();
            int targetFps;
            if (uiActive) {
                // 交互反馈对齐显示器刷新率；前台是别的应用且壁纸是动态渲染时，避免抢 GPU 降到场景帧率
                targetFps = (otherFgSlow && sceneAnimated && g.dragIdx < 0)
                              ? std::min(165, std::max(30, baseFps)) : DisplayRefreshHz();
            } else {
                targetFps = baseFps;          // 仅动态壁纸的场景帧
            }
            const double used = (PerfNowMs() - tFrameStart) / 1000.0;
            double remain = 1.0 / (double)targetFps - used;
            if (remain > 0.0005) wokeInput = WaitLoop(remain);
            else wokeInput = false;

            // 只有连续出帧（交互帧 / 动态壁纸场景帧）才参与帧率与自动降质统计；
            // 静态壁纸空闲时每 2 秒一次的巡检帧不算帧率，否则 auto_quality 会把巡检误判成卡顿降密度
            if (uiActive || sceneAnimated) {
                g.fpsFrames++;
                g.fpsTimer += dt;
                if (g.fpsTimer >= 0.5f) {
                    g.fps = (float)g.fpsFrames / g.fpsTimer;
                    g.fpsFrames = 0;
                    g.fpsTimer = 0.0f;
                    if (g.cfg.autoQuality) {
                        if (g.fps < 46.0f) {
                            g.slowTimer += 0.5f;
                            if (g.slowTimer > 2.0f && g.cfg.density > 0.30f) {
                                SetDensity(g.cfg.density - 0.12f);
                                g.slowTimer = 0.0f;
                            }
                        } else {
                            g.slowTimer = 0.0f;
                        }
                    }
                }
            } else {
                g.fpsFrames = 0;
                g.fpsTimer = 0.0f;
            }
        }
    }

    SaveConfig(g.cfgPath, g.cfg);
    nav::Shutdown();
    widgets::Shutdown();
    pet::Stop();
    // 宠物退出时若桌面图标还被它弄乱着，这里兜底复原（自绘模式清偏移即可；真桌面模式再摆回去）
    const pet::PrankCommand lastPrank = pet::PrankPoll();
    if (lastPrank.action == pet::PRANK_RESTORE || g.icons.PrankHasAny()) {
        g.icons.PrankClear();
        if (g.cfg.featTidy && g.cfg.nativeDesk) TidyRealDesktopIcons();
    }
    ShutdownTray();
    macbar::Shutdown();
    chrome::Shutdown();
    for (Scene* s : g.scenes) delete s;
    g.scenes.clear();
    g.renderer.Shutdown();
    if (g.hwnd) DestroyWindow(g.hwnd);
    if (g.icons.IconsHidden()) g.icons.SetIconsHidden(false);
    RestoreRealDesktopIconList();     // 退出时把 explorer 真实桌面图标列表还回去（无条件，避免残留隐藏）
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    UnregisterClassW(kClassName, inst);
    return 0;
}
