// navbrowser.cpp —— 网址导航内嵌浏览器：用系统自带 Edge WebView2 在面板内直接打开网页
// 顶部工具栏：返回导航 / 后退 / 前进 / 刷新 / 下载 / 默认浏览器打开 / 地址 / 最小化 / 最大化·还原
#include <windows.h>
#include <windowsx.h>
#include "config.h"
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <string>
#include <vector>
#include "WebView2.h"
#include "navbrowser.h"

namespace navbrowser {
namespace {

HWND g_h = nullptr;          // 浏览器视图宿主窗口（覆盖在网址导航面板之上）
HWND g_owner = nullptr;      // 网址导航主窗口
ICoreWebView2Controller* g_ctrl = nullptr;
ICoreWebView2* g_web = nullptr;
ICoreWebView2Environment* g_env = nullptr;
bool g_docked = true;
bool g_maximized = false;
RECT g_normalRect = {0, 0, 0, 0};   // 未最大化时的窗口矩形（跟随网址导航面板）
std::wstring g_url;
std::wstring g_display;
std::vector<std::wstring> g_downloads;   // 已完成的下载文件（最新在后）
int g_hot = 0;               // 0无 1后退 2前进 3刷新 4返回导航 5最小化 6最大化/还原 8下载 9默认浏览器打开
bool g_tracking = false;
HFONT g_uiFont = nullptr;
HFONT g_iconFont = nullptr;
HFONT g_badgeFont = nullptr;
HMODULE g_loader = nullptr;
void (*g_maxCb)(bool) = nullptr;   // 最大化状态变化回调（交给网址导航写配置）

const wchar_t* kClass = L"WmNavBrowser";
const int kBar = 46;

void EnsureFonts() {
    if (!g_uiFont) g_uiFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    if (!g_iconFont) g_iconFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe MDL2 Assets");
    if (!g_badgeFont) g_badgeFont = CreateFontW(-11, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
}

// 把宿主窗口放到 owner 的正上方（仍在最底层，不盖住普通窗口）/ 未固定时置顶
void PlaceRelative() {
    if (!g_h) return;
    if (!g_docked) {
        SetWindowPos(g_h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    if (!g_owner) return;
    HWND above = GetWindow(g_owner, GW_HWNDPREV);
    if (above == g_h) above = GetWindow(g_h, GW_HWNDPREV);
    if (!above) above = HWND_TOP;
    SetWindowPos(g_h, above, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void ResizeWebView() {
    if (!g_ctrl || !g_h) return;
    RECT rc = {};
    GetClientRect(g_h, &rc);
    RECT b = {0, kBar, rc.right, rc.bottom};
    if (b.bottom < b.top) b.bottom = b.top;
    g_ctrl->put_Bounds(b);
}

void ApplyMaximized(bool max) {
    if (!g_h) return;
    const bool changed = (g_maximized != max);
    g_maximized = max;
    RECT r;
    if (max) {
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &r, 0);
    } else {
        r = g_normalRect;
    }
    SetWindowPos(g_h, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
    InvalidateRect(g_h, nullptr, FALSE);
    if (changed && g_maxCb) g_maxCb(max);
}

void FailOpen() {
    std::wstring url = g_url;
    HWND owner = g_owner;
    Close();
    if (!url.empty()) ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if (owner) PostMessageW(owner, kMsgClosed, 1, 0);
}

// ---------------------------------------------------------------- WebView2 COM 回调
struct EnvHandler : ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Environment* env) override;
};

struct CtrlHandler : ICoreWebView2CreateCoreWebView2ControllerCompletedHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT hr, ICoreWebView2Controller* controller) override;
};

struct NavCompletedHandler : ICoreWebView2NavigationCompletedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NavigationCompletedEventHandler) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs*) override {
        if (g_h) {
            RECT r = {0, 0, 4096, kBar};
            InvalidateRect(g_h, &r, FALSE);
        }
        return S_OK;
    }
};

struct SourceChangedHandler : ICoreWebView2SourceChangedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2SourceChangedEventHandler) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2SourceChangedEventArgs*) override {
        if (g_web) {
            LPWSTR s = nullptr;
            if (SUCCEEDED(g_web->get_Source(&s)) && s) {
                g_display = s;
                g_url = s;
                CoTaskMemFree(s);
            }
        }
        if (g_h) {
            RECT r = {0, 0, 4096, kBar};
            InvalidateRect(g_h, &r, FALSE);
        }
        return S_OK;
    }
};

struct NewWindowHandler : ICoreWebView2NewWindowRequestedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NewWindowRequestedEventHandler) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) override {
        // 页内 target=_blank 等新窗口请求：直接在当前内嵌视图内打开
        if (args) {
            LPWSTR uri = nullptr;
            if (SUCCEEDED(args->get_Uri(&uri)) && uri) {
                args->put_Handled(TRUE);
                if (g_web) g_web->Navigate(uri);
                CoTaskMemFree(uri);
            }
        }
        return S_OK;
    }
};

void AddDownloadPath(const std::wstring& path) {
    if (path.empty()) return;
    for (const auto& p : g_downloads) {
        if (_wcsicmp(p.c_str(), path.c_str()) == 0) return;
    }
    g_downloads.push_back(path);
    if (g_h) {
        RECT r = {0, 0, 4096, kBar};
        InvalidateRect(g_h, &r, FALSE);
    }
}

// 下载开始：保留 WebView2 默认保存到系统“下载”目录，接管默认界面并监听完成状态
struct DownloadStartingHandler : ICoreWebView2DownloadStartingEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2DownloadStartingEventHandler) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2* sender, ICoreWebView2DownloadStartingEventArgs* args) override;
};

struct DownloadStateHandler : ICoreWebView2StateChangedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2StateChangedEventHandler) { *ppv = this; AddRef(); return S_OK; }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2DownloadOperation* op, IUnknown*) override {
        if (!op) return S_OK;
        COREWEBVIEW2_DOWNLOAD_STATE st = COREWEBVIEW2_DOWNLOAD_STATE_IN_PROGRESS;
        if (SUCCEEDED(op->get_State(&st)) && st == COREWEBVIEW2_DOWNLOAD_STATE_COMPLETED) {
            LPWSTR path = nullptr;
            if (SUCCEEDED(op->get_ResultFilePath(&path)) && path) {
                AddDownloadPath(path);
                CoTaskMemFree(path);
            }
        }
        return S_OK;
    }
};

HRESULT STDMETHODCALLTYPE DownloadStartingHandler::Invoke(ICoreWebView2*, ICoreWebView2DownloadStartingEventArgs* args) {
    if (!args) return S_OK;
    ICoreWebView2DownloadOperation* op = nullptr;
    if (SUCCEEDED(args->get_DownloadOperation(&op)) && op) {
        EventRegistrationToken tok = {};
        auto* sh = new DownloadStateHandler();
        op->add_StateChanged(sh, &tok);
        sh->Release();
        op->Release();
    }
    args->put_Handled(TRUE);
    return S_OK;
}

void OpenDownloadsFolder() {
    wchar_t user[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, 0, user))) {
        std::wstring dl = std::wstring(user) + L"\\Downloads";
        ShellExecuteW(nullptr, L"open", dl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void OpenDownloadsFolderOrFile() {
    if (!g_downloads.empty()) {
        std::wstring last = g_downloads.back();
        std::wstring arg = L"/select,\"" + last + L"\"";
        if ((intptr_t)ShellExecuteW(nullptr, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL) > 32) return;
    }
    OpenDownloadsFolder();
}

void ShowDownloadsMenu() {
    if (g_downloads.empty()) { OpenDownloadsFolder(); return; }
    HMENU menu = CreatePopupMenu();
    if (!menu) { OpenDownloadsFolderOrFile(); return; }
    const int kMaxItems = 12;
    int shown = 0;
    for (int i = (int)g_downloads.size() - 1; i >= 0 && shown < kMaxItems; --i, ++shown) {
        std::wstring p = g_downloads[i];
        size_t slash = p.find_last_of(L"\\/");
        std::wstring name = (slash == std::wstring::npos) ? p : p.substr(slash + 1);
        if (name.size() > 48) name = name.substr(0, 45) + L"...";
        AppendMenuW(menu, MF_STRING, (UINT_PTR)(shown + 1), name.c_str());
    }
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, 1000, Tr(L"打开下载文件夹", L"Open Downloads Folder"));
    POINT pt;
    GetCursorPos(&pt);
    if (g_h) SetForegroundWindow(g_h);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y + 4, 0, g_h, nullptr);
    DestroyMenu(menu);
    if (cmd == 1000) {
        OpenDownloadsFolder();
    } else if (cmd > 0) {
        int idx = (int)g_downloads.size() - cmd;
        if (idx >= 0 && idx < (int)g_downloads.size()) {
            ShellExecuteW(nullptr, L"open", g_downloads[idx].c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
    }
}

void OpenInDefaultBrowser() {
    std::wstring url = g_url;
    if (g_web) {
        LPWSTR s = nullptr;
        if (SUCCEEDED(g_web->get_Source(&s)) && s) {
            url = s;
            CoTaskMemFree(s);
        }
    }
    if (!url.empty()) ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

HRESULT STDMETHODCALLTYPE CtrlHandler::Invoke(HRESULT hr, ICoreWebView2Controller* controller) {
    if (FAILED(hr) || !controller) { FailOpen(); return S_OK; }
    controller->AddRef();
    g_ctrl = controller;
    if (FAILED(g_ctrl->get_CoreWebView2(&g_web)) || !g_web) { FailOpen(); return S_OK; }
    ICoreWebView2Settings* st = nullptr;
    if (SUCCEEDED(g_web->get_Settings(&st)) && st) {
        st->put_IsStatusBarEnabled(FALSE);
        st->put_AreDevToolsEnabled(FALSE);
        st->put_IsZoomControlEnabled(TRUE);
        st->Release();
    }
    EventRegistrationToken tok = {};
    {
        auto* h1 = new NavCompletedHandler();
        g_web->add_NavigationCompleted(h1, &tok);
        h1->Release();
        auto* h2 = new SourceChangedHandler();
        g_web->add_SourceChanged(h2, &tok);
        h2->Release();
        auto* h3 = new NewWindowHandler();
        g_web->add_NewWindowRequested(h3, &tok);
        h3->Release();
        ICoreWebView2_4* web4 = nullptr;
        if (SUCCEEDED(g_web->QueryInterface(IID_ICoreWebView2_4, (void**)&web4)) && web4) {
            auto* h4 = new DownloadStartingHandler();
            web4->add_DownloadStarting(h4, &tok);
            h4->Release();
            web4->Release();
        }
    }
    RECT rc = {};
    if (g_h) GetClientRect(g_h, &rc);
    RECT b = {0, kBar, rc.right, rc.bottom};
    g_ctrl->put_Bounds(b);
    g_ctrl->put_IsVisible(TRUE);
    if (!g_url.empty()) g_web->Navigate(g_url.c_str());
    return S_OK;
}

HRESULT STDMETHODCALLTYPE EnvHandler::Invoke(HRESULT hr, ICoreWebView2Environment* env) {
    if (FAILED(hr) || !env) { FailOpen(); return S_OK; }
    env->AddRef();
    if (g_env) g_env->Release();
    g_env = env;
    hr = env->CreateCoreWebView2Controller(g_h, new CtrlHandler());
    if (FAILED(hr)) FailOpen();
    return S_OK;
}

// ---------------------------------------------------------------- 工具栏绘制
// 计算工具栏里“下载 / 默认浏览器打开”按钮与地址区的位置（窄窗口用紧凑图标）
struct BarLayout {
    bool compact = false;
    RECT dl = {};
    RECT ext = {};
    int addrL = 0;
    int addrR = 0;
};

BarLayout GetBarLayout(int w) {
    BarLayout L;
    L.compact = (w < 720);
    if (L.compact) {
        L.dl = {244, 8, 276, 38};
        L.ext = {280, 8, 312, 38};
        L.addrL = 320;
    } else {
        L.dl = {244, 8, 316, 38};
        L.ext = {322, 8, 454, 38};
        L.addrL = 464;
    }
    L.addrR = w - 134;
    return L;
}

void DrawToolbar(HDC dc, int w) {
    EnsureFonts();
    RECT area = {0, 0, w, kBar};
    HBRUSH bg = CreateSolidBrush(RGB(250, 251, 253));
    FillRect(dc, &area, bg);
    DeleteObject(bg);
    RECT ln = {0, kBar - 1, w, kBar};
    HBRUSH lb = CreateSolidBrush(RGB(222, 228, 238));
    FillRect(dc, &ln, lb);
    DeleteObject(lb);
    SetBkMode(dc, TRANSPARENT);

    // 返回导航按钮
    RECT pill = {10, 8, 118, 38};
    HBRUSH pb = CreateSolidBrush(g_hot == 4 ? RGB(228, 236, 252) : RGB(240, 243, 249));
    HPEN pp = CreatePen(PS_SOLID, 1, g_hot == 4 ? RGB(120, 150, 226) : RGB(210, 217, 230));
    HGDIOBJ ob = SelectObject(dc, pb), op = SelectObject(dc, pp);
    RoundRect(dc, pill.left, pill.top, pill.right, pill.bottom, 14, 14);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pb); DeleteObject(pp);
    SetTextColor(dc, RGB(44, 86, 190));
    HGDIOBJ of = SelectObject(dc, g_iconFont);
    RECT ra = {20, 8, 38, 38};
    DrawTextW(dc, L"\xE72B", -1, &ra, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
    SelectObject(dc, g_uiFont);
    RECT rt = {40, 8, 116, 38};
    DrawTextW(dc, L"返回导航", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);

    // 后退 / 前进 / 刷新
    struct Btn { int center; int hot; const wchar_t* glyph; };
    Btn btns[3] = {{152, 1, L"\xE72B"}, {188, 2, L"\xE72A"}, {224, 3, L"\xE72C"}};
    for (const Btn& b : btns) {
        RECT r = {b.center - 16, 8, b.center + 16, 38};
        if (g_hot == b.hot) {
            HBRUSH hb = CreateSolidBrush(RGB(232, 238, 249));
            RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
            DeleteObject(hb);
        }
        SetTextColor(dc, g_hot == b.hot ? RGB(44, 86, 190) : RGB(84, 96, 120));
        HGDIOBJ oi = SelectObject(dc, g_iconFont);
        DrawTextW(dc, b.glyph, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oi);
    }

    BarLayout L = GetBarLayout(w);
    auto DrawPillBg = [&](const RECT& r, int hot) {
        bool on = (g_hot == hot);
        HBRUSH b = CreateSolidBrush(on ? RGB(232, 238, 249) : RGB(240, 243, 249));
        HPEN p = CreatePen(PS_SOLID, 1, on ? RGB(120, 150, 226) : RGB(214, 221, 234));
        HGDIOBJ obb = SelectObject(dc, b), opp = SelectObject(dc, p);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, 12, 12);
        SelectObject(dc, obb); SelectObject(dc, opp);
        DeleteObject(b); DeleteObject(p);
    };

    // 下载按钮（显示已下载数量，点击列出下载文件）
    DrawPillBg(L.dl, 8);
    {
        RECT ri = {L.dl.left + 6, 8, L.dl.left + 28, 38};
        if (L.compact) ri = L.dl;
        SetTextColor(dc, g_hot == 8 ? RGB(44, 86, 190) : RGB(74, 88, 114));
        HGDIOBJ oi = SelectObject(dc, g_iconFont);
        DrawTextW(dc, L"\xE896", -1, &ri, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oi);
        if (!L.compact) {
            RECT rtxt = {L.dl.left + 28, 8, L.dl.right - 4, 38};
            SetTextColor(dc, g_hot == 8 ? RGB(44, 86, 190) : RGB(66, 80, 106));
            HGDIOBJ ou = SelectObject(dc, g_uiFont);
            DrawTextW(dc, L"下载", -1, &rtxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, ou);
        }
        if (!g_downloads.empty()) {
            int n = (int)g_downloads.size();
            wchar_t num[16] = {};
            if (n > 99) wcscpy_s(num, L"99+");
            else swprintf_s(num, L"%d", n);
            int cx = L.dl.right - 8, cy = L.dl.top + 7, rr = 7;
            HBRUSH bd = CreateSolidBrush(RGB(48, 122, 248));
            HPEN pn = CreatePen(PS_SOLID, 1, RGB(48, 122, 248));
            HGDIOBJ ob2 = SelectObject(dc, bd), op2 = SelectObject(dc, pn);
            Ellipse(dc, cx - rr, cy - rr, cx + rr + 1, cy + rr + 1);
            SelectObject(dc, ob2); SelectObject(dc, op2);
            DeleteObject(bd); DeleteObject(pn);
            RECT rn = {cx - rr, cy - rr, cx + rr + 1, cy + rr + 1};
            SetTextColor(dc, RGB(255, 255, 255));
            HGDIOBJ on = SelectObject(dc, g_badgeFont);
            DrawTextW(dc, num, -1, &rn, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
            SelectObject(dc, on);
        }
    }

    // 用默认浏览器打开按钮
    DrawPillBg(L.ext, 9);
    {
        RECT ri = {L.ext.left + 6, 8, L.ext.left + 26, 38};
        if (L.compact) ri = L.ext;
        SetTextColor(dc, g_hot == 9 ? RGB(44, 86, 190) : RGB(74, 88, 114));
        HGDIOBJ oi = SelectObject(dc, g_iconFont);
        DrawTextW(dc, L"\xE8A7", -1, &ri, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oi);
        if (!L.compact) {
            RECT rtxt = {L.ext.left + 25, 8, L.ext.right - 4, 38};
            SetTextColor(dc, g_hot == 9 ? RGB(44, 86, 190) : RGB(66, 80, 106));
            HGDIOBJ ou = SelectObject(dc, g_uiFont);
            DrawTextW(dc, L"默认浏览器打开", -1, &rtxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, ou);
        }
    }

    // 地址/标题文本
    if (L.addrR - L.addrL > 30) {
        RECT ta = {L.addrL, 8, L.addrR, 38};
        SetTextColor(dc, RGB(110, 122, 146));
        HGDIOBJ ou = SelectObject(dc, g_uiFont);
        DrawTextW(dc, g_display.c_str(), -1, &ta, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        SelectObject(dc, ou);
    }

    // 最小化 / 最大化（还原）/ 关闭
    struct WinBtn { int l; int hot; const wchar_t* glyph; };
    WinBtn wb[3];
    wb[0].l = w - 126; wb[0].hot = 5; wb[0].glyph = L"\xE921";
    wb[1].l = w - 86; wb[1].hot = 6; wb[1].glyph = g_maximized ? L"\xE923" : L"\xE922";
    wb[2].l = w - 46; wb[2].hot = 7; wb[2].glyph = L"\xE8BB";
    for (const WinBtn& b : wb) {
        RECT r = {b.l, 8, b.l + 32, 38};
        bool isClose = (b.hot == 7);
        if (g_hot == b.hot) {
            HBRUSH hb = CreateSolidBrush(isClose ? RGB(252, 228, 230) : RGB(232, 238, 249));
            RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
            DeleteObject(hb);
        }
        SetTextColor(dc, g_hot == b.hot ? (isClose ? RGB(214, 54, 64) : RGB(44, 86, 190)) : RGB(84, 96, 120));
        HGDIOBJ oi = SelectObject(dc, g_iconFont);
        DrawTextW(dc, b.glyph, -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oi);
    }
}

int BtnAt(int x, int y, int w) {
    if (y < 0 || y >= kBar) return 0;
    if (x >= 10 && x < 118 && y >= 8 && y < 38) return 4;
    if (x >= 136 && x < 168) return 1;
    if (x >= 172 && x < 204) return 2;
    if (x >= 208 && x < 240) return 3;
    BarLayout L = GetBarLayout(w);
    if (x >= L.dl.left && x < L.dl.right && y >= 8 && y < 38) return 8;
    if (x >= L.ext.left && x < L.ext.right && y >= 8 && y < 38) return 9;
    if (x >= w - 126 && x < w - 94) return 5;
    if (x >= w - 86 && x < w - 54) return 6;
    if (x >= w - 46 && x < w - 14) return 7;
    return 0;
}

LRESULT CALLBACK BrowserWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_SIZE:
        ResizeWebView();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc = {};
        GetClientRect(h, &rc);
        // 只绘制顶部工具栏（其余区域被 WebView2 子窗口覆盖）
        int save = SaveDC(dc);
        IntersectClipRect(dc, 0, 0, rc.right, kBar);
        DrawToolbar(dc, rc.right);
        RestoreDC(dc, save);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_WINDOWPOSCHANGING: {
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && !(wpz->flags & SWP_NOZORDER)) {
            if (g_docked && g_owner) {
                HWND above = GetWindow(g_owner, GW_HWNDPREV);
                if (above == h) above = GetWindow(h, GW_HWNDPREV);
                wpz->hwndInsertAfter = above ? above : HWND_TOP;
            } else {
                wpz->hwndInsertAfter = HWND_TOPMOST;
            }
        }
        break;
    }
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        RECT cr = {};
        GetClientRect(h, &cr);
        int hot = BtnAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), cr.right);
        if (hot != g_hot) {
            g_hot = hot;
            RECT r = {0, 0, 4096, kBar};
            InvalidateRect(h, &r, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        if (g_hot) {
            g_hot = 0;
            RECT r = {0, 0, 4096, kBar};
            InvalidateRect(h, &r, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        RECT cr = {};
        GetClientRect(h, &cr);
        int btn = BtnAt(GET_X_LPARAM(lp), GET_Y_LPARAM(lp), cr.right);
        if (btn == 4) {
            HWND owner = g_owner;
            if (owner) PostMessageW(owner, kMsgClosed, 0, 0);
            Close();
        } else if (btn == 1) {
            if (g_web) g_web->GoBack();
        } else if (btn == 2) {
            if (g_web) g_web->GoForward();
        } else if (btn == 3) {
            if (g_web) g_web->Reload();
        } else if (btn == 8) {
            ShowDownloadsMenu();
        } else if (btn == 9) {
            OpenInDefaultBrowser();
        } else if (btn == 5) {
            // 最小化：最大化时先还原为面板大小；否则收起网页回到网址导航
            if (g_maximized) {
                ApplyMaximized(false);
            } else {
                HWND owner = g_owner;
                if (owner) PostMessageW(owner, kMsgClosed, 0, 0);
                Close();
            }
        } else if (btn == 6) {
            ApplyMaximized(!g_maximized);
        } else if (btn == 7) {
            // 关闭：只关闭内嵌网页视图并回到网址导航面板，面板保留在桌面（不随网页一起隐藏）
            HWND owner = g_owner;
            if (owner) PostMessageW(owner, kMsgClosed, 0, 0);
            Close();
        }
        return 0;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            RECT cr = {};
            GetClientRect(h, &cr);
            if (BtnAt(pt.x, pt.y, cr.right)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_DESTROY: {
        if (g_ctrl) { g_ctrl->Close(); g_ctrl->Release(); g_ctrl = nullptr; }
        if (g_web) { g_web->Release(); g_web = nullptr; }
        if (g_env) { g_env->Release(); g_env = nullptr; }
        if (g_h == h) {
            g_h = nullptr;
            HWND owner = g_owner;
            if (owner && IsWindow(owner)) PostMessageW(owner, kMsgClosed, 0, 0);
        }
        return 0;
    }
    }
    return DefWindowProcW(h, msg, wp, lp);
}

typedef HRESULT (STDAPICALLTYPE *CreateEnvFn)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                              ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

CreateEnvFn LoadCreateEnv() {
    if (!g_loader) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring dir = path;
        size_t p = dir.find_last_of(L'\\');
        if (p != std::wstring::npos) dir = dir.substr(0, p);
        std::wstring dll = dir + L"\\WebView2Loader.dll";
        g_loader = LoadLibraryW(dll.c_str());
        if (!g_loader) g_loader = LoadLibraryW(L"WebView2Loader.dll");
    }
    if (!g_loader) return nullptr;
    return (CreateEnvFn)GetProcAddress(g_loader, "CreateCoreWebView2EnvironmentWithOptions");
}

bool RuntimeInstalled() {
    static const wchar_t* keys[] = {
        L"SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
        L"SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}",
    };
    for (const wchar_t* k : keys) {
        wchar_t pv[64] = {};
        DWORD sz = sizeof(pv);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, k, L"pv", RRF_RT_REG_SZ, nullptr, pv, &sz) == ERROR_SUCCESS && pv[0]) return true;
        if (RegGetValueW(HKEY_CURRENT_USER, k, L"pv", RRF_RT_REG_SZ, nullptr, pv, &sz) == ERROR_SUCCESS && pv[0]) return true;
    }
    return false;
}

void EnsureClass() {
    static bool done = false;
    if (done) return;
    done = true;
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = BrowserWndProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
}

} // namespace

bool Open(HWND owner, bool docked, int x, int y, int w, int h, const std::wstring& url, const std::wstring& userDataDir,
          bool startMaximized) {
    if (g_h) Close();
    CreateEnvFn createEnv = LoadCreateEnv();
    if (!createEnv || !RuntimeInstalled()) return false;
    EnsureClass();
    g_owner = owner;
    g_docked = docked;
    g_maximized = false;
    g_normalRect = {x, y, x + w, y + h};
    g_url = url;
    g_display = url;
    g_hot = 0;
    g_tracking = false;
    g_h = CreateWindowExW(WS_EX_TOOLWINDOW | (docked ? 0 : WS_EX_TOPMOST), kClass, L"网址导航 - 浏览", WS_POPUP,
                          x, y, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g_h) return false;
    ShowWindow(g_h, SW_SHOW);
    UpdateWindow(g_h);
    if (startMaximized) ApplyMaximized(true);   // 上次是最大化：这次点开直接最大化
    if (docked) PlaceRelative();
    CreateDirectoryW(userDataDir.c_str(), nullptr);
    HRESULT hr = createEnv(nullptr, userDataDir.c_str(), nullptr, new EnvHandler());
    if (FAILED(hr)) {
        Close();
        return false;
    }
    return true;
}

void Close() {
    if (g_ctrl) { g_ctrl->Close(); g_ctrl->Release(); g_ctrl = nullptr; }
    if (g_web) { g_web->Release(); g_web = nullptr; }
    if (g_env) { g_env->Release(); g_env = nullptr; }
    if (g_h) {
        HWND h = g_h;
        g_h = nullptr;
        DestroyWindow(h);
    }
    g_hot = 0;
    g_tracking = false;
    g_maximized = false;
}

bool IsOpen() {
    return g_h != nullptr;
}

void SetRect(int x, int y, int w, int h) {
    g_normalRect = {x, y, x + w, y + h};
    if (g_h && !g_maximized) MoveWindow(g_h, x, y, w, h, TRUE);
}

void SetDocked(bool docked) {
    g_docked = docked;
    PlaceRelative();
}

void SetMaximizeCallback(void (*cb)(bool)) {
    g_maxCb = cb;
}

void Shutdown() {
    Close();
    g_owner = nullptr;
    if (g_uiFont) { DeleteObject(g_uiFont); g_uiFont = nullptr; }
    if (g_iconFont) { DeleteObject(g_iconFont); g_iconFont = nullptr; }
    if (g_badgeFont) { DeleteObject(g_badgeFont); g_badgeFont = nullptr; }
    g_downloads.clear();
    if (g_loader) { FreeLibrary(g_loader); g_loader = nullptr; }
}

} // namespace navbrowser