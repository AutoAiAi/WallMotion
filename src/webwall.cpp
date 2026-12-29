// webwall.cpp —— 交互壁纸（本地 HTML / Wallpaper Engine Web 工程），渲染在桌面壁纸层并由主程序转发鼠标交互
#include <windows.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <string>
#include <vector>
#include "WebView2.h"
#include "webwall.h"
#include "scene.h"
#include "renderer.h"

namespace webwall {
namespace {

HWND g_host = nullptr;
HWND g_chrome = nullptr;
ICoreWebView2Controller* g_ctrl = nullptr;
ICoreWebView2* g_web = nullptr;
ICoreWebView2Environment* g_env = nullptr;
HMODULE g_loader = nullptr;
bool g_want = false;
bool g_ready = false;
bool g_error = false;
int  g_w = 1920, g_h = 1080;
std::wstring g_url;
std::wstring g_htmlPath;
float g_lastMx = -99999.0f, g_lastMy = -99999.0f;
bool  g_prevDown = false;
DWORD g_lastMoveTick = 0;

const wchar_t* kHostClass = L"WmWebWallHost";

// 注入页面：把主程序转发的桌面鼠标事件转成 DOM pointer/mouse 事件，
// 让交互壁纸（canvas 粒子、点击特效、小游戏等）在桌面图标之下也能响应鼠标。
const wchar_t* kHookJs = LR"JS(
(function(){
  if (window.__wmWebWallHook) return;
  window.__wmWebWallHook = true;
  var downTarget = null, downFlag = false;
  function fire(target, type, x, y, extra){
    try{
      if (!target) target = document.documentElement;
      var init = {bubbles:true, cancelable:true, composed:true, view:window,
        clientX:x, clientY:y, screenX:x, screenY:y, button:0,
        buttons: downFlag ? 1 : 0, pointerId:1, pointerType:'mouse', isPrimary:true};
      if (extra) for (var k in extra) init[k] = extra[k];
      var Ev = (type.indexOf('pointer') === 0 && window.PointerEvent) ? PointerEvent : MouseEvent;
      target.dispatchEvent(new Ev(type, init));
    }catch(e){}
  }
  if (window.chrome && window.chrome.webview) {
    window.chrome.webview.addEventListener('message', function(ev){
      var d = ev.data;
      if (!d || typeof d !== 'object' || !d.type) return;
      var sw = d.w || window.innerWidth, sh = d.h || window.innerHeight;
      var x = (d.x || 0) * (window.innerWidth / sw);
      var y = (d.y || 0) * (window.innerHeight / sh);
      var el = document.elementFromPoint(x, y) || document.documentElement;
      if (d.type === 'move') {
        var t = (downFlag && downTarget) ? downTarget : el;
        fire(t, 'pointermove', x, y);
        fire(t, 'mousemove', x, y);
      } else if (d.type === 'down') {
        downFlag = true; downTarget = el;
        fire(el, 'pointerdown', x, y);
        fire(el, 'mousedown', x, y);
        try { if (el.focus) el.focus({preventScroll:true}); } catch(e) {}
      } else if (d.type === 'up') {
        var t2 = downTarget || el;
        downFlag = false;
        fire(t2, 'pointerup', x, y, {buttons:0});
        fire(t2, 'mouseup', x, y, {buttons:0});
        fire(t2, 'click', x, y, {buttons:0});
        downTarget = null;
      } else if (d.type === 'wheel') {
        try {
          el.dispatchEvent(new WheelEvent('wheel', {bubbles:true, cancelable:true, view:window,
            clientX:x, clientY:y, deltaY:Math.round(d.delta || 0), deltaMode:0}));
        } catch(e) {}
      }
    });
  }
})();
)JS";

std::wstring LowerExt(const std::wstring& p)
{
    size_t d = p.find_last_of(L'.');
    size_t s = p.find_last_of(L"\\/");
    if (d == std::wstring::npos || (s != std::wstring::npos && d < s)) return L"";
    std::wstring e = p.substr(d);
    for (wchar_t& c : e) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return e;
}

std::wstring DirOf(const std::wstring& p)
{
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? L"" : p.substr(0, s);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& rel)
{
    if (rel.empty()) return L"";
    if ((rel.size() >= 2 && rel[1] == L':') || (rel.size() >= 2 && (rel.rfind(L"\\\\", 0) == 0 || rel.rfind(L"//", 0) == 0))) return rel;
    if (dir.empty()) return rel;
    wchar_t tail = dir.back();
    if (tail == L'\\' || tail == L'/') return dir + rel;
    return dir + L"\\" + rel;
}

bool FileExists(const std::wstring& p)
{
    if (p.empty()) return false;
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}


std::wstring ReadTextFile(const std::wstring& p)
{
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return L"";
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    if (n < 0 || n > 4 * 1024 * 1024) { fclose(f); return L""; }
    fseek(f, 0, SEEK_SET);
    std::string s((size_t)n, '\0');
    if (n > 0) fread(&s[0], 1, (size_t)n, f);
    fclose(f);
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    int wn = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (wn <= 0) return L"";
    std::wstring w((size_t)wn, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], wn);
    return w;
}

// 从 Wallpaper Engine 工程 project.json 中解析 "file": "index.html"
std::wstring ParseProjectFile(const std::wstring& json)
{
    const std::wstring key = L"\"file\"";
    size_t k = json.find(key);
    if (k == std::wstring::npos) return L"index.html";
    size_t c = json.find(L':', k + key.size());
    if (c == std::wstring::npos) return L"index.html";
    size_t q1 = json.find(L'"', c + 1);
    if (q1 == std::wstring::npos) return L"index.html";
    size_t q2 = q1 + 1;
    while (q2 < json.size() && json[q2] != L'"') {
        if (json[q2] == L'\\' && q2 + 1 < json.size()) ++q2;
        ++q2;
    }
    if (q2 >= json.size()) return L"index.html";
    std::wstring f = json.substr(q1 + 1, q2 - q1 - 1);
    for (size_t i = 0; i < f.size(); ++i) {
        if (f[i] == L'\\' && i + 1 < f.size()) {
            wchar_t nx = f[i + 1];
            if (nx == L'/' || nx == L'\\' || nx == L'"') { f[i] = nx; f.erase(i + 1, 1); }
        }
    }
    for (wchar_t& ch : f) if (ch == L'/') ch = L'\\';
    if (f.empty()) return L"index.html";
    return f;
}

void SetErr(const std::wstring& msg)
{
    g_error = true;
    OutputDebugStringW((L"webwall: " + msg + L"\n").c_str());
}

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

struct ScriptDoneHandler : ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2AddScriptToExecuteOnDocumentCreatedCompletedHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(HRESULT, LPCWSTR) override { return S_OK; }
};

struct NewWindowHandler : ICoreWebView2NewWindowRequestedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NewWindowRequestedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NewWindowRequestedEventArgs* args) override {
        if (args) args->put_Handled(TRUE);   // 交互壁纸不做弹窗/跳转
        return S_OK;
    }
};

struct NavDoneHandler : ICoreWebView2NavigationCompletedEventHandler {
    LONG ref = 1;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (riid == IID_IUnknown || riid == IID_ICoreWebView2NavigationCompletedEventHandler) {
            *ppv = this; AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&ref); }
    ULONG STDMETHODCALLTYPE Release() override { LONG r = InterlockedDecrement(&ref); if (!r) delete this; return (ULONG)r; }
    HRESULT STDMETHODCALLTYPE Invoke(ICoreWebView2*, ICoreWebView2NavigationCompletedEventArgs* args) override {
        BOOL ok = FALSE;
        if (args) args->get_IsSuccess(&ok);
        g_ready = ok != FALSE;
        if (!g_ready) SetErr(L"navigation failed");
        OutputDebugStringA(g_ready ? "webwall: navigation completed\n" : "webwall: navigation failed\n");
        return S_OK;
    }
};

typedef HRESULT (STDAPICALLTYPE *CreateEnvFn)(PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions*,
                                              ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler*);

CreateEnvFn LoadCreateEnv()
{
    if (!g_loader) {
        wchar_t path[MAX_PATH] = {};
        GetModuleFileNameW(nullptr, path, MAX_PATH);
        std::wstring dir = path;
        size_t p = dir.find_last_of(L"\\/");
        if (p != std::wstring::npos) dir.resize(p);
        std::wstring dll = dir + L"\\WebView2Loader.dll";
        g_loader = LoadLibraryW(dll.c_str());
        if (!g_loader) g_loader = LoadLibraryW(L"WebView2Loader.dll");
    }
    if (!g_loader) return nullptr;
    return (CreateEnvFn)GetProcAddress(g_loader, "CreateCoreWebView2EnvironmentWithOptions");
}

void ApplyBounds()
{
    if (!g_ctrl) return;
    RECT rc = {0, 0, g_w, g_h};
    if (g_host) GetClientRect(g_host, &rc);
    g_ctrl->put_Bounds(rc);
}

void NotFullscreen(HWND h)
{
    ITaskbarList2* tbl = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_ALL, IID_ITaskbarList2, (void**)&tbl)) && tbl) {
        tbl->HrInit();
        tbl->MarkFullscreenWindow(h, FALSE);
        tbl->Release();
    }
}

void StartWebView()
{
    if (g_ctrl || g_env) return;
    if (!g_host) return;
    CreateEnvFn createEnv = LoadCreateEnv();
    if (!createEnv) { SetErr(L"WebView2Loader.dll not found"); return; }
    wchar_t udata[MAX_PATH] = {};
    SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, udata);
    std::wstring userData = std::wstring(udata) + L"\\3A Wall Motion\\WebWall";
    CreateDirectoryW((std::wstring(udata) + L"\\3A Wall Motion").c_str(), nullptr);
    CreateDirectoryW(userData.c_str(), nullptr);
    HRESULT hr = createEnv(nullptr, userData.c_str(), nullptr, new EnvHandler());
    if (FAILED(hr)) SetErr(L"CreateCoreWebView2Environment failed");
}

HRESULT STDMETHODCALLTYPE EnvHandler::Invoke(HRESULT hr, ICoreWebView2Environment* env)
{
    if (FAILED(hr) || !env || !g_host || !g_want) { SetErr(L"WebView2 environment failed"); return S_OK; }
    env->AddRef();
    if (g_env) g_env->Release();
    g_env = env;
    hr = g_env->CreateCoreWebView2Controller(g_host, new CtrlHandler());
    if (FAILED(hr)) SetErr(L"CreateCoreWebView2Controller failed");
    return S_OK;
}

HRESULT STDMETHODCALLTYPE CtrlHandler::Invoke(HRESULT hr, ICoreWebView2Controller* controller)
{
    if (FAILED(hr) || !controller || !g_host || !g_want) { SetErr(L"WebView2 controller failed"); return S_OK; }
    controller->AddRef();
    if (g_ctrl) g_ctrl->Release();
    g_ctrl = controller;
    if (FAILED(g_ctrl->get_CoreWebView2(&g_web)) || !g_web) { SetErr(L"get_CoreWebView2 failed"); return S_OK; }
    ICoreWebView2Settings* st = nullptr;
    if (SUCCEEDED(g_web->get_Settings(&st)) && st) {
        st->put_IsStatusBarEnabled(FALSE);
        st->put_AreDevToolsEnabled(FALSE);
        st->put_AreDefaultContextMenusEnabled(FALSE);
        st->put_IsZoomControlEnabled(FALSE);
        st->Release();
    }
    EventRegistrationToken tok = {};
    auto* nh = new NewWindowHandler();
    g_web->add_NewWindowRequested(nh, &tok);
    nh->Release();
    auto* navh = new NavDoneHandler();
    g_web->add_NavigationCompleted(navh, &tok);
    navh->Release();
    auto* sh = new ScriptDoneHandler();
    g_web->AddScriptToExecuteOnDocumentCreated(kHookJs, sh);
    sh->Release();
    g_ctrl->put_IsVisible(g_want ? TRUE : FALSE);
    ApplyBounds();
    if (!g_url.empty()) g_web->Navigate(g_url.c_str());
    return S_OK;
}

LRESULT CALLBACK HostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_ERASEBKGND: {
        HDC dc = (HDC)wp;
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &rc, b);
        DeleteObject(b);
        return 1;
    }
    case WM_DESTROY:
        if (g_host == h) g_host = nullptr;
        return 0;
    default: break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void EnsureHost()
{
    if (g_host && IsWindow(g_host)) return;
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc = HostProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kHostClass;
    RegisterClassExW(&wc);
    g_host = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kHostClass, L"WallMotion Interactive Wallpaper",
                             WS_POPUP | WS_CLIPCHILDREN, 0, 0, g_w, g_h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (g_host) NotFullscreen(g_host);
}

void ReleaseWebView()
{
    if (g_ctrl) {
        g_ctrl->put_IsVisible(FALSE);
        if (g_web) { g_web->Release(); g_web = nullptr; }
        g_ctrl->Close();
        g_ctrl->Release();
        g_ctrl = nullptr;
    }
    if (g_env) { g_env->Release(); g_env = nullptr; }
    g_ready = false;
}

bool PostMsg(const std::wstring& json)
{
    if (!g_web) return false;
    return SUCCEEDED(g_web->PostWebMessageAsJson(json.c_str()));
}

} // namespace

bool ResolveEntry(const std::wstring& path, std::wstring& htmlOut, std::wstring* errOut)
{
    htmlOut.clear();
    auto fail = [&](const wchar_t* m) {
        if (errOut) *errOut = m;
        return false;
    };
    if (path.empty()) return fail(L"路径为空");
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return fail(L"文件不存在");

    std::wstring target = path;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        const std::wstring pj = JoinPath(path, L"project.json");
        const std::wstring idx = JoinPath(path, L"index.html");
        if (FileExists(pj)) {
            const std::wstring f = ParseProjectFile(ReadTextFile(pj));
            const std::wstring cand = JoinPath(path, f);
            if (FileExists(cand)) { htmlOut = cand; return true; }
        }
        if (FileExists(idx)) { htmlOut = idx; return true; }
        return fail(L"文件夹里没有可用的交互壁纸入口（project.json / index.html）");
    }

    const std::wstring ext = LowerExt(path);
    if (ext == L".html" || ext == L".htm") {
        htmlOut = path;
        return true;
    }
    if (ext == L".json") {
        const std::wstring f = ParseProjectFile(ReadTextFile(path));
        const std::wstring cand = JoinPath(DirOf(path), f);
        if (FileExists(cand)) { htmlOut = cand; return true; }
        const std::wstring idx = JoinPath(DirOf(path), L"index.html");
        if (FileExists(idx)) { htmlOut = idx; return true; }
        return fail(L"project.json 指向的网页文件不存在");
    }
    return fail(L"不支持的交互壁纸文件（请选择 .html 或工程中的 project.json）");
}

bool Show(const std::wstring& htmlPath, int screenW, int screenH)
{
    g_w = screenW > 0 ? screenW : 1920;
    g_h = screenH > 0 ? screenH : 1080;
    if (!FileExists(htmlPath)) { SetErr(L"html not found"); return false; }
    g_htmlPath = htmlPath;
    wchar_t urlBuf[4096] = {};
    DWORD urlLen = 4096;
    if (SUCCEEDED(UrlCreateFromPathW(htmlPath.c_str(), urlBuf, &urlLen, 0))) g_url = urlBuf;
    else g_url = L"file:///" + htmlPath;
    for (wchar_t& c : g_url) if (c == L'\\') c = L'/';
    g_want = true;
    g_error = false;
    g_ready = false;
    EnsureHost();
    if (!g_host) return false;
    if (!g_ctrl) {
        StartWebView();
    } else {
        if (g_web) {
            g_ctrl->put_IsVisible(TRUE);
            ApplyBounds();
            g_web->Navigate(g_url.c_str());
        }
    }
    return true;
}

void Hide()
{
    g_want = false;
    g_ready = false;
    g_prevDown = false;
    if (g_ctrl) g_ctrl->put_IsVisible(FALSE);
    if (g_host && IsWindow(g_host)) ShowWindow(g_host, SW_HIDE);
    ReleaseWebView();
    g_htmlPath.clear();
    g_url.clear();
}

bool IsActive() { return g_want; }
bool IsReady() { return g_ready; }
bool HasError() { return g_error; }

void Resize(int screenW, int screenH)
{
    if (screenW > 0) g_w = screenW;
    if (screenH > 0) g_h = screenH;
    if (g_host && IsWindow(g_host) && g_want) {
        SetWindowPos(g_host, nullptr, 0, 0, g_w, g_h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    ApplyBounds();
}

void KeepBelowChrome(HWND chromeHwnd)
{
    if (!g_want || !g_host || !IsWindow(g_host) || !chromeHwnd || !IsWindow(chromeHwnd)) return;
    const HWND prev = GetWindow(g_host, GW_HWNDPREV);
    RECT wr = {};
    GetWindowRect(g_host, &wr);
    const bool sizeOk = (wr.right - wr.left == g_w) && (wr.bottom - wr.top == g_h);
    if (prev != chromeHwnd || !sizeOk || !IsWindowVisible(g_host)) {
        SetWindowPos(g_host, chromeHwnd, 0, 0, g_w, g_h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        NotFullscreen(g_host);
    }
}

void PumpMouse(float x, float y, bool down, bool clicked, bool overInteractive)
{
    if (!g_want || !g_web || !g_ready) return;
    const DWORD now = GetTickCount();
    auto jmove = [&]() {
        wchar_t buf[256];
        swprintf(buf, 256, L"{\"type\":\"move\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", (int)x, (int)y, g_w, g_h);
        PostMsg(buf);
    };
    const bool moved = (x != g_lastMx || y != g_lastMy);
    if (overInteractive) {
        if (moved && (now - g_lastMoveTick >= 16 || clicked)) {
            g_lastMx = x; g_lastMy = y; g_lastMoveTick = now;
            jmove();
        }
        if (clicked && !g_prevDown) {
            g_prevDown = true;
            wchar_t buf[256];
            swprintf(buf, 256, L"{\"type\":\"down\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", (int)x, (int)y, g_w, g_h);
            PostMsg(buf);
        }
    }
    if (!down && g_prevDown) {
        g_prevDown = false;
        wchar_t buf[256];
        swprintf(buf, 256, L"{\"type\":\"up\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d}", (int)x, (int)y, g_w, g_h);
        PostMsg(buf);
    } else if (!overInteractive && !down) {
        g_prevDown = false;
    }
}

void Wheel(int delta)
{
    if (!g_want || !g_web || !g_ready || delta == 0) return;
    wchar_t buf[256];
    swprintf(buf, 256, L"{\"type\":\"wheel\",\"x\":%d,\"y\":%d,\"w\":%d,\"h\":%d,\"delta\":%d}",
             (int)g_lastMx, (int)g_lastMy, g_w, g_h, -delta);
    PostMsg(buf);
}

void Shutdown()
{
    Hide();
    if (g_env) { g_env->Release(); g_env = nullptr; }
    if (g_host && IsWindow(g_host)) { DestroyWindow(g_host); g_host = nullptr; }
    if (g_loader) { FreeLibrary(g_loader); g_loader = nullptr; }
}

// 占位场景：交互壁纸由 WebView2 独立窗口呈现，D3D 场景只负责留在场景表里占位（避免 sceneIndex 越界）
class PlaceholderScene : public Scene {
public:
    const wchar_t* Name() const override { return L"交互壁纸"; }
    const wchar_t* Hint() const override { return L""; }
    void Resize(Renderer&, int, int) override {}
    void Update(const SceneInput&) override {}
    void Render(Renderer& r, const SceneInput&) override { r.ClearBack(); }
    bool IsAnimated() const override { return false; }
};

Scene* CreatePlaceholderScene() { return new PlaceholderScene(); }

} // namespace webwall