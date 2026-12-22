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
#include <commdlg.h>
#include <wininet.h>
#include <windowsx.h>
#include <commctrl.h>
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
#include "scene_video.h"
#include "scene_image.h"
#include "scene_desktop.h"
#include "onlinephotos.h"
#include "update.h"
#include "kantu.h"
#include "pet.h"
#include "transfer.h"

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
    int   dockSlot = -1;      // 正在拖动的 Dock 收藏槽位（-1 = 没在拖）
    bool  newFenceAtStart = false;   // --new-fence：启动后在鼠标处新建一个格子
    POINT pressPos = { 0, 0 };
    POINT hookPress = { 0, 0 };       // 低级钩子记下的本次左键按下点（客户区坐标）
    bool  hookPressValid = false;     // hookPress 是否有待消费的按下点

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

// ---------------------------------------------------------------- Rust Desktop Icons（桌面整理引擎）
// 桌面整理整体由开源引擎 Rust Desktop Icons（third_party/rust-desktop-icons 源码，build.ps1 编译为
// rust-desktop-icons.exe 放在主程序同目录）接管：真实桌面图标 + 独立栅栏窗口，本程序不再包含内置桌面整理。
// 壁纸窗口始终沉到真实桌面图标之下，启动时带起引擎、退出时正常关闭引擎。
static HANDLE g_rdiProc = nullptr;      // 由本程序拉起的 rdi 进程（仅这种实例才由我们负责关闭）
static DWORD  g_rdiPid  = 0;

static std::wstring RdiExePath() { return JoinPath(ExeDir(), L"rust-desktop-icons.exe"); }

static bool RdiExePresent()
{
    static int cached = -1;
    if (cached < 0) cached = (GetFileAttributesW(RdiExePath().c_str()) != INVALID_FILE_ATTRIBUTES) ? 1 : 0;
    return cached == 1;
}

// 壁纸窗口是否沉到真实桌面图标之下：始终是（桌面图标由 explorer + RDI 掌管）
static bool DesktopBehind() { return true; }

static HWND RdiTrayWindow() { return FindWindowW(L"RustDesktopIcons.Tray", nullptr); }

// 给 rdi 发命令：--new 新建栅栏、--portal 新建门户栅栏、空参数=打开设置（已有实例由其单实例转发处理）
static void RunRdiTool(const wchar_t* arg)
{
    if (!RdiExePresent()) return;
    std::wstring cmd = L"\"" + RdiExePath() + L"\"";
    if (arg && *arg) { cmd += L" "; cmd += arg; }
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    const std::wstring dir = ExeDir();
    if (CreateProcessW(RdiExePath().c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        char b[128];
        sprintf(b, "rdi: tool '%ls' sent", arg ? arg : L"settings");
        LogA(b);
    } else {
        LogA("rdi: tool launch FAILED");
    }
}

// RDI 是随本程序带起 / 关闭的桌面整理引擎，不需要它再自己注册 Windows 开机启动
// （否则本程序退出后，开机时它仍会被它自己的启动项单独拉起来）。
// 在拉起引擎之前把它的配置 autostart 关掉；它启动时会按配置移除自己注册的开机项。
static void DisableRdiSelfAutostart()
{
    wchar_t lad[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", lad, MAX_PATH)) return;
    const std::wstring dir = std::wstring(lad) + L"\\RustDesktopIcons";
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring cfg = dir + L"\\config.json";
    std::string s;
    if (FILE* f = _wfopen(cfg.c_str(), L"rb")) {
        fseek(f, 0, SEEK_END);
        const long n = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (n > 0 && n <= 4 * 1024 * 1024) { s.resize((size_t)n); (void)fread(&s[0], 1, (size_t)n, f); }
        fclose(f);
    }
    bool changed = false;
    if (s.empty()) {
        // 首次运行：按最小配置预置。version 写当前引擎版本 → 不弹它的「新功能」引导窗；
        // auto_update 关掉 → 不自行联网升级替换随程序分发的引擎（版本随本程序发布一起更新）。
        s = "{\"autostart\": false, \"auto_update\": false, \"version\": \"1.6.0\"}";
        changed = true;
    } else {
        auto forceFalse = [&](const char* key) {
            const size_t p = s.find(key);
            if (p == std::string::npos) return;
            const size_t q = s.find("true", p), r = s.find("false", p);
            if (q != std::string::npos && (r == std::string::npos || q < r)) { s.replace(q, 4, "false"); changed = true; }
        };
        auto ensure = [&](const char* key, const char* val) {
            if (s.find(key) != std::string::npos) return;
            const size_t b = s.find('{');
            if (b != std::string::npos) { s.insert(b + 1, std::string(key) + ": " + val + ", "); changed = true; }
        };
        forceFalse("\"autostart\"");
        forceFalse("\"auto_update\"");
        ensure("\"autostart\"", "false");
        ensure("\"auto_update\"", "false");
        ensure("\"version\"", "\"1.6.0\"");
    }
    if (!changed) return;
    if (FILE* w = _wfopen(cfg.c_str(), L"wb")) { fwrite(s.data(), 1, s.size(), w); fclose(w); }
}

static void StartRdiOrganizer()
{
    if (!RdiExePresent()) { LogA("rdi: rust-desktop-icons.exe missing next to app, desktop organizer unavailable"); return; }
    if (RdiTrayWindow()) { LogA("rdi: already running, attach only"); return; }
    DisableRdiSelfAutostart();
    std::wstring exe = RdiExePath(), dir = ExeDir();
    std::wstring cmd = L"\"" + exe + L"\"";
    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {};
    if (CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, dir.c_str(), &si, &pi)) {
        g_rdiProc = pi.hProcess;
        g_rdiPid  = pi.dwProcessId;
        CloseHandle(pi.hThread);
        char b[128]; sprintf(b, "rdi: launched engine pid=%lu", (unsigned long)g_rdiPid);
        LogA(b);
    } else {
        char b[128]; sprintf(b, "rdi: launch FAILED err=%lu", (unsigned long)GetLastError());
        LogA(b);
    }
}

// 退出：只关闭由本程序拉起的 rdi 实例。先 WM_CLOSE 走它的正常退出（还原/保存桌面图标位置），4 秒不退出才强杀
static void StopRdiOrganizer()
{
    if (!g_rdiProc) return;
    if (HWND tray = RdiTrayWindow()) PostMessageW(tray, WM_CLOSE, 0, 0);
    if (WaitForSingleObject(g_rdiProc, 4000) == WAIT_TIMEOUT) {
        LogA("rdi: graceful close timed out, terminating");
        TerminateProcess(g_rdiProc, 0);
        WaitForSingleObject(g_rdiProc, 1000);
    } else {
        LogA("rdi: closed");
    }
    CloseHandle(g_rdiProc);
    g_rdiProc = nullptr;
    g_rdiPid  = 0;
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

    // 桌面分层模式（含外部整理引擎接管）：桌面图标在这台机器上是 Progman 的子窗口 SHELLDLL_DefView，
    // 只要还是顶层窗口，怎么排都压在图标上面。成熟做法（Lively / Weebp）是把自己的窗口
    // 变成 Progman 的子窗口，并压到它所有子窗口的最下面 —— 于是"壁纸在图标之下"，
    // 图标的一切（选中/拖拽/右键/重命名/角标）都还是 explorer 原生的。
    if (DesktopBehind()) {
        // 挂到「图标层后面的那个 WorkerW」（背景层）；拆不出来才退回 Progman 最底的老办法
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
        SetWindowPos(g.hwnd, HWND_BOTTOM, 0, 0, tw > 0 ? tw : 0, th > 0 ? th : 0,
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
static bool SinkAboveDesktop()
{
    if (DesktopBehind()) {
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
    return true;
}

static bool g_peek;   // Peek 速览态（定义见下方 TogglePeek）
// 覆盖层模式：Win+D / 显示桌面后，系统会把 explorer 的桌面壳（Progman，连同原生图标层）提到最前面盖住我们。
// 一旦命中测到「壁纸窗口上面是桌面壳」，立刻把覆盖层重新插回桌面壳正上方（仍低于任务栏和普通应用）。
static bool KeepWallpaperAboveDesktop()
{
    if (g_peek) return false;
    if (!g.hwnd || g.embedded || DesktopBehind() || !IsWindowVisible(g.hwnd) || IsIconic(g.hwnd)) return false;
    POINT p = { g.width / 2, g.height / 2 };
    HWND at = WindowFromPoint(p);
    if (!at) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(at, &pid);
    if (pid == GetCurrentProcessId()) return false;       // 我们已经在最上面
    if (!IsShellDesktopWindow(at)) return false;          // 被普通应用窗口盖住：不抢
    const bool moved = SinkAboveDesktop();
    if (moved) MarkNotFullscreenApp(g.hwnd);              // 重新声明非全屏，防止任务栏 topmost 被系统摘掉
    return moved;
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
    if (g.embedded) {
        SetParent(g.hwnd, nullptr);
        g.embedded = false;
    }

    SetWindowLongPtrW(g.hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE);
    SetWindowLongPtrW(g.hwnd, GWL_EXSTYLE,
                      WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES);
    DragAcceptFiles(g.hwnd, TRUE);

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
    g.scenes[g.sceneIndex]->SetDensity(g.cfg.density);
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
    IDM_SEARCH, IDM_DOCK, IDM_LAUNCHPAD, IDM_MACBAR, IDM_DOCK_RESET,
    IDM_MACBAR_TRAY, IDM_MODE_WIN = 1030, IDM_MODE_MAC = 1031, IDM_SEARCHBOX = 1032,
    IDM_PICK_VIDEO = 1033, IDM_PICK_IMAGE = 1034, IDM_SEARCHBOX_RESET = 1035, IDM_WP_AUTO = 1036,
    IDM_WP_OCEAN = 1021, IDM_WP_NEBULA = 1022, IDM_WP_VIDEO = 1023, IDM_WP_IMAGE = 1024,
    IDM_WP_AURORA = 1025, IDM_WP_SAKURA = 1026, IDM_WP_CYBER = 1027, IDM_WP_FOREST = 1028,
    IDM_WP_DESKTOP = 1029, IDM_AUTOSTART = 1037, IDM_TASKBAR_KEEP = 1038, IDM_ABOUT = 1039,
    IDM_WP_GALLERY = 1044, IDM_SEARCHBOX_BIGGER = 1045, IDM_SEARCHBOX_SMALLER = 1046,
    IDM_PET_START = 1047, IDM_PET_EXIT = 1048, IDM_TRANSFER = 1049,
    IDM_RDI_NEW = 1050, IDM_RDI_PORTAL, IDM_RDI_OPEN, IDM_RDI_MISSING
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

static void ShowHelpBox()
{
    const std::wstring msg =
        L"3A动态桌面（WALLMOTION）\n\n"
        L"多款动态壁纸（托盘「壁纸选择」或 macOS 菜单栏「壁纸」打开壁纸选择器）\n"
        L"  · 捕鱼达人：点击桌面朝目标发射渔网，网住鱼得金币；连续捕获触发连击加成（鲨鱼 100、金龙鱼 60）\n"
        L"  · 星云磁场：紫色星云团与暗尘带、柔和核心辉光、稀疏星点与漂浮星尘（鼠标点亮紫粉光晕）\n"
        L"  · 本机壁纸：直接使用当前 Windows 桌面壁纸（系统更换壁纸后自动更新）\n"
        L"  · 极光雪原：极光帘幕 + 雪山 + 冰湖倒影 + 飘雪（鼠标让极光微抬）\n"
        L"  · 樱色黄昏：落日、鸟居剪影、水面倒影 + 飘落樱花瓣（鼠标拨开花瓣）\n"
        L"  · 赛博霓虹：雨夜霓虹都市、飞车光轨、湿街倒影（鼠标点亮霓虹光晕）\n"
        L"  · 萤火森林：夜林月光、光柱雾气 + 萤火虫（鼠标吸引萤火虫）\n"
        L"  · 自动壁纸：每 30 秒自动切换一张联网精选美图（必应每日壁纸，后台下载缓存；离线时轮换缓存或内置动态壁纸）\n\n"
        L"桌面整理（Rust Desktop Icons）\n"
        L"  · 桌面图标与整理框由同目录的 rust-desktop-icons.exe 接管，壁纸沉在真实图标之下\n"
        L"  · 桌面空白处右键「创建 RDI 区域」，或托盘菜单「桌面整理 ▸ 新建整理框」新建框；「新建门户整理框…」把任意文件夹映射成实时栅栏\n"
        L"  · 图标选中 / 右键 / 重命名 / 拖动全部保持 Windows 原生行为\n"
        L"  · 托盘菜单「桌面整理 ▸ Rust Desktop Icons 设置…」可调整外观 / 隐私 / 快捷键 / 备份等\n"
        L"  · Ctrl+Alt+F（引擎桌面搜索）与 Ctrl+Alt+Space（速览桌面栅栏）由引擎提供；本程序的本地搜索在托盘「桌面整理 ▸ 本地搜索」\n\n"
        L"桌面搜索框 / 本地搜索\n"
        L"  · 桌面搜索框点一下即可打开本地搜索；也可以直接在桌面上打字，自动打开搜索并输入\n"
        L"  · 拖搜索框的右边缘 / 下边缘 / 右下角可调整大小（尺寸自动记住）\n"
        L"  · 托盘菜单「桌面整理 ▸」可开关「桌面搜索框」、复位位置，或用「搜索框放大 / 缩小」微调\n"
        L"  · 搜索窗支持分类胶囊筛选，结果右键可打开所在位置 / 复制完整路径\n\n"
        L"文件互传（手机扫码）\n"
        L"  · 托盘菜单「文件互传…」：打开电脑端页面并显示二维码\n"
        L"  · 手机和电脑连同一个 Wi-Fi，扫码后在手机页面选文件上传到电脑（保存在「下载\\3A互传」），或下载电脑发到发送区的文件\n"
        L"  · 只在局域网内直连，不经过外网；首次使用若 Windows 防火墙弹窗请点「允许访问」\n\n"
        L"托盘菜单分类\n"
        L"  · 右侧「壁纸选择」直接打开壁纸选择器；壁纸密度在「动态壁纸」页底部调节\n"
        L"  · 最上方「文件互传」打开手机扫码互传页面\n"
        L"  · 「桌面整理 ▸」Rust Desktop Icons 入口、本地搜索与桌面搜索框设置\n"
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
        L"  · 鼠标扫过时图标随距离柔和起伏放大，停在一格不再闪烁\n\n"
        L"Launchpad 全屏面板（F8，或托盘菜单 / Dock 启动台按钮）\n"
        L"  · 默认显示一屏热门应用；直接打字可搜索本机全部软件（支持拼音 / 英文别名）\n"
        L"  · 回车启动第一个结果，退格删字，Esc 关闭\n\n"
        L"顶部菜单栏右上角：运行中 / 托盘里的软件图标\n"
        L"  · 点一下前置该窗口，右键弹它的系统菜单\n"
        L"左上或右下托盘图标右键：点 Windows 桌面 / macOS 桌面 一键切换整套界面\n"
        L"  · Windows 桌面：原生桌面 + Rust Desktop Icons 整理框 + 捕鱼达人壁纸\n"
        L"  · macOS 桌面：Dock + 顶部菜单栏 + 星云磁场壁纸\n"
        L"热键：F1 形态  F8 Launchpad  F3 减密  F4 加密  Ctrl+Alt+F 引擎搜索  Ctrl+Alt+Space 引擎速览  空格 暂停  F9 退出";
    ShowMessageAsync(msg, L"3A动态桌面 · 使用说明", MB_ICONINFORMATION);
}

// ---------------------------------------------------------------- 关于（软件更新 / 官网 / 交流群）
// 托盘菜单 / 菜单栏「关于」点开：一个自绘的深色小窗（独立线程 + 自己的消息循环，
// 不占主渲染循环，壁纸照常动）。三块内容：
//   · 软件更新：当前版本 + 「检查更新」→ 后台探测官网 exe（Last-Modified 比本机 exe 新 = 有新版本）；
//     「立即下载」走 update.cpp：多线程 Range 分块下载 + 断点续传（.part / .part.state），
//     完成后「立即更新」→ 新 exe 的 --apply-update 等旧进程退出、覆盖、重启
//   · 官网：https://autoaiai.com/wallmotion/
//   · 交流群：GitHub Issues（问题反馈与功能建议）
static const wchar_t* kAppVersion  = L"1.3.0";
static const wchar_t* kWmSiteUrl   = L"https://autoaiai.com/wallmotion/";
static const wchar_t* kWmGroupUrl  = L"https://github.com/AutoAiAi/WallMotion/issues";
// 更新源：GitHub Releases 为主（latest/download 自动指向最新版本），官网作为备用镜像
static const wchar_t* kWmUpdateUrl    = L"https://github.com/AutoAiAi/WallMotion/releases/latest/download/3A-WallMotion.exe";
static const wchar_t* kWmUpdateMirror = L"https://autoaiai.com/wallmotion/3A-WallMotion.exe";
// 可选更新源（下载慢时可在「关于」里切换；选择会保存到配置）
struct AboutSource { const wchar_t* label; const wchar_t* url; };
static const AboutSource kAboutSources[] = {
    { L"GitHub 官方",      L"https://github.com/AutoAiAi/WallMotion/releases/latest/download/3A-WallMotion.exe" },
    { L"GitHub 镜像 gh-proxy", L"https://gh-proxy.com/https://github.com/AutoAiAi/WallMotion/releases/latest/download/3A-WallMotion.exe" },
    { L"GitHub 镜像 ghfast",   L"https://ghfast.top/https://github.com/AutoAiAi/WallMotion/releases/latest/download/3A-WallMotion.exe" },
    { L"官网",             L"https://autoaiai.com/wallmotion/3A-WallMotion.exe" },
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
    DrawTextW(mem, L"3A动态桌面", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    std::wstring sub = L"WALLMOTION · v";
    sub += kAppVersion;
    sub += L" · 动态壁纸 + 桌面整理";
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
    DrawTextW(mem, L"软件更新", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    std::wstring ver = L"当前版本  v";
    ver += kAppVersion;
    if (!g_about.localDate.empty()) { ver += L"  ·  构建于 "; ver += g_about.localDate; }
    tr = { 24, 126, kAboutW - 24, 146 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, ver.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    AboutRoundButton(mem, g_about.rcCheck, g_about.phase == 1 ? L"检查中…" : L"检查更新",
                     g_about.hover == 2, g_about.press == 2, g_about.fBtn);
    if (AboutDlBtnVisible()) {
        const wchar_t* dlLabel = g_about.phase == 5 ? L"取消下载" :
                                 g_about.phase == 6 ? L"继续下载" :
                                 g_about.phase == 7 ? L"立即更新" :
                                 g_about.phase == 8 ? L"重新下载" : L"立即下载";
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
    DrawTextW(mem, L"官网", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 270, kAboutW - 24, 290 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, kWmSiteUrl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    AboutRoundButton(mem, g_about.rcSite, L"访问官网", g_about.hover == 4, g_about.press == 4, g_about.fBtn);

    AboutFillRect(mem, 24, 338, kAboutW - 24, 339, RGB(230, 234, 241));

    // ---- 交流群
    tr = { 24, 348, kAboutW - 24, 368 };
    SelectObject(mem, g_about.fSect);
    SetTextColor(mem, kAccent);
    DrawTextW(mem, L"交流群", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 372, kAboutW - 24, 390 };
    SelectObject(mem, g_about.fText);
    SetTextColor(mem, kText);
    DrawTextW(mem, L"问题反馈与功能建议（GitHub Issues）", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    tr = { 24, 390, kAboutW - 24, 406 };
    SelectObject(mem, g_about.fSmall);
    SetTextColor(mem, kDim);
    DrawTextW(mem, kWmGroupUrl, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    AboutRoundButton(mem, g_about.rcGroup, L"加入交流群", g_about.hover == 5, g_about.press == 5, g_about.fBtn);
    AboutRoundButton(mem, g_about.rcHelp, L"使用说明", g_about.hover == 7, g_about.press == 7, g_about.fBtn);

    // ---- 关闭
    AboutRoundButton(mem, g_about.rcClose, L"关闭", g_about.hover == 1, g_about.press == 1, g_about.fBtn);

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
    std::wstring text = L"检查更新失败，请检查网络后重试";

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
                swprintf(buf, 160, L"发现新版本 v%ls（%.1f MB）", tag.c_str(), info.total / 1048576.0);
            } else {
                swprintf(buf, 160, L"发现新版本（%04d-%02d-%02d 更新，%.1f MB）",
                         info.remoteTime.wYear, info.remoteTime.wMonth, info.remoteTime.wDay,
                         info.total / 1048576.0);
            }
            text = buf;
        } else {
            phase = 2;
            text = L"已是最新版本";
            wchar_t buf[160] = {};
            swprintf(buf, 160, L"已是最新版本（当前 v%ls）", kAppVersion);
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
            swprintf(sbuf, 160, L"当前源下载失败，正在切换：%ls", kAboutSources[idx].label);
            g_about.status = sbuf;
            if (IsWindow(hwnd)) InvalidateRect(hwnd, nullptr, FALSE);
            LogA("about: switch download source");
            Sleep(300);
        }
        for (int attempt = 0; attempt < 4 && !g_about.dlCancel; ++attempt) {
            if (attempt > 0) {
                g_about.status = L"下载连接卡住，正在自动续传…";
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
    g_about.status = L"正在连接更新服务器…";
    InvalidateRect(hwnd, nullptr, FALSE);
    HANDLE th = CreateThread(nullptr, 0, AboutDownloadThread, hwnd, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        InterlockedExchange(&s_dlRunning, 0);
        g_about.phase = 8;
        g_about.status = L"无法启动下载线程";
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void AboutLaunchApply(HWND hwnd)
{
    const std::wstring newExe = wmupd::NewExePath();
    if (GetFileAttributesW(newExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
        g_about.phase = 3;
        g_about.status = L"更新文件不存在，请重新下载";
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
        // 旧进程退出，新 exe 会等我们结束再覆盖并重启
        PostQuitMessage(0);
    } else {
        g_about.status = L"启动更新程序失败，请右键以管理员身份运行后重试";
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
        g_about.status = L"正在检查更新…";
        InvalidateRect(hwnd, nullptr, FALSE);
        {
            HANDLE th = CreateThread(nullptr, 0, AboutUpdateThread, hwnd, 0, nullptr);
            if (th) CloseHandle(th);
            else { g_about.phase = 4; g_about.status = L"检查更新失败，请稍后重试"; }
        }
        break;
    case 3:
        if (g_about.phase == 5) { InterlockedExchange(&g_about.dlCancel, 1); g_about.status = L"正在取消…"; InvalidateRect(hwnd, nullptr, FALSE); }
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
            std::wstring s = L"已切换更新源：";
            s += kAboutSources[g_about.source].label;
            s += L"，请点击「检查更新」";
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
                swprintf(buf, 160, L"正在下载 %d%%  %ls / %ls", pct, AboutFmtSize(d).c_str(), AboutFmtSize(t).c_str());
            else
                swprintf(buf, 160, L"正在连接更新服务器…");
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
                    g_about.status += L"，检测到上次未下完的文件，可继续下载";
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
                g_about.status = L"新版本已下载完成，点「立即更新」自动重启升级";
            } else {
                const bool canceled = (r->text == L"已取消");
                const long long d = InterlockedCompareExchange64(&g_about.dlDone, 0, 0);
                const long long t = InterlockedCompareExchange64(&g_about.dlTotal, 0, 0);
                if (t > 0 && d > 0 && d < t) {
                    g_about.phase = 6;
                    wchar_t buf[200] = {};
                    if (canceled)
                        swprintf(buf, 200, L"已暂停下载（已完成 %d%%），点「继续下载」从断点续传",
                                 (int)(d * 100 / t));
                    else
                        swprintf(buf, 200, L"下载中断（已完成 %d%%），点「继续下载」从断点续传",
                                 (int)(d * 100 / t));
                    g_about.status = buf;
                } else {
                    g_about.phase = 8;
                    g_about.status = r->text.empty() ? L"下载失败，请稍后重试" : r->text;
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

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, kAboutClass, L"关于 3A动态桌面",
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
    if (s_ut.phase == 1)      sub = L"点击自动下载并安装 · 退出旧版后打开新版";
    else if (s_ut.phase == 2) { wchar_t b[64] = {}; swprintf(b, 64, L"正在下载新版本… %d%%", s_ut.pct); sub = b; }
    else if (s_ut.phase == 3) sub = L"更新下载失败，点击重试";
    else if (s_ut.phase == 4) sub = L"正在退出旧版并安装新版，马上重新打开…";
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
        const wchar_t* label = s_ut.phase == 1 ? L"立即更新" : (s_ut.phase == 2 ? L"下载中" : L"重试");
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
                                    L"WallMotionUpdateToast", L"发现新版本", WS_POPUP,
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
            if (newer) { title = L"发现新版本 v" + tag; skip = tag; }
        } else if (info.newer) {
            newer = true;
            wchar_t b[64] = {};
            swprintf(b, 64, L"%04d-%02d-%02d", info.remoteTime.wYear, info.remoteTime.wMonth, info.remoteTime.wDay);
            title = std::wstring(L"发现新版本（") + b + L"）";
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
    std::wstring tip = L"3A动态桌面 · ";
    if (g.sceneIndex == 3 && g_imageScene && g_imageScene->IsOpen() &&
        onlinephotos::IsOnlinePath(g_imageScene->File())) {
        const std::wstring t = onlinephotos::TitleFor(g_imageScene->File());
        tip += t.empty() ? L"在线美图" : (L"在线美图 · " + t);
    } else {
        tip += sc ? sc->Name() : L"–";
    }
    swprintf(nid.szTip, 128, L"%ls", tip.c_str());
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

// 自动壁纸：优先切换联网美图（必应每日壁纸，后台下载缓存）；
// 网络不可用且无缓存时，回退到内置六款程序化壁纸之间轮换。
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
    static const int kOrder[] = { 0, 1, 4, 5, 6, 7 };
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
        const wchar_t* label = L"打开 3A动态桌面";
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
namespace wpgal { void Open(); }

// ---------------------------------------------------------------- 弹出菜单（独立线程，不阻塞主循环）
// TrackPopupMenu 是模态的：以前直接在主循环里弹菜单，菜单开着期间壁纸动画、图标拖拽、搜索热键全部停住，
// 从任务栏/桌面右键「打开 3A 桌面整理」再次唤起时整个界面看着就像假死。
// 现在把菜单放到一个短命的工作线程里弹：主渲染循环照常跑，选中的菜单项再投递回主线程执行。
enum WallpaperMenuCmd {
    WP_OCEAN = 3001, WP_NEBULA, WP_AURORA, WP_SAKURA, WP_CYBER, WP_FOREST,
    WP_DESKTOP, WP_IMAGE, WP_VIDEO, WP_PICK_IMAGE, WP_PICK_VIDEO, WP_AUTO
};

static LONG g_menuBusy = 0;   // 同一时间只允许弹一个菜单

static HMENU BuildWallpaperMenu();
static void FillWallpaperMenu(HMENU m);

// ---- 桌面宠物（内置在主程序进程内，不再依赖单独的 DesktopPet.exe）
static void StartDesktopPet()
{
    if (pet::IsRunning()) {
        pet::Show();
        return;
    }
    pet::SetEnabled(true);
    if (!pet::Start()) {
        ShowMessageAsync(L"桌面宠物启动失败。", L"桌面宠物", MB_ICONINFORMATION);
    }
}

static void StopDesktopPet()
{
    pet::Stop();
    pet::SetEnabled(false);      // 下次启动主程序不再自动带出宠物
}

// 打开「文件互传」面板：启动本地服务并用默认浏览器打开展示二维码的页面
static void OpenTransferPanel()
{
    std::wstring terr;
    if (!transfer::OpenPanel(&terr)) {
        ShowMessageAsync(L"文件互传启动失败：" + (terr.empty() ? std::wstring(L"未知错误") : terr),
                         L"文件互传", MB_ICONINFORMATION);
    }
}

static HMENU BuildTrayMenu()
{
    const bool macMode = macbar::Visible();

    HMENU m = CreatePopupMenu();

    // 壁纸选择：点击直接打开壁纸选择器；密度调节在选择器「动态壁纸」页底部
    AppendMenuW(m, MF_STRING, IDM_WP_GALLERY, L"壁纸选择…");

    AppendMenuW(m, MF_STRING, IDM_TRANSFER, L"文件互传…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);

    // 两个独立分类：桌面整理 / 桌面宠物
    HMENU tidyMenu = CreatePopupMenu();
    // 桌面整理由 Rust Desktop Icons 引擎接管：子菜单只保留它的入口 + 本程序自己的本地搜索 / 搜索框
    const bool rdiOk = RdiExePresent();
    const UINT rdiFlag = rdiOk ? MF_STRING : (MF_STRING | MF_GRAYED | MF_DISABLED);
    if (!rdiOk)
        AppendMenuW(tidyMenu, MF_STRING | MF_GRAYED | MF_DISABLED, IDM_RDI_MISSING,
                    L"未找到 rust-desktop-icons.exe（桌面整理不可用）");
    AppendMenuW(tidyMenu, rdiFlag, IDM_RDI_NEW, L"新建整理框（Rust Desktop Icons）");
    AppendMenuW(tidyMenu, rdiFlag, IDM_RDI_PORTAL, L"新建门户整理框（Rust Desktop Icons）…");
    AppendMenuW(tidyMenu, rdiFlag, IDM_RDI_OPEN, L"Rust Desktop Icons 设置…");
    AppendMenuW(tidyMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tidyMenu, MF_STRING, IDM_SEARCH, L"本地搜索");
    AppendMenuW(tidyMenu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(tidyMenu, MF_STRING | (g.icons.SearchBoxOn() ? MF_CHECKED : 0), IDM_SEARCHBOX, L"桌面搜索框");
    AppendMenuW(tidyMenu, MF_STRING, IDM_SEARCHBOX_RESET, L"搜索框位置复位");
    AppendMenuW(tidyMenu, MF_STRING, IDM_SEARCHBOX_BIGGER, L"搜索框放大");
    AppendMenuW(tidyMenu, MF_STRING, IDM_SEARCHBOX_SMALLER, L"搜索框缩小");
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)tidyMenu, L"桌面整理");

    HMENU petMenu = CreatePopupMenu();
    const bool petRunning = pet::IsRunning();
    AppendMenuW(petMenu, MF_STRING | (petRunning ? MF_CHECKED : 0), IDM_PET_START,
                petRunning ? L"桌面宠物运行中（点击前置）" : L"启动桌面宠物");
    AppendMenuW(petMenu, MF_STRING, IDM_PET_EXIT, L"退出桌面宠物");
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)petMenu, L"桌面宠物");

    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // 外壳风格：Dock / 顶部菜单栏 / 默认壁纸（图标与栅栏始终由 Rust Desktop Icons 管理）
    AppendMenuW(m, MF_STRING | (!macMode ? MF_CHECKED : 0), IDM_MODE_WIN, L"Windows 桌面");
    AppendMenuW(m, MF_STRING | (macMode ? MF_CHECKED : 0),  IDM_MODE_MAC, L"macOS 桌面");
    AppendMenuW(m, MF_STRING | (g.icons.DockOn() ? MF_CHECKED : 0), IDM_DOCK, L"Dock 栏");
    AppendMenuW(m, MF_STRING | (macbar::Visible() ? MF_CHECKED : 0), IDM_MACBAR, L"顶部菜单栏");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g.paused ? MF_CHECKED : 0), IDM_PAUSE, L"暂停壁纸动画");
    AppendMenuW(m, MF_STRING, IDM_LAUNCHPAD, L"Launchpad 全屏面板");
    AppendMenuW(m, MF_STRING | (IsAutoStartEnabled() ? MF_CHECKED : 0), IDM_AUTOSTART, L"开机启动");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_ABOUT, L"关于 3A动态桌面");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_EXIT, L"退出");
    return m;
}

// 壁纸分类里的具体项（场景 / 本地壁纸 / 自动壁纸 / 密度）。
// 抽出来供托盘「壁纸选择」分类复用；顶部菜单栏的「壁纸」按钮仍用 BuildWallpaperMenu 单独成菜单。
static void FillWallpaperMenu(HMENU m)
{
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 0 ? MF_CHECKED : 0), WP_OCEAN,  L"捕鱼达人");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 1 ? MF_CHECKED : 0), WP_NEBULA, L"星云磁场");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 4 ? MF_CHECKED : 0), WP_AURORA, L"极光雪原");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 5 ? MF_CHECKED : 0), WP_SAKURA, L"樱色黄昏");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 6 ? MF_CHECKED : 0), WP_CYBER,  L"赛博霓虹");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 7 ? MF_CHECKED : 0), WP_FOREST, L"萤火森林");
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 8 ? MF_CHECKED : 0), WP_DESKTOP, L"本机壁纸");
    std::wstring il = g.cfg.image.empty() ? L"图片壁纸（点击选择图片…）" : L"图片壁纸（本地图片）";
    if (g_imageScene && g_imageScene->IsOpen() && onlinephotos::IsOnlinePath(g_imageScene->File()))
        il = L"图片壁纸（" + ImageDisplayName() + L"）";
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 3 ? MF_CHECKED : 0), WP_IMAGE, il.c_str());
    const std::wstring vl = g.cfg.video.empty() ? L"视频壁纸（点击选择视频…）" : L"视频壁纸（本地视频）";
    AppendMenuW(m, MF_STRING | (g.sceneIndex == 2 ? MF_CHECKED : 0), WP_VIDEO, vl.c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (g.cfg.autoWallpaper ? MF_CHECKED : 0), WP_AUTO, L"自动壁纸（联网美图，每 30 秒换一张）");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, WP_PICK_IMAGE, L"选择本地图片…");
    AppendMenuW(m, MF_STRING, WP_PICK_VIDEO, L"选择本地视频…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    HMENU densMenu = CreatePopupMenu();
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_UP,    L"密度 +");
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_DOWN,  L"密度 -");
    AppendMenuW(densMenu, MF_STRING, IDM_DENS_RESET, L"密度复位");
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)densMenu, L"壁纸密度");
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
    if (cmd == IDM_DENS_UP)    { SetDensity(g.cfg.density + 0.15f); return; }
    if (cmd == IDM_DENS_DOWN)  { SetDensity(g.cfg.density - 0.15f); return; }
    if (cmd == IDM_DENS_RESET) { SetDensity(1.0f); return; }
    if (cmd == WP_OCEAN || cmd == WP_NEBULA || cmd == WP_AURORA || cmd == WP_SAKURA ||
        cmd == WP_CYBER || cmd == WP_FOREST) {
        static const int kMap[][2] = {
            { WP_OCEAN, 0 }, { WP_NEBULA, 1 }, { WP_AURORA, 4 },
            { WP_SAKURA, 5 }, { WP_CYBER, 6 }, { WP_FOREST, 7 },
        };
        for (int i = 0; i < 6; ++i) {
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
        if (g.cfg.video.empty() || !g_videoScene || !g_videoScene->IsOpen()) ChooseVideoAndApply();
        else { ApplyScene(2); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); }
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

static LRESULT CALLBACK MenuHostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (msg == WM_TIMER) {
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
        const int menuH = (job->kind == 0) ? 540 : 340;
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
        SetTimer(host, 1, 40, nullptr);
        const UINT flags = TPM_RETURNCMD | TPM_RIGHTBUTTON | (upward ? TPM_BOTTOMALIGN : TPM_TOPALIGN);
        cmd = (int)TrackPopupMenu(menu, flags, pt.x, pt.y, 0, host, nullptr);
        KillTimer(host, 1);
        PostMessageW(host, WM_NULL, 0, 0);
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
    else if (action == macbar::ACTION_TIDY)      RunRdiTool(L"--new");   // 桌面整理由 Rust Desktop Icons 接管：新建整理框
    else if (action == macbar::ACTION_TOGGLE_DOCK) g.icons.SetDockOn(!g.icons.DockOn());
    else if (action == macbar::ACTION_WALLPAPER)   ShowWallpaperMenu();
}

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
        wcscpy(nid.szTip, L"3A动态桌面");
        Shell_NotifyIconW(NIM_ADD, &nid);
        LogA("tray icon shown (notification area)");
    }
}

// 一键切换整套桌面风格：点击 Win / macOS 主选项即可，不用逐项开关
// 桌面图标与栅栏始终由 Rust Desktop Icons 管理，这里只切换 Dock / 顶部菜单栏 / 默认壁纸
static void ApplyDesktopPreset(bool mac)
{
    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();

    // 视频 / 图片壁纸是用户明确选的，切主模式时保留不覆盖
    const bool keepCustom = (g.sceneIndex == 2 && g_videoScene && g_videoScene->IsOpen()) ||
                            (g.sceneIndex == 3 && g_imageScene && g_imageScene->IsOpen()) ||
                            (g.sceneIndex == 8);

    if (mac) {
        // macOS：Dock + 顶部菜单栏 + 菜单栏通知区图标；默认「星云磁场」
        macbar::SetTrayIconsOn(true);
        macbar::SetVisible(true);
        g.icons.SetDockOn(true);
        if (!keepCustom) ApplyScene(1);
    } else {
        // Windows：保留任务栏、关掉 Dock 与顶部菜单栏；默认「海底世界」
        macbar::SetVisible(false);
        g.icons.SetDockOn(false);
        if (!keepCustom) ApplyScene(0);
    }
    g.cfg.scene = g.sceneIndex;
    SaveConfig(g.cfgPath, g.cfg);
    UpdateTrayTip();
    SyncTrayIconWithMacBar();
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
        return t.empty() ? std::wstring(L"在线美图") : (L"在线美图 · " + t);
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
    of.lpstrFilter = L"视频文件\0*.mp4;*.m4v;*.mov;*.wmv;*.avi;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.3gp\0所有文件\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of)) return;

    const std::wstring path(file);
    if (!g_videoScene->Open(path)) {
        std::wstring msg = L"无法播放这个视频：\n" + path + L"\n\n" + g_videoScene->Error() +
                           L"\n\n建议改用 MP4（H.264）或 WMV 格式的视频。";
        ShowMessageAsync(msg, L"视频壁纸", MB_ICONERROR);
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
    of.lpstrFilter = L"图片文件\0*.png;*.jpg;*.jpeg;*.bmp;*.gif;*.tif;*.tiff\0所有文件\0*.*\0";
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
namespace wpgal {

struct DynDef { int scene; const wchar_t* name; };
static const DynDef kDyn[] = {
    { 0, L"捕鱼达人" }, { 1, L"星云磁场" }, { 4, L"极光雪原" },
    { 5, L"樱色黄昏" }, { 6, L"赛博霓虹" }, { 7, L"萤火森林" },
};
static const int kDynCount = (int)(sizeof(kDyn) / sizeof(kDyn[0]));

enum { LC_DESKTOP = 0, LC_IMAGE, LC_VIDEO, LC_PICK_IMAGE, LC_PICK_VIDEO, LC_COUNT };

struct GLayout {
    float px, py, pw, ph;       // 面板
    float cx, cy, cw, ch;       // 卡片内容区
    float cardW, cardH, imgH, gap;
    int   rows, per;
};

static bool   s_open = false;
static int    s_tab = 0;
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
static std::map<int, ID3D11ShaderResourceView*> s_dynThumb;
static bool   s_dynThumbTried = false;

static void Finish(bool applied);

static bool InRect(float mx, float my, float x, float y, float w, float h)
{
    return mx >= x && mx <= x + w && my >= y && my <= y + h;
}

// ---------------------------------------------------------------- 布局
static GLayout CalcLayout(int W, int H)
{
    GLayout L = {};
    L.pw = (float)W - 120.0f;
    if (L.pw > 1180.0f) L.pw = 1180.0f;
    if (L.pw < 520.0f)  L.pw = (float)W - 24.0f;
    L.ph = (float)H - 96.0f;
    if (L.ph > 760.0f) L.ph = 760.0f;
    if (L.ph < 420.0f) L.ph = (float)H - 40.0f;
    if (L.pw < 100.0f) L.pw = 100.0f;
    if (L.ph < 100.0f) L.ph = 100.0f;
    L.px = ((float)W - L.pw) * 0.5f;
    L.py = ((float)H - L.ph) * 0.5f;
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

static const wchar_t* kTabNames[3] = { L"动态壁纸", L"在线壁纸", L"本地壁纸" };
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
    if (bw > 1040.0f) bw = 1040.0f;
    bh = 108.0f;
    bx = ((float)W - bw) * 0.5f;
    by = (float)H - bh - 42.0f;
}

static const float kMiniW = 84.0f, kMiniH = 47.25f, kMiniGap = 8.0f;

static void PreviewMiniRect(float bx, float by, float bw, float bh, int i, float& x, float& y)
{
    x = bx + bw - 24.0f - (6.0f * kMiniW + 5.0f * kMiniGap) + (float)i * (kMiniW + kMiniGap);
    y = by + (bh - kMiniH) * 0.5f;
}

// 预览条里的「返回列表」按钮
static void PreviewBackRect(float bx, float by, float& x, float& y)
{
    x = bx + 150.0f;
    y = by + 16.0f;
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
    return L.px + L.pw - 94.0f - 12.0f - kAutoBtnW >= L.px + 132.0f + 3.0f * (kTabW + 8.0f) + 10.0f;
}

// 动态壁纸页底部的「壁纸密度」调节条（− / 数值 / + / 复位）
static const float kDensBtnW = 32.0f, kDensBtnH = 26.0f, kDensResetW = 56.0f;
static float DensityBarY(const GLayout& L) { return L.py + L.ph - 60.0f; }
static void DensityMinusRect(const GLayout& L, float& x, float& y) { x = L.cx + 112.0f; y = DensityBarY(L); }
static void DensityPlusRect(const GLayout& L, float& x, float& y)  { x = L.cx + 188.0f; y = DensityBarY(L); }
static void DensityResetRect(const GLayout& L, float& x, float& y) { x = L.cx + 232.0f; y = DensityBarY(L); }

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

// 6 款内置动态壁纸的静态封面：把每个场景渲染一帧到后缓冲后读回缩小成 384x216 纹理（只做一次）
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
        in.time = 8.0f;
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
    s_open = false;
    s_preview = false;
    s_previewScene = -1;
    s_minimized = false;
    s_dlFile.clear();
    s_msg.clear();
    ReleaseTextCache();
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

static void LocalClick(int kind)
{
    switch (kind) {
    case LC_DESKTOP:
        ApplyScene(8);
        SaveConfig(g.cfgPath, g.cfg);
        UpdateTrayTip();
        Finish(true);
        break;
    case LC_IMAGE:
        if (g_imageScene && g_imageScene->IsOpen()) {
            ApplyScene(3);
            SaveConfig(g.cfgPath, g.cfg);
            UpdateTrayTip();
            Finish(true);
        } else if (!g.cfg.image.empty()) {
            const std::wstring p = Utf8ToWide(g.cfg.image);
            if (g_imageScene && g_imageScene->Open(g.renderer, p)) {
                ApplyScene(3);
                SaveConfig(g.cfgPath, g.cfg);
                UpdateTrayTip();
                Finish(true);
            } else {
                Finish(false);
                OfferKantuDownload(g.trayHost, p);
            }
        } else {
            Finish(false);
            ChooseImageAndApply();
        }
        break;
    case LC_VIDEO:
        if (g_videoScene && g_videoScene->IsOpen()) {
            ApplyScene(2);
            SaveConfig(g.cfgPath, g.cfg);
            UpdateTrayTip();
            Finish(true);
        } else if (!g.cfg.video.empty() && g_videoScene &&
                   g_videoScene->Open(Utf8ToWide(g.cfg.video))) {
            ApplyScene(2);
            SaveConfig(g.cfgPath, g.cfg);
            UpdateTrayTip();
            Finish(true);
        } else {
            Finish(false);
            ChooseVideoAndApply();
        }
        break;
    case LC_PICK_IMAGE:
        Finish(false);
        ChooseImageAndApply();
        break;
    case LC_PICK_VIDEO:
        Finish(false);
        ChooseVideoAndApply();
        break;
    default: break;
    }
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

static void DrawPreview(Renderer& r, int W, int H);

// ---------------------------------------------------------------- 公开接口
bool IsOpen() { return s_open; }

void Open()
{
    if (s_open) {
        // 已打开但处于最小化：再点一次入口（托盘/顶栏）就展开
        if (s_minimized) { s_minimized = false; LogA("wallgallery: restored from minimized"); }
        return;
    }
    if (!g.renderer.Ready()) return;
    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
    s_open = true;
    s_tab = 0;
    s_preview = false;
    s_previewScene = -1;
    s_minimized = false;
    s_savedScene = g.sceneIndex;
    s_savedCfg = g.cfg;
    s_onlinePage = 0;
    s_onlineTick = 0;
    s_dlFile.clear();
    s_msg.clear();
    EnsureDynamicThumbs();
    RefreshOnline();
    onlinephotos::GalleryPrefetch(false);
    LogA("wallgallery: open");
}

void Esc()
{
    if (!s_open) return;
    if (s_preview) { CancelPreview(); return; }
    Finish(false);
}

void UpdateFrame(float dt)
{
    (void)dt;
    if (!s_open) return;

    // 在线原图下载完成：无论当前停在哪个标签页都要处理（点「在线壁纸」卡片下载后切走也不会丢）
    if (!s_dlFile.empty()) {
        std::wstring done;
        if (onlinephotos::TakeGalleryDownloaded(done)) {
            s_dlFile.clear();
            if (ApplyOnlineFile(done)) { Finish(true); return; }
            SetMsg(L"下载完成，但图片无法显示");
        } else if (!onlinephotos::GalleryDownloading()) {
            const std::wstring full = JoinPath(onlinephotos::GalleryDir(), s_dlFile);
            if (GetFileAttributesW(full.c_str()) != INVALID_FILE_ATTRIBUTES && ApplyOnlineFile(full)) {
                s_dlFile.clear();
                Finish(true);
                return;
            }
            s_dlFile.clear();
            SetMsg(L"下载失败：请检查网络后重试");
        }
    }

    if (s_preview || s_minimized) return;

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

    if (s_preview) {
        float bx = 0, by = 0, bw = 0, bh = 0;
        PreviewBarRect(g.width, g.height, bx, by, bw, bh);
        if (InRect(mx, my, bx, by, bw, bh)) {
            float rx = 0, ry = 0;
            PreviewBackRect(bx, by, rx, ry);
            if (InRect(mx, my, rx, ry, 104.0f, 30.0f)) { CancelPreview(); return; }   // 返回列表
            for (int i = 0; i < kDynCount; ++i) {
                float x = 0, y = 0;
                PreviewMiniRect(bx, by, bw, bh, i, x, y);
                if (InRect(mx, my, x, y, kMiniW, kMiniH)) {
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
            s_msg.clear();
            LogA("wallgallery: restored from minimized");
        }
        return;                                    // 最小化时点桌面其他地方不关闭（不自动隐藏）
    }

    const GLayout L = CalcLayout(g.width, g.height);
    float clx = 0, cly = 0;
    CloseRect(L, clx, cly);
    if (InRect(mx, my, clx, cly, 34.0f, 34.0f)) { Finish(false); return; }

    float mnx = 0, mny = 0;
    MinimizeRect(L, mnx, mny);
    if (InRect(mx, my, mnx, mny, 34.0f, 34.0f)) {
        s_minimized = true;
        s_msg.clear();
        LogA("wallgallery: minimized");
        return;
    }

    // 标题栏「自动壁纸」开关（所有标签页都可用）
    if (AutoBtnFits(L)) {
        float abx = 0, aby = 0;
        AutoBtnRect(L, abx, aby);
        if (InRect(mx, my, abx, aby, kAutoBtnW, kAutoBtnH)) {
            ToggleAutoWallpaper();
            SetMsg(g.cfg.autoWallpaper ? L"自动壁纸已开启：每 30 秒换一张联网美图" : L"自动壁纸已关闭");
            return;
        }
    }

    for (int i = 0; i < 3; ++i) {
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

    // 点面板外（桌面空白处）不隐藏选择器：保持面板展开，也不把这次点击传给下面的图标/桌面
    if (mx < L.px || mx > L.px + L.pw || my < L.py || my > L.py + L.ph) return;

    const int hover = HitCard(L, mx, my);
    if (s_tab == 0) {
        // 壁纸密度调节条
        float mx1 = 0, my1 = 0, mx2 = 0, my2 = 0, rx = 0, ry = 0;
        DensityMinusRect(L, mx1, my1);
        DensityPlusRect(L, mx2, my2);
        DensityResetRect(L, rx, ry);
        if (InRect(mx, my, mx1, my1, kDensBtnW, kDensBtnH)) {
            if (g.cfg.density > 0.25f) SetDensity(g.cfg.density - 0.15f);
            SetMsg(L"壁纸密度 " + std::to_wstring((int)(g.cfg.density * 100.0f + 0.5f)) + L"%");
            return;
        }
        if (InRect(mx, my, mx2, my2, kDensBtnW, kDensBtnH)) {
            if (g.cfg.density < 2.5f) SetDensity(g.cfg.density + 0.15f);
            SetMsg(L"壁纸密度 " + std::to_wstring((int)(g.cfg.density * 100.0f + 0.5f)) + L"%");
            return;
        }
        if (InRect(mx, my, rx, ry, kDensResetW, kDensBtnH)) {
            SetDensity(1.0f);
            SetMsg(L"壁纸密度已复位 100%");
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
                SetMsg(L"正在从必应获取更多壁纸…");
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
                    else SetMsg(L"无法显示这张壁纸");
                } else if (s_dlFile.empty() && !onlinephotos::GalleryDownloading()) {
                    s_dlFile = item.file;
                    onlinephotos::RequestGalleryFull(item.file);
                    SetMsg(L"正在下载壁纸原图…");
                    LogA("wallgallery: full image download requested");
                }
            }
        }
        return;
    }

    if (hover >= 0 && hover < LC_COUNT) LocalClick(hover);
}

void Wheel(int delta)
{
    if (!s_open || s_preview || s_minimized || s_tab != 1 || delta == 0) return;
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
    if (HitCard(L, mx, my) >= 0) return true;
    for (int i = 0; i < 3; ++i) {
        float tx = 0, ty = 0;
        TabRect(L, i, tx, ty);
        if (InRect(mx, my, tx, ty, kTabW, kTabH)) return true;
    }
    float clx = 0, cly = 0;
    CloseRect(L, clx, cly);
    if (InRect(mx, my, clx, cly, 34.0f, 34.0f)) return true;
    float mnx = 0, mny = 0;
    MinimizeRect(L, mnx, mny);
    if (InRect(mx, my, mnx, mny, 34.0f, 34.0f)) return true;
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
    return false;
}

static void DrawChip(Renderer& r, int W, int H)
{
    const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;
    float cx = 0, cy = 0, cw = 0, ch = 0;
    ChipRect(W, H, cx, cy, cw, ch);
    const bool hotChip = InRect(mx, my, cx, cy, cw, ch);
    const bool hotClose = InRect(mx, my, cx + cw - 46.0f, cy + 12.0f, 32.0f, 32.0f);

    r.DrawShadow(cx, cy + 4.0f, cw, ch, 20.0f, 24.0f, 0.36f);
    r.DrawRoundRect(cx, cy, cw, ch, 28.0f,
                    0.10f, 0.11f, 0.16f, 0.93f,
                    0.05f, 0.06f, 0.10f, 0.95f,
                    1.0f, 1.0f, 1.0f, 1.0f, hotChip ? 0.44f : 0.24f);
    // 小徽标
    r.DrawRoundRect(cx + 16.0f, cy + 13.0f, 30.0f, 30.0f, 10.0f,
                    0.35f, 0.55f, 0.95f, 0.95f,
                    0.16f, 0.30f, 0.78f, 0.95f);
    TextCenterAt(r, L"壁", 15, cx + 31.0f, cy + 28.0f, 0.98f, true);
    TextAt(r, L"壁纸选择器", 16, cx + 58.0f, cy + 9.0f, 0.95f, true);
    TextAt(r, L"已最小化 · 点击展开", 12, cx + 58.0f, cy + 33.0f, 0.64f);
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

    r.DrawShadow(bx, by + 4.0f, bw, bh, 22.0f, 28.0f, 0.38f);
    r.DrawRoundRect(bx, by, bw, bh, 22.0f,
                    0.08f, 0.09f, 0.13f, 0.88f,
                    0.04f, 0.05f, 0.08f, 0.92f,
                    1.0f, 1.0f, 1.0f, 1.0f, 0.24f);

    Scene* sc = (s_previewScene >= 0 && s_previewScene < (int)g.scenes.size()) ? g.scenes[s_previewScene] : nullptr;
    const std::wstring name = sc ? sc->Name() : std::wstring();
    TextAt(r, name, 22, bx + 26.0f, by + 18.0f, 0.98f, true);
    TextAt(r, L"实时预览中 · 点击屏幕任意处应用 · 点小图换一款 · Esc 返回列表", 13, bx + 26.0f, by + 58.0f, 0.66f);

    // 返回列表按钮
    float rx = 0, ry = 0;
    PreviewBackRect(bx, by, rx, ry);
    const bool backHot = InRect(mx, my, rx, ry, 104.0f, 30.0f);
    r.DrawRoundRect(rx, ry, 104.0f, 30.0f, 15.0f,
                    1, 1, 1, backHot ? 0.22f : 0.11f,
                    1, 1, 1, backHot ? 0.22f : 0.11f,
                    1.0f, 1, 1, 1, backHot ? 0.48f : 0.22f);
    TextCenterAt(r, L"‹ 返回列表", 13, rx + 52.0f, ry + 15.0f, backHot ? 1.0f : 0.92f, true);

    for (int i = 0; i < kDynCount; ++i) {
        float x = 0, y = 0;
        PreviewMiniRect(bx, by, bw, bh, i, x, y);
        const bool hot = InRect(mx, my, x, y, kMiniW, kMiniH);
        const bool cur = (kDyn[i].scene == s_previewScene);
        auto it = s_dynThumb.find(kDyn[i].scene);
        if (it != s_dynThumb.end() && it->second)
            r.DrawTexture(it->second, x, y, kMiniW, kMiniH, cur ? 1.0f : (hot ? 0.92f : 0.66f));
        else
            r.DrawRoundRect(x, y, kMiniW, kMiniH, 6.0f, 0.22f, 0.25f, 0.35f, 0.95f, 0.11f, 0.13f, 0.19f, 0.95f);
        if (cur || hot)
            r.DrawRoundRect(x, y, kMiniW, kMiniH, 6.0f, 0, 0, 0, 0.0f, 0, 0, 0, 0.0f,
                            cur ? 2.5f : 1.5f,
                            cur ? 0.60f : 1.0f, cur ? 0.85f : 1.0f, 1.0f,
                            cur ? 1.0f : 0.55f);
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

    r.DrawRect(0.0f, 0.0f, (float)W, (float)H, 0.01f, 0.02f, 0.04f, 0.50f);

    r.DrawShadow(L.px, L.py + 4.0f, L.pw, L.ph, 20.0f, 34.0f, 0.38f);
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

    // 标题
    TextAt(r, L"壁纸", 22, L.px + 28.0f, L.py + 17.0f, 0.98f, true);

    // 标签页
    for (int i = 0; i < 3; ++i) {
        float tx = 0, ty = 0;
        TabRect(L, i, tx, ty);
        const bool cur = (s_tab == i);
        const bool hot = InRect(mx, my, tx, ty, kTabW, kTabH);
        const float ba = cur ? 0.18f : (hot ? 0.10f : 0.0f);
        if (ba > 0.0f)
            r.DrawRoundRect(tx, ty, kTabW, kTabH, 17.0f, 1, 1, 1, ba, 1, 1, 1, ba,
                            cur ? 1.0f : 0.0f, 1, 1, 1, cur ? 0.22f : 0.0f);
        TextCenterAt(r, kTabNames[i], 15, tx + kTabW * 0.5f, ty + kTabH * 0.5f,
                     cur ? 0.98f : (hot ? 0.85f : 0.60f), cur);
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

    // 标题栏「自动壁纸」开关（最小化按钮左边；开启时绿色高亮 + 状态点）
    if (AutoBtnFits(L)) {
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
        const std::wstring label = autoOn ? L"自动壁纸：已开启" : L"自动壁纸：已关闭";
        if (TextLayer* t = GetText(r, label, 14, autoOn))
            r.DrawText(*t, abx + 34.0f, aby + (kAutoBtnH - (float)t->h) * 0.5f,
                       aHot ? 1.0f : (autoOn ? 0.98f : 0.76f));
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
            const std::wstring nm = sc ? std::wstring(sc->Name()) : std::wstring(kDyn[i].name);
            DrawCard(r, L, x, y, srv, nm, kDyn[i].name, cur ? L"使用中" : L"", hover == i, cur);
            if (hover == i) {
                // 悬停：只高亮 + 出现「▶ 预览」按钮，不会自动把面板藏掉
                float pbx = 0, pby = 0, pbw = 0, pbh = 0;
                PreviewBtnRect(L, i, pbx, pby, pbw, pbh);
                const bool pbHot = InRect(mx, my, pbx, pby, pbw, pbh);
                r.DrawRoundRect(pbx, pby, pbw, pbh, 13.0f,
                                0.04f, 0.05f, 0.08f, pbHot ? 0.92f : 0.74f,
                                0.04f, 0.05f, 0.08f, pbHot ? 0.92f : 0.74f,
                                1.0f, 1, 1, 1, pbHot ? 0.60f : 0.26f);
                TextCenterAt(r, L"▶ 预览", 13, pbx + pbw * 0.5f, pby + pbh * 0.5f, 0.98f, true);
            }
        }

        // 壁纸密度调节条（放在动态壁纸页底部）
        {
            const float barY = DensityBarY(L);
            TextAt(r, L"壁纸密度", 13, L.cx, barY + 6.0f, 0.66f);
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
            DrawPillBtn(r, rx, ry, kDensResetW, kDensBtnH, L"复位", 13, rHot, true);
        }
    } else if (s_tab == 1) {
        const int pages = OnlinePages(L);
        if (s_onlinePage >= pages) s_onlinePage = pages - 1;
        if (s_onlinePage < 0) s_onlinePage = 0;
        if (s_online.empty()) {
            const std::wstring t = onlinephotos::GalleryFetching()
                ? L"正在从必应获取在线壁纸…"
                : L"暂未获取到在线壁纸，点击底部「刷新在线列表」重试";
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
                const std::wstring ph = e.thumb ? L"加载中…" : (onlinephotos::GalleryFetching() ? L"加载中…" : L"暂无缩略图");
                std::wstring badge;
                if (!s_dlFile.empty() && s_dlFile == e.file) badge = L"下载中…";
                else if (e.cached) badge = L"已下载";
                else badge = L"可下载";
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
        DrawPillBtn(r, L.cx + 166.0f, btnY, 118.0f, 30.0f, L"刷新在线列表", 14, hRef, true);

        std::wstring status;
        if (onlinephotos::GalleryFetching()) {
            int readyThumb = 0;
            for (const auto& e : s_online) if (e.thumb) ++readyThumb;
            if (s_online.empty()) status = L"正在从必应获取在线壁纸…";
            else status = L"正在下载缩略图…（" + std::to_wstring(readyThumb) + L"/" + std::to_wstring(s_online.size()) + L"）";
        } else if (s_online.empty()) {
            status = onlinephotos::GalleryFailed() ? L"在线壁纸获取失败，请检查网络后点「刷新在线列表」"
                                                   : L"正在准备在线壁纸…";
        } else {
            status = L"必应每日壁纸 · 共 " + std::to_wstring(s_online.size()) + L" 张 · 点击卡片下载并设为壁纸";
        }
        TextAt(r, status, 13, L.cx + 296.0f, btnY + 7.0f, 0.62f);
    } else {
        // 本地壁纸 / 图片 / 视频 / 自动壁纸
        const bool imgOpen = g_imageScene && g_imageScene->IsOpen();
        const bool onlineCur = imgOpen && onlinephotos::IsOnlinePath(g_imageScene->File());
        std::wstring imgPath;
        if (imgOpen && !onlineCur) imgPath = g_imageScene->File();
        else if (!g.cfg.image.empty()) imgPath = Utf8ToWide(g.cfg.image);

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
                title = L"本机壁纸"; ph = L"本机壁纸";
                cur = (g.sceneIndex == 8);
                if (cur) badge = L"使用中";
                break;
            }
            case LC_IMAGE:
                srv = imgPath.empty() ? nullptr : FileTex(imgPath);
                title = L"图片壁纸"; ph = L"图片";
                cur = (g.sceneIndex == 3 && !onlineCur);
                if (cur) badge = L"使用中";
                else if (g.cfg.image.empty() && !imgOpen) badge = L"未选择";
                break;
            case LC_VIDEO:
                title = L"视频壁纸"; ph = L"视频";
                cur = (g.sceneIndex == 2);
                if (cur) badge = L"使用中";
                else if (g.cfg.video.empty()) badge = L"未选择";
                break;
            case LC_PICK_IMAGE:
                title = L"选择本地图片…"; ph = L"+";
                break;
            case LC_PICK_VIDEO:
                title = L"选择本地视频…"; ph = L"+";
                break;
            default: break;
            }
            DrawCard(r, L, x, y, srv, title, ph, badge, hover == i, cur);
        }
    }

    // 底部提示 / 状态消息
    const float hintY = L.py + L.ph - 28.0f;
    if (!s_msg.empty() && GetTickCount() < s_msgUntil) {
        TextCenter(r, s_msg, 14, L.px + L.pw * 0.5f, hintY, 0.92f);
    } else if (s_tab == 0) {
        if (hover >= 0 && hover < kDynCount)
            TextAt(r, L"点击卡片设为壁纸 · 点卡片左上角「▶ 预览」实时看动画 · 不会自动隐藏 · Esc 关闭", 13, L.cx, hintY, 0.66f);
        else
            TextAt(r, L"点击卡片设为壁纸 · 悬停卡片可点「▶ 预览」实时看动画 · 点右上角「—」最小化", 13, L.cx, hintY, 0.55f);
    } else if (s_tab == 2) {
        TextAt(r, L"点击卡片直接切换 · 右上角可开关自动壁纸（每 30 秒换一张联网美图） · 选择本地文件会弹出系统文件选择框", 13, L.cx, hintY, 0.55f);
    }
}

} // namespace wpgal

static HWND FindDesktopListView();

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

// 旧版桌面右键「新建 3A 桌面格子」注册表项：统一清理（桌面整理菜单改由 Rust Desktop Icons 提供）
static void RemoveDesktopNewFenceVerb()
{
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\Background\\shell\\3ANewFence");
    RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\DesktopBackground\\shell\\3ANewFence");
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
    case WM_APP + 83:          // 自动升级：后台检测到新版本 → 桌面上浮出更新提示
        {
            UpdateToastMsg* m = (UpdateToastMsg*)lp;
            if (m) { ShowUpdateToast(m->title, m->skipKey); delete m; }
        }
        return 0;
    case WM_APP + 81:          // 兼容旧的 --new-fence：转发给 Rust Desktop Icons 新建整理框
        RunRdiTool(L"--new");
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_OCEAN:        ApplyScene(0); UpdateTrayTip(); break;
        case IDM_WP_OCEAN:     ApplyScene(0); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_NEBULA:    ApplyScene(1); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_AURORA:    ApplyScene(4); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_SAKURA:    ApplyScene(5); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_CYBER:     ApplyScene(6); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_FOREST:    ApplyScene(7); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_DESKTOP:   ApplyScene(8); SaveConfig(g.cfgPath, g.cfg); UpdateTrayTip(); break;
        case IDM_WP_AUTO:      ToggleAutoWallpaper(); break;
        case IDM_WP_GALLERY:   wpgal::Open(); break;
        case IDM_TRANSFER:     OpenTransferPanel(); break;
        case IDM_DENS_UP:      SetDensity(g.cfg.density + 0.15f); break;
        case IDM_DENS_DOWN:    SetDensity(g.cfg.density - 0.15f); break;
        case IDM_DENS_RESET:   SetDensity(1.0f); break;
        case IDM_PAUSE:        g.paused = !g.paused; break;
        // ---- Rust Desktop Icons 引擎入口 ----
        case IDM_RDI_NEW:      RunRdiTool(L"--new"); break;
        case IDM_RDI_PORTAL:   RunRdiTool(L"--portal"); break;
        case IDM_RDI_OPEN:     RunRdiTool(L""); break;
        case IDM_MODE_WIN:     ApplyDesktopPreset(false); break;
        case IDM_MODE_MAC:     ApplyDesktopPreset(true); break;
        case IDM_DOCK:         g.icons.SetDockOn(!g.icons.DockOn()); break;
        case IDM_DOCK_RESET:   g.icons.ResetDock(); break;
        case IDM_LAUNCHPAD:    if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
                               else                         g.icons.OpenLaunchpad();
                               break;
        case IDM_MACBAR:       macbar::SetVisible(!macbar::Visible());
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
        case IDM_WP_VIDEO:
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
        case IDM_PICK_VIDEO:   ChooseVideoAndApply(); break;
        case IDM_WP_IMAGE:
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
        case IDM_PICK_IMAGE:   ChooseImageAndApply(); break;
        case IDM_AUTOSTART:    SetAutoStart(!IsAutoStartEnabled()); break;
        case IDM_HELP:         ShowHelpBox(); break;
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
    wcscpy(nid.szTip, L"3A动态桌面");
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

// 光标是否真的落在壁纸/桌面上（被其它窗口挡住时不响应，避免误触发图标）
static bool CursorOverWallpaper(App& a)
{
    POINT p = {};
    GetCursorPos(&p);
    HWND h = WindowFromPoint(p);
    if (!h) return true;
    HWND root = GetAncestor(h, GA_ROOT);
    if (!root) root = h;
    if (root == a.hwnd) return true;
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

// Chrome 层（独立透明合成层）只在「桌面分层」模式才需要：那是唯一会在它上面画启动台整屏面板、
// 并靠窗口区域接管栅栏标题/搜索框点击的模式。自绘覆盖层模式全部由壁纸窗口自己画、自己收消息，
// Chrome 层必须隐藏（它是一张 1920x1080 的顶层窗口，显示着就会参与命中测试，把任务栏点击吃掉）。
static void SyncChromeLayer()
{
    if (!chrome::Hwnd()) return;
    // Dock / 桌面搜索框 / 启动台 / 壁纸选择器都画在 Chrome 层：真实桌面图标之下、其他应用之上，必须常显
    const bool want = true;
    if (chrome::Visible() == want) return;
    chrome::SetVisible(want);
    if (want) MarkNotFullscreenApp(chrome::Hwnd());
    LogA("chrome layer: shown (desktop shell ui)");
}

// 每帧刷新 Chrome 层热区：落在这些矩形里的点击归我们，其余原样穿透给真桌面。
static void UpdateChromeHotRects()
{
    if (!chrome::Hwnd()) return;
    chrome::ClearHotRects();
    auto add = [](const RECT& r) {
        if (r.right > r.left && r.bottom > r.top) chrome::SetHotRect(r, true);
    };
    // Dock 栏（含上方放大感应区）
    if (g.icons.DockOn()) {
        RECT d = {};
        g.icons.DockRect(d);
        add(d);
    }
    // 桌面搜索框胶囊
    if (g.icons.SearchBoxOn() && !g.icons.LaunchpadOpen()) {
        RECT sb = {};
        if (g.icons.SearchBoxRect(sb)) add(sb);
    }
    // 启动台 / 壁纸选择器面板：整屏独占；最小化成浮条时只拦浮条
    if (g.icons.LaunchpadOpen() || wpgal::IsPanelActive()) {
        RECT full = { 0, 0, g.width, g.height };
        add(full);
    } else if (wpgal::IsMinimized()) {
        float cx = 0, cy = 0, cw = 0, ch = 0;
        if (wpgal::ChipBounds(cx, cy, cw, ch)) {
            RECT chip = { (LONG)cx, (LONG)cy, (LONG)(cx + cw), (LONG)(cy + ch) };
            add(chip);
        }
    }
    // 落成窗口区域：热区之外不参与命中测试，点击/拖动/框选/右键都真正到达 explorer 的真桌面
    chrome::CommitHotRects();

    // 光标落在热区上时，把它当成「在壁纸上」：Chrome 层热区是我们唯一能拿到的桌面壳交互面
    if (chrome::Visible() && chrome::HitTest(g.mousePos.x, g.mousePos.y))
        g.overWallpaper = true;
}

// Chrome 层每帧要画的东西：Dock / 桌面搜索框 / 启动台 / 壁纸选择器（都在真实桌面图标之上）
static void ChromeLayerDraw(Renderer& r, int w, int h)
{
    if (g.icons.LaunchpadOpen()) {
        // 真图标在这层下面，先用近乎不透明的暗底压住，再叠启动台面板
        r.DrawRect(0.0f, 0.0f, (float)w, (float)h, 0.03f, 0.04f, 0.06f, 0.92f);
        g.icons.DrawLaunchpad(r, w, h);
        return;
    }
    if (g.icons.DockOn() || g.icons.SearchBoxOn()) {
        g.icons.RefreshRunningApps(r.Device());   // 每 2 秒枚举一次运行中的软件（内部节流）
        g.icons.DrawDock(r, w, h);
        if (g.icons.SearchBoxOn()) g.icons.DrawSearchBox(r, w, h);
    }
    // 壁纸选择器（整屏弹层 / 最小化浮条）
    if (wpgal::IsOpen()) wpgal::Draw(r, w, h);
}

// 退出（正常退出 / atexit / 崩溃过滤）时把 explorer 的真实桌面图标列表恢复显示：
// 真实图标现在由 explorer + Rust Desktop Icons 管理，本程序任何时候都不隐藏它；
// 这里无条件还原，避免历史版本残留的隐藏状态让桌面「没有图标」。
static bool g_realLvHiddenByUs = false;
static void RestoreRealDesktopIconList()
{
    if (HWND lv = FindDesktopListView()) {
        if (!IsWindowVisible(lv)) ShowWindow(lv, SW_SHOW);
    }
    g_realLvHiddenByUs = false;
}

static LONG WINAPI CrashRestoreDesktopIconsFilter(EXCEPTION_POINTERS*)
{
    RestoreRealDesktopIconList();
    return EXCEPTION_CONTINUE_SEARCH;
}

static void GuardRealDesktopIconList()
{
    static DWORD last = 0;
    const DWORD now = GetTickCount();
    if (last && now - last < 700) return;
    last = now;
    HWND lv = FindDesktopListView();
    if (!lv) return;
    if (!IsWindowVisible(lv)) {
        ShowWindow(lv, SW_SHOW);
        g_realLvHiddenByUs = false;
        LogA("desktop: real icon list restored (visible)");
    }
}


static void UpdateMouse()
{
    POINT p = {};
    GetCursorPos(&p);
    POINT origin = { 0, 0 };
    ClientToScreen(g.hwnd, &origin);
    g.mousePos.x = p.x - origin.x;
    g.mousePos.y = p.y - origin.y;
    g.mouseInside = g.mousePos.x >= 0 && g.mousePos.y >= 0 &&
                    g.mousePos.x < g.width && g.mousePos.y < g.height;
    g.overWallpaper = CursorOverWallpaper(g);
}

static bool OtherAppForeground();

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
    // F8：Launchpad
    if (KeyPressed(VK_F8)) {
        if (g.icons.LaunchpadOpen()) g.icons.CloseLaunchpad();
        else                         g.icons.OpenLaunchpad();
    }
    if (KeyPressed(VK_F3)) SetDensity(g.cfg.density - 0.15f);
    if (KeyPressed(VK_F4)) SetDensity(g.cfg.density + 0.15f);
    if (KeyPressed(VK_SPACE)) g.paused = !g.paused;
    if (g_peek && KeyPressed(VK_ESCAPE)) TogglePeek(false);
    if (KeyPressed(VK_F9)) g.running = false;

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
    if (!wcscmp(cls, L"DWFileSearchWnd")) return false;   // 搜索窗已打开，交给它正常输入
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"DesktopPetCat")) return true;
    return false;
}

static bool DesktopTypeToSearch(const KBDLLHOOKSTRUCT* k)
{
    BYTE ks[256] = {};
    GetKeyboardState(ks);
    wchar_t buf[8] = {};
    const int n = ToUnicodeEx(k->vkCode, k->scanCode, ks, buf, 8, 0x4, GetKeyboardLayout(0));
    std::wstring init;
    for (int i = 0; i < n && i < 8; ++i)
        if (buf[i] >= 0x20 && buf[i] != 0x7F) init.push_back(buf[i]);
    if (init.empty()) return false;
    dwsearch::OpenWindow(g.inst, init.c_str());
    return true;
}

static LRESULT CALLBACK LaunchpadKeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && !g.icons.LaunchpadOpen() && g.icons.SearchBoxOn() &&
        (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
        if (!ctrl && !alt && DesktopTypingTarget() && DesktopTypeToSearch(k)) return 1;
    }
    if (code == HC_ACTION && g.icons.LaunchpadOpen()) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            if (ctrl && k->vkCode == 'V') { LaunchpadPasteClipboard(); return 1; }
            if (ctrl) return CallNextHookEx(nullptr, code, wp, lp);
            if (k->vkCode == VK_BACK)   { g.icons.LaunchpadBackspace(); return 1; }
            if (k->vkCode == VK_RETURN) { g.icons.LaunchpadSubmit(); return 1; }
            if (k->vkCode == VK_ESCAPE || k->vkCode == VK_F8)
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
static volatile LONG g_hookClicks = 0;
static volatile LONG g_hookClickX = 0, g_hookClickY = 0;
static volatile LONG g_hookDownTick = 0;   // 钩子收到按下时的系统 tick（ms->time），用于双击判定与统计
static volatile LONG64 g_hookDownQpcUs = 0; // 钩子收到按下时的 QPC（微秒），用于亚毫秒延迟统计
// 左键按住 / 拖动状态（只观察，给“拖真图标到框上高亮”和“拖动期间暂停归属同步”用）
static volatile LONG g_lbDown = 0;             // 左键按下中
static volatile LONG g_lbDrag = 0;             // 按下后移动超过阈值 → 视为拖拽中
static volatile LONG g_lbDownX = 0, g_lbDownY = 0;   // 按下点（屏幕坐标）
static volatile LONG g_lbCurX = 0, g_lbCurY = 0;     // 当前光标（屏幕坐标）
static volatile LONG g_dropCtrl = 0, g_dropShift = 0;   // 松手瞬间是否按着 Ctrl / Shift（决定复制还是移动）
static HHOOK g_wheelHook = nullptr;
static LRESULT CALLBACK WheelHookProc(int code, WPARAM wp, LPARAM lp);

// 输入唤醒：低级钩子收到离散输入时 SetEvent，主循环在等待帧预算/空闲时立刻醒来处理，
// 不再睡满一个帧周期（原来空闲 30fps 下点击最多要等 33ms 才被轮询到）。
static HANDLE g_uiWakeEv = nullptr;
static volatile LONG g_loopIdle = 0;      // 主循环处于空闲等待（此时鼠标移动也唤醒它切到交互帧率）
static inline void WakeUi() { if (g_uiWakeEv) SetEvent(g_uiWakeEv); }

static LRESULT CALLBACK WakeKeyProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        const KBDLLHOOKSTRUCT* k = (const KBDLLHOOKSTRUCT*)lp;
        // F2/F3/F4/F8/F9 等桌面热键随时唤醒；空闲时任何按键也唤醒（PollKeys 只看这一小撮键）
        if (k->vkCode == VK_F2 || k->vkCode == VK_F3 || k->vkCode == VK_F4 ||
            k->vkCode == VK_F8 || k->vkCode == VK_F9 || g_loopIdle) {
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
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (wakeKeyHook) UnhookWindowsHookEx(wakeKeyHook);
    if (g_wheelHook) { UnhookWindowsHookEx(g_wheelHook); g_wheelHook = nullptr; }
    return 0;
}

static LRESULT CALLBACK WheelHookProc(int code, WPARAM wp, LPARAM lp)
{
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;
        if (wp == WM_MOUSEWHEEL) {
            InterlockedExchangeAdd(&g_wheelAccum, GET_WHEEL_DELTA_WPARAM(ms->mouseData));
            InterlockedIncrement(&g_wkOther);
            WakeUi();
        } else if (wp == WM_LBUTTONDOWN || wp == WM_LBUTTONDBLCLK) {
            // 低帧率下轮询可能漏掉快速点击：用低级钩子记下点击坐标
            InterlockedExchange(&g_hookClickX, ms->pt.x);
            InterlockedExchange(&g_hookClickY, ms->pt.y);
            InterlockedExchange(&g_hookDownTick, (LONG)ms->time);
            InterlockedExchange64(&g_hookDownQpcUs, (LONG64)(PerfNowMs() * 1000.0));
            InterlockedIncrement(&g_hookClicks);
            InterlockedExchange(&g_lbDown, 1);
            InterlockedExchange(&g_lbDrag, 0);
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
            InterlockedIncrement(&g_wkOther);
            WakeUi();
        } else if (wp == WM_LBUTTONUP) {
            InterlockedExchange(&g_lbCurX, ms->pt.x);
            InterlockedExchange(&g_lbCurY, ms->pt.y);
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
    const int fps = std::min(165, std::max(15, g.cfg.fps));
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
    GuardRealDesktopIconList();
    SyncChromeLayer();
    UpdateChromeHotRects();

    // 兼容旧的 --new-fence 启动参数：转给 Rust Desktop Icons 新建整理框
    if (g.newFenceAtStart && g.time > 1.0f) {
        g.newFenceAtStart = false;
        RunRdiTool(L"--new");
    }
    {
        const LONG wd = InterlockedExchange(&g_wheelAccum, 0);
        if (wpgal::IsPanelActive() && wd != 0) wpgal::Wheel((int)wd);
    }

    HandleHotkeys();
    SyncLaunchpadHook();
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

    // 增量补图标位图：每帧最多 ~8ms，Dock / Launchpad 图标逐步浮现，期间壁纸动画 / 菜单栏都不卡。
    if (g.icons.Pending()) g.icons.TextureStep(g.renderer.Device(), 8);


    // 光标反馈：搜索框缩放 / 拖拽，Dock 悬浮手型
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
            if (wpgal::HandAt(hx, hy)) SetCursor(curHand);
        }
        else if (wpgal::IsChipAt(hx, hy)) SetCursor(curHand);
        else if (g.icons.SearchBoxResizeActive()) applyResizeCursor(g.icons.SearchBoxResizeMode());
        else if (g.icons.DockDragActive() || g.icons.SearchBoxDragActive()) SetCursor(curMove);
        else if (g.overWallpaper && !g.icons.LaunchpadOpen() && g.icons.SearchBoxOn()) {
            int rmode = 0;
            if (g.icons.SearchBoxResizeHitTest(hx, hy, &rmode)) applyResizeCursor(rmode);
            else if (g.icons.SearchBoxHitTest(hx, hy)) SetCursor(curHand);
            else if (g.icons.DockOn() && g.icons.DockArea(hx, hy)) SetCursor(curHand);
        }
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
        POINT origin = { 0, 0 };
        ClientToScreen(g.hwnd, &origin);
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
    }

    // ---- 壁纸选择器：展开时独占输入；最小化成浮条后只拦浮条上的点击，桌面照常交互
    if (wpgal::IsOpen()) wpgal::UpdateFrame(dt);
    const bool wpPanel = wpgal::IsPanelActive();
    bool wpChipClick = false;
    if (wpgal::IsMinimized() && g.mouseClicked &&
        wpgal::IsChipAt((float)g.mousePos.x, (float)g.mousePos.y)) {
        wpgal::Click((float)g.mousePos.x, (float)g.mousePos.y);
        wpChipClick = true;
    }
    if (wpPanel) {
        if (g.mouseClicked) wpgal::Click((float)g.mousePos.x, (float)g.mousePos.y);
        g.dockSlot = -1;
    } else if (wpChipClick) {
        // 点浮条（展开/关闭）这一下不能同时落到下面的 Dock 上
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
        g.dockSlot = -1;
    } else {
        // ---- Dock 栏 / 桌面搜索框交互（画在 Chrome 层，按光标位置命中）
        const float mx = (float)g.mousePos.x, my = (float)g.mousePos.y;
        const bool useHookPress = g.mouseClicked && g.hookPressValid;
        const float px = useHookPress ? (float)g.hookPress.x : mx;
        const float py = useHookPress ? (float)g.hookPress.y : my;
        if (g.mouseClicked) {
            g.pressPos = useHookPress ? g.hookPress : g.mousePos;
            g.hookPressValid = false;
            if (g.icons.DockOn() && g.icons.DockArea(px, py)) {
                // Dock：点图标启动；按住图标可左右拖动排序、往上拖出即从 Dock 移除
                const int slot = g.icons.DockSlotHit(px, py);
                if (slot == -2)      g.icons.OpenLaunchpad();
                else if (slot == -5) OpenTransferPanel();
                else if (slot >= 0) { g.dockSlot = slot; g.icons.BeginDockDrag(slot, px, py); }
                else if (slot == -3) {                      // 运行中的软件：前置/最小化
                    const int d = g.icons.DockHitTest(px, py);
                    if (d <= -100) g.icons.ActivateRunning(-100 - d);
                } else if (slot == -4) {                    // 回收站
                    const int d = g.icons.DockHitTest(px, py);
                    if (d >= 0) g.icons.Launch(d);
                }
            } else if (g.overWallpaper && g.icons.SearchBoxOn() &&
                       (g.icons.SearchBoxHitTest(px, py) ||
                        g.icons.SearchBoxResizeHitTest(px, py, nullptr))) {
                int rmode = 0;
                if (g.icons.SearchBoxResizeHitTest(px, py, &rmode))
                    g.icons.BeginSearchBoxResize(px, py, rmode);   // 拖边缘 / 角落改大小
                else
                    g.icons.BeginSearchBoxDrag(px, py);            // 按住可拖动位置；轻点松手才打开搜索窗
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
                    if (item >= 0)          g.icons.Launch(item);        // 桌面上的项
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
                if (moved < 5) dwsearch::OpenWindow(g.inst, nullptr);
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

    // 壁纸选择器面板展开时右键落在面板外：关闭面板（其余右键交给真桌面 / Rust Desktop Icons）
    if (g.overWallpaper && !g.icons.LaunchpadOpen() && wpgal::IsPanelActive() &&
        !wpgal::IsChipAt((float)g.mousePos.x, (float)g.mousePos.y)) {
        const bool rmb = (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        if (rmb && !g.rmbPrev) wpgal::CloseIfOutside((float)g.mousePos.x, (float)g.mousePos.y);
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
        g_perfIconsMs = 0.0;
        g_pfDraws.add((double)g.renderer.DrawCalls());
        g.renderer.ResetDrawCalls();
        g.renderer.Present();
        double tRender3 = PerfNowMs();
        g_perfPresentMs = tRender3 - tRender1;
        if (g_clickDownMs > 0.0 && g_perfClickDetectMs >= 0.0)
            g_perfClickFullMs = PerfNowMs() - g_clickDownMs;

        // Chrome 层：壁纸已经上屏，再把「桌面之上」的 Dock / 搜索框 / 启动台 / 壁纸选择器合成上去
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
    g_lastSceneRenderMs = PerfNowMs();
    g_sceneDtAccum = 0.0f;
    g.renderer.Present();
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
        if (wp == 2) dwsearch::OpenWindow(g.inst, nullptr);
        else if (wp == 3) TogglePeek(!g_peek);
        return 0;
    case WM_DROPFILES:
        // 真实桌面图标与整理交互由 explorer / Rust Desktop Icons 接管，本窗口不参与拖放
        DragFinish((HDROP)wp);
        return 0;

    case WM_APP + 77:          // 第二实例 / 桌面右键「打开 3A 桌面整理」：弹出主菜单
        ShowTrayMenu(false);
        return 0;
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
    static const int kPolled[] = {
        VK_ESCAPE, VK_F3, VK_F4, VK_F8, VK_F9, VK_SPACE,
        VK_SHIFT, VK_LSHIFT, VK_RSHIFT, VK_CONTROL, VK_LCONTROL, VK_RCONTROL
    };
    for (int vk : kPolled) {
        if (GetAsyncKeyState(vk) & 0x8000) g.keyNow[vk] = 0x80;
    }
    for (int i = 0; i < kPaletteCount && i < 10; ++i) {
        const int vk = '1' + i;
        if (GetAsyncKeyState(vk) & 0x8000) g.keyNow[vk] = 0x80;
    }
    g.mouseDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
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
    if (DesktopBehind()) {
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

// ---------------------------------------------------------------- 桌面列表视图只读探针
// 跨进程 LVM_GETITEMPOSITION / LVM_GETITEMTEXTW 读桌面 SysListView32 的真实图标坐标。
// 之前 IFolderView2::GetItemPosition 读回来的坐标与屏幕不符，先用这条路只读验证。
static HWND FindDesktopListView()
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
    if (!defview) return nullptr;
    return FindWindowExW(defview, nullptr, L"SysListView32", nullptr);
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
    DragAcceptFiles(h, TRUE);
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

static void RecoverWindow()
{
    LogA("recover window");
    if (!CreateWallpaperWindow()) { g.running = false; return; }
    if (!g.renderer.RecreateSwapChain(g.hwnd, g.width, g.height)) { g.running = false; return; }
    for (Scene* s : g.scenes) s->Resize(g.renderer, g.width, g.height);
    EnterOverlay();          // 内含 PlaceAboveProgman → 重新挂进新的背景 WorkerW（会重发 0x052C 拆层）
    chrome::ReapplyZOrder(); // Chrome 层重新贴到新的图标宿主下面
    SyncTrayIconWithMacBar();// explorer 重启后通知区图标要重新加回
}


int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int)
{
    { std::wstring lp = JoinPath(ExeDir(), L"wallpaper_log.txt"); _wremove(lp.c_str()); }
    LogA("boot");
    g.inst = inst;
    g.shotBar = (wcsstr(GetCommandLineW(), L"--shot-bar") != nullptr);
    g.shotLp  = (wcsstr(GetCommandLineW(), L"--shot-lp") != nullptr) ||
                (wcsstr(GetCommandLineW(), L"--shot-desk") != nullptr);
    g.shotDesk = (wcsstr(GetCommandLineW(), L"--shot-desk") != nullptr);
    g.newFenceAtStart = (wcsstr(GetCommandLineW(), L"--new-fence") != nullptr);
    SetProcessDPIAware();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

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
            PostMessageW(existing, g.newFenceAtStart ? (WM_APP + 81) : (WM_APP + 77), 0, 0);
            return 0;
        }
        MessageBoxW(nullptr, L"3A动态桌面已经在运行（右下角托盘图标或右上角白色小鱼图标）。",
                    kAppTitle, MB_ICONINFORMATION | MB_OK | MB_TOPMOST | MB_SETFOREGROUND);
        return 0;
    }

    RepairTxtShellNew();
    g.cfgPath = UserCfgFile(L"wallpaper.ini");
    LoadConfig(g.cfgPath, g.cfg);
    // 清理旧版桌面右键「新建 3A 桌面格子」注册表项（桌面整理菜单改由 Rust Desktop Icons 提供）
    RemoveDesktopNewFenceVerb();

    // 退出/异常退出时兜底：把被覆盖层隐藏的 explorer 真实桌面图标列表恢复显示
    std::atexit(RestoreRealDesktopIconList);
    SetUnhandledExceptionFilter(CrashRestoreDesktopIconsFilter);

    // 开机启动项已开启时顺便刷新为当前 exe 路径；桌面右键菜单同样每次刷新
    if (IsAutoStartEnabled()) SetAutoStart(true);
    RegisterShellContextMenu();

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
        MessageBoxW(nullptr, L"Direct3D 11 初始化失败，无法运行。", kAppTitle, MB_ICONERROR | MB_TOPMOST | MB_SETFOREGROUND);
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
        if (chrome::TestBadge()) chrome::SetVisible(true);
        if (wcsstr(GetCommandLineW(), L"--launchpad")) g.icons.OpenLaunchpad();   // 调试：开机即开启动台
    } else {
        LogA("chrome layer FAILED");
    }

    // ---- 壁纸注册表（下标：0 海底世界 / 1 星云磁场 / 2 视频壁纸 / 3 图片壁纸
    //                   4 极光雪原 / 5 樱色黄昏 / 6 赛博霓虹 / 7 萤火森林）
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
            videoOk = g_videoScene->Open(Utf8ToWide(g.cfg.video));
            LogA(videoOk ? "video wallpaper ok" : "video wallpaper open FAILED");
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
        if (g.cfg.scene < 0 || g.cfg.scene >= (int)g.scenes.size()) g.cfg.scene = 0;
        if (g.cfg.autoWallpaper) onlinephotos::Prefetch();
    }

    // 先按配置的场景立刻渲染一帧纯壁纸并上屏，避免图标/菜单栏初始化拖慢首屏。
    g.sceneIndex = g.cfg.scene;
    EnterOverlay();
    PresentFirstWallpaperFrame();
    LogA("first wallpaper frame");

    // 桌面图标枚举（供 Dock / Launchpad 使用）：只枚举+建文字，图标位图交给主循环每帧增量提取
    if (g.icons.RefreshBegin(g.renderer.Device(), g.width, g.height)) {
        char buf[128];
        sprintf(buf, "icons begin n=%d apps=%d", g.icons.Count(), g.icons.AppCount());
        LogA(buf);
    } else {
        LogA("icons empty");
    }


    ApplyScene(g.cfg.scene);
    LogA("scene applied");
    InitTray(inst);
    LogA("tray ok");
    StartRdiOrganizer();     // 桌面整理引擎 Rust Desktop Icons：随主程序启动（已运行则只附着）
    if (!g_uiWakeEv) g_uiWakeEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    { HANDLE mh = CreateThread(nullptr, 0, MouseHookThread, nullptr, 0, nullptr); if (mh) CloseHandle(mh); }
    macbar::Init(inst, OnMacBarClick);
    if (g.shotBar) macbar::SetVisible(true);
    SyncTrayIconWithMacBar();        // 菜单栏可见时收起右下角托盘图标（macOS 只在右上角显示）
    LogA("macbar ok");
    dwsearch::EnsureIndex();                                 // 开机就在后台把索引备好（有缓存则秒开）
    // 内置桌面宠物：随主程序一起启动；在「桌面宠物 ▸ 退出桌面宠物」关掉后，下次启动不再自动带出
    if (pet::Enabled()) LogA(pet::Start() ? "pet ok" : "pet start FAILED");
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
                    g_realLvHiddenByUs = false;
                }
            }
        }
        if (!g.hwnd) { RecoverWindow(); if (!g.running) break; }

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
        if (WallpaperHidden()) {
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
        const bool uiBusy = g.dockSlot >= 0 || g.icons.DockDragActive() || g.icons.SearchBoxDragActive() ||
                            g.icons.SearchBoxResizeActive() || g.icons.LaunchpadOpen() || wpgal::IsOpen() ||
                            wpgal::IsMinimized() || g.icons.Pending() || g.mouseDown || g_lbDown != 0 || g.time < 4.0f;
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
                const int sfps = std::min(165, std::max(15, g.cfg.fps));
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
            const int baseFps = std::min(165, std::max(15, g.cfg.fps));
            int targetFps;
            if (uiActive) {
                // 交互反馈对齐显示器刷新率；前台是别的应用且壁纸是动态渲染时，避免抢 GPU 降到场景帧率
                targetFps = (otherFgSlow && sceneAnimated)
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
    pet::Stop();
    StopRdiOrganizer();               // 关闭由本程序拉起的桌面整理引擎（Rust Desktop Icons）
    ShutdownTray();
    macbar::Shutdown();
    chrome::Shutdown();
    for (Scene* s : g.scenes) delete s;
    g.scenes.clear();
    g.renderer.Shutdown();
    if (g.hwnd) DestroyWindow(g.hwnd);
    RestoreRealDesktopIconList();     // 退出时把 explorer 真实桌面图标列表还回去（无条件，避免残留隐藏）
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    UnregisterClassW(kClassName, inst);
    return 0;
}
