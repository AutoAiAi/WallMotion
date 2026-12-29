// overlay.cpp —— Chrome 层窗口
#include "overlay.h"
#include "renderer.h"
#include "textlayer.h"

#include <windowsx.h>
#include <cstdio>
#include <string>

#ifndef WS_EX_NOREDIRECTIONBITMAP
#define WS_EX_NOREDIRECTIONBITMAP 0x00200000L
#endif

namespace chrome {

static const wchar_t* kCls = L"WallMotionChrome";
static HWND      g_wnd   = nullptr;
static HINSTANCE g_inst  = nullptr;
static Renderer* g_r     = nullptr;
static bool      g_on    = false;
static DrawHook  g_hook  = nullptr;
static DropHook  g_dropHook = nullptr;
static bool      g_accept = false;    // 是否已开启 WS_EX_ACCEPTFILES（文件拖放落点）
static bool      g_test  = false;
static bool      g_topmost = false;
static bool      g_popup = false;     // 弹窗打开：放到普通窗口层最前（不置顶，点别的窗口会被盖住）
static int       g_w = 0, g_h = 0;
static RECT      g_pend[96] = {};     // 本帧喂进来的热区（CommitHotRects 前）
static int       g_pendN = 0;
static RECT      g_pendExcl[32] = {}; // 本帧热区里要挖掉的洞（小组件/便签/网址导航窗口）
static int       g_pendExclN = 0;
static RECT      g_hot[96] = {};      // 已生效的热区（= 窗口区域）
static int       g_hotN = 0;
static RECT      g_hotExcl[32] = {};
static int       g_hotExclN = 0;
static bool      g_regionReady = false;   // 是否已经给窗口设过区域（没设过时系统按整个窗口矩形参与命中）
static TextLayer g_label;

// 承载桌面图标的顶层窗口（内含 SHELLDLL_DefView）
static HWND IconHost()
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

// 弹窗需要“出现在当前前台窗口前面”，但本程序平时没有前台激活权：
// 普通 SetWindowPos(HWND_TOP) 会被系统的前台锁挡住（实测抬不过正在播放的短剧窗口）。
// 先短暂置顶再立刻取消置顶：既能把窗口真正提到普通窗口最前，又不会长期保持置顶。
static void RaisePopupToFront()
{
    if (!g_wnd) return;
    const UINT show = g_on ? SWP_SHOWWINDOW : 0;
    SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | show);
    SetWindowPos(g_wnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

static void ApplyZOrder()
{
    if (!g_wnd) return;
    if (g_topmost) {
        SetWindowPos(g_wnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | (g_on ? SWP_SHOWWINDOW : 0));
        return;
    }
    if (g_popup) { RaisePopupToFront(); return; }
    HWND after = IconHost();
    if (!after) after = HWND_BOTTOM;
    // 只有逻辑上可见（SetVisible(true)）才真的显示；隐藏态下重新排 z 序不要顺手把窗口显出来
    SetWindowPos(g_wnd, after, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | (g_on ? SWP_SHOWWINDOW : 0));
}

static LRESULT CALLBACK ChromeProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        // 只有热区归我们，其余原样穿透给下面的真桌面 / 应用窗口
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        return HitTest(x, y) ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_DROPFILES:
        // 资源管理器把文件拖到桌面（关闭壁纸后整屏由本层接管）：转交主程序按桌面拖放逻辑处理
        if (g_dropHook) g_dropHook(h, (HDROP)wp);
        else DragFinish((HDROP)wp);
        return 0;
    case WM_DESTROY:
        g_wnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

bool Init(HINSTANCE inst, Renderer* r, int screenW, int screenH)
{
    if (g_wnd) return true;
    g_inst = inst;
    g_r    = r;
    g_w    = screenW;
    g_h    = screenH;

    WNDCLASSEXW wc = {};
    wc.cbSize        = sizeof(wc);
    wc.style         = 0;
    wc.lpfnWndProc   = ChromeProc;
    wc.hInstance     = inst;
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kCls;
    RegisterClassExW(&wc);

    // WS_EX_NOREDIRECTIONBITMAP：窗口自身没有重定向表面，画面完全由 DComp 视觉提供，
    // 这是透明叠加层的标准做法（否则会先被系统画一块不透明的底）。
    HWND h = CreateWindowExW(
        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_NOREDIRECTIONBITMAP,
        kCls, L"WallMotionChrome", WS_POPUP,
        0, 0, screenW, screenH, nullptr, nullptr, inst, nullptr);
    if (!h) return false;
    g_wnd = h;
    // 与壁纸窗口一致：允许接收来自资源管理器（低完整性进程）的 WM_DROPFILES / 跨进程数据
    ChangeWindowMessageFilterEx(h, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(h, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, nullptr);
    WallDropTargetRegister(h, false);

    if (!r || !r->AttachOverlay(h, screenW, screenH)) {
        DestroyWindow(h);
        g_wnd = nullptr;
        return false;
    }
    // 初始状态：窗口隐藏 + 窗口区域为空。
    // Chrome 层只在「桌面分层」模式需要，由 main.cpp 的 SyncChromeLayer 按需显示；
    // 以前这里直接显示（SWP_SHOWWINDOW），而自绘覆盖层模式没有任何热区、也从不设窗口区域，
    // 结果一张 1920x1080 的无区域顶层窗口常驻参与命中测试，把任务栏点击吃掉。
    {
        HRGN empty = CreateRectRgn(0, 0, 0, 0);
        SetWindowRgn(h, empty, TRUE);
    }
    g_hotN = 0;
    g_regionReady = true;
    g_on = false;
    return true;
}

void Shutdown()
{
    g_label.Release();
    if (g_r) g_r->ReleaseOverlay();
    if (g_wnd) { DestroyWindow(g_wnd); g_wnd = nullptr; }
    UnregisterClassW(kCls, g_inst);
}

void Resize(int screenW, int screenH)
{
    if (!g_wnd || screenW <= 0 || screenH <= 0) return;
    if (screenW == g_w && screenH == g_h) return;
    g_w = screenW;
    g_h = screenH;
    SetWindowPos(g_wnd, nullptr, 0, 0, screenW, screenH,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOMOVE);
    // 交换链尺寸必须跟着走，否则合成层会缩在左上角
    if (g_r) g_r->AttachOverlay(g_wnd, screenW, screenH);
}

void SetVisible(bool on)
{
    if (!g_wnd) return;
    if (!on) SetDropAccept(false);          // 隐藏态不接收文件拖放
    g_on = on;
    ShowWindow(g_wnd, on ? SW_SHOWNOACTIVATE : SW_HIDE);
    if (on) ApplyZOrder();
}

bool Visible() { return g_on && g_wnd != nullptr; }
HWND Hwnd() { return g_wnd; }
void ReapplyZOrder() { ApplyZOrder(); }
// 打开弹窗时把 Chrome 层抬到普通窗口层最前（不是置顶：点了别的窗口，那个窗口会正常盖到它上面）
void SetFloating(bool on)
{
    if (on) {
        g_popup = true;
        if (g_wnd && g_on) RaisePopupToFront();
        return;
    }
    if (!g_popup) return;
    g_popup = false;
    ApplyZOrder();
}

void SetHotRect(const RECT& r, bool on)
{
    if (!on) return;
    if (g_pendN < 96) g_pend[g_pendN++] = r;
}

void SetHotExcludeRect(const RECT& r)
{
    if (r.right <= r.left || r.bottom <= r.top) return;
    if (g_pendExclN < 32) g_pendExcl[g_pendExclN++] = r;
}

void ClearHotRects()
{
    g_pendN = 0;
    g_pendExclN = 0;
}

// 把本帧热区落成真正的点击范围：窗口区域 = 热区并集。
// 为什么不用 WM_NCHITTEST 返回 HTTRANSPARENT：文档写明它只会把消息交给「同一线程」里下层窗口，
// 跨进程的 explorer 桌面图标（SysListView32）根本不穿透 —— 实测开着本程序时桌面图标完全点不中、
// 拖不动、选不中。改成窗口区域后，区域外窗口不参与命中测试，点击/拖动/框选直接落到真桌面；
// 区域内（框标题、缩放角、搜索框、启动台）才由 Chrome 层接管，不再穿透到 explorer。
void CommitHotRects()
{
    // 第一次提交必须落一次区域（哪怕空热区）：没设过区域时系统把整张窗口当命中范围
    bool same = g_regionReady && (g_pendN == g_hotN) && (g_pendExclN == g_hotExclN);
    for (int i = 0; same && i < g_pendN; ++i)
        if (!EqualRect(&g_pend[i], &g_hot[i])) same = false;
    for (int i = 0; same && i < g_pendExclN; ++i)
        if (!EqualRect(&g_pendExcl[i], &g_hotExcl[i])) same = false;
    if (same) return;
    g_regionReady = true;
    g_hotN = g_pendN;
    for (int i = 0; i < g_hotN; ++i) g_hot[i] = g_pend[i];
    g_hotExclN = g_pendExclN;
    for (int i = 0; i < g_hotExclN; ++i) g_hotExcl[i] = g_pendExcl[i];
    if (!g_wnd) return;
    // 空并集 → 空区域（整个窗口不接收任何鼠标）；成功后系统接管 HRGN，不用 Delete
    HRGN total = CreateRectRgn(0, 0, 0, 0);
    for (int i = 0; i < g_hotN; ++i) {
        HRGN one = CreateRectRgnIndirect(&g_hot[i]);
        CombineRgn(total, total, one, RGN_OR);
        DeleteObject(one);
    }
    for (int i = 0; i < g_hotExclN; ++i) {
        HRGN hole = CreateRectRgnIndirect(&g_hotExcl[i]);
        CombineRgn(total, total, hole, RGN_DIFF);
        DeleteObject(hole);
    }
    SetWindowRgn(g_wnd, total, TRUE);
}

bool HitTest(int x, int y)
{
    bool inHot = false;
    for (int i = 0; i < g_hotN; ++i) {
        if (x >= g_hot[i].left && x < g_hot[i].right &&
            y >= g_hot[i].top  && y < g_hot[i].bottom) { inHot = true; break; }
    }
    if (!inHot) return false;
    for (int i = 0; i < g_hotExclN; ++i) {
        if (x >= g_hotExcl[i].left && x < g_hotExcl[i].right &&
            y >= g_hotExcl[i].top  && y < g_hotExcl[i].bottom) return false;
    }
    return true;
}

void SetTestBadge(bool on) { g_test = on; g_topmost = on; }
bool TestBadge() { return g_test; }
void SetDrawHook(DrawHook h) { g_hook = h; }
void SetDropHook(DropHook h) { g_dropHook = h; }
void SetDropAccept(bool on)
{
    if (!g_wnd || g_accept == on) return;
    g_accept = on;
    WallDropTargetSetAccept(g_wnd, on);
}

void Draw(Renderer& r, int screenW, int screenH, float time)
{
    if (!Visible() || !r.OverlayReady()) return;

    r.BeginOverlay();

    if (g_test) {        // 自检角标：半透明圆角胶囊 + 文字，用来确认"透明合成"真的生效
        const float w = 300.0f, hgt = 44.0f;
        const float x = (screenW - w) * 0.5f;
        const float y = (float)screenH - 160.0f;
        const float pulse = 0.72f + 0.12f * (float)((time * 0.7) - (int)(time * 0.7));

        r.DrawShadow(x, y, w, hgt, hgt * 0.5f, 18.0f, 0.45f);
        r.DrawRoundRect(x, y, w, hgt, hgt * 0.5f,
                        0.10f, 0.11f, 0.16f, pulse,
                        0.16f, 0.18f, 0.26f, pulse * 0.92f,
                        1.0f, 1.0f, 1.0f, 0.10f);

        if (!g_label.srv)
            g_label.Build(r.Device(), L"Chrome 层透明合成 OK", 15, 280, 0,
                          0.96f, 0.97f, 1.0f, false, false);
        if (g_label.srv)
            r.DrawText(g_label, x + (w - (float)g_label.w) * 0.5f,
                       y + (hgt - (float)g_label.h) * 0.5f, 1.0f);
    }

    if (g_hook) g_hook(r, screenW, screenH);

    r.EndOverlay();
}

} // namespace chrome

