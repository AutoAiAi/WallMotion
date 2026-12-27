// nav.cpp —— 桌面「导航」：桌面组件风格的毛玻璃网址导航面板
// 左侧分类栏 + 顶部百度搜索 + 站点网格（真实网站图标，联网拉取 favicon 并缓存）；支持拖动、缩放、固定；
// 站点点击用默认浏览器打开，「+」添加自定义站点（存 nav.ini）、右键删除。
#include <windows.h>
#include <windowsx.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <wininet.h>
#include <string>
#include <vector>
#include <map>
#include <set>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cwctype>
#include "nav.h"
#include "config.h"
#include "navbrowser.h"
#include "deskzorder.h"
#ifndef EM_SETCUEBANNER
#define EM_SETCUEBANNER 0x1501
#endif

using namespace Gdiplus;

namespace nav {
namespace {

// ---------------------------------------------------------------- 基础工具
Color C(int a, int r, int g, int b) { return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b); }

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring UrlEncodeUtf8(const std::wstring& w) {
    std::string u = WideToUtf8(w);
    std::wstring out;
    const wchar_t* hex = L"0123456789ABCDEF";
    for (unsigned char c : u) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back((wchar_t)c);
        } else if (c == ' ') {
            out.push_back(L'+');
        } else {
            out.push_back(L'%');
            out.push_back(hex[c >> 4]);
            out.push_back(hex[c & 15]);
        }
    }
    return out;
}

void OpenUrl(const std::wstring& url) {
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- 绘制基础
void RoundPath(GraphicsPath& p, float x, float y, float w, float h, float r) {
    p.Reset();
    float d = r * 2.0f;
    if (d > w) d = w;
    if (d > h) d = h;
    p.AddArc(x, y, d, d, 180.0f, 90.0f);
    p.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    p.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    p.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}

void FillRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c) {
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    SolidBrush b(c);
    g.FillPath(&b, &p);
}

void FillRoundGrad(Graphics& g, float x, float y, float w, float h, float r,
                   const Color& top, const Color& bot) {
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    LinearGradientBrush b(PointF(x, y), PointF(x, y + h), top, bot);
    g.FillPath(&b, &p);
}

void StrokeRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c, float width = 1.0f) {
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    Pen pen(c, width);
    g.DrawPath(&pen, &p);
}

void FillCircle(Graphics& g, float cx, float cy, float r, const Color& c) {
    SolidBrush b(c);
    g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
}

void FillCircleGrad(Graphics& g, float cx, float cy, float r, const Color& top, const Color& bot) {
    LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r), top, bot);
    g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
}

void DrawGlow(Graphics& g, float cx, float cy, float r, const Color& c) {
    if (r <= 1.0f || c.GetA() == 0) return;
    GraphicsPath p;
    p.AddEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
    PathGradientBrush pb(&p);
    pb.SetCenterPoint(PointF(cx, cy));
    pb.SetCenterColor(c);
    Color surround(0, c.GetR(), c.GetG(), c.GetB());
    int cnt = 1;
    pb.SetSurroundColors(&surround, &cnt);
    g.FillPath(&pb, &p);
}

void TextIn(Graphics& g, const std::wstring& s, const RectF& rc, float px, const Color& c,
            int style = FontStyleRegular, int align = 0, int valign = 0) {
    if (s.empty()) return;
    SolidBrush br(c);
    Font f(L"Microsoft YaHei UI", px, style, UnitPixel);
    StringFormat sf;
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    sf.SetAlignment(align == 0 ? StringAlignmentNear : (align == 1 ? StringAlignmentCenter : StringAlignmentFar));
    sf.SetLineAlignment(valign == 1 ? StringAlignmentCenter : StringAlignmentNear);
    sf.SetTrimming(StringTrimmingEllipsisCharacter);
    g.DrawString(s.c_str(), (int)s.size(), &f, rc, &sf, &br);
}

// 深色玻璃：DWM 亚克力模糊 + 深蓝灰着色
typedef BOOL (WINAPI *SetWindowCompositionAttributeFn)(HWND, void*);
struct WmAccentPolicy { DWORD AccentState; DWORD AccentFlags; DWORD GradientColor; DWORD AnimationId; };
struct WmCompData { DWORD Attrib; PVOID pvData; SIZE_T cbData; };

void ApplyLightGlass(HWND h) {
    HMODULE mod = GetModuleHandleW(L"user32.dll");
    if (!mod) return;
    auto fn = (SetWindowCompositionAttributeFn)GetProcAddress(mod, "SetWindowCompositionAttribute");
    if (!fn) return;
    WmAccentPolicy ap = {};
    ap.AccentState = 4;              // ACCENT_ENABLE_ACRYLICBLURBEHIND
    ap.AccentFlags = 2;
    ap.GradientColor = 0x66FFF8F0;   // ABGR: 乳白浅着色（与小组件一致）
    ap.AnimationId = 0;
    WmCompData data = {19 /* WCA_ACCENT_POLICY */, &ap, sizeof(ap)};
    fn(h, &data);
    HMODULE dwm = LoadLibraryW(L"dwmapi.dll");
    if (dwm) {
        typedef HRESULT (WINAPI *DwmSetWindowAttributeFn)(HWND, DWORD, LPCVOID, DWORD);
        auto setAttr = (DwmSetWindowAttributeFn)GetProcAddress(dwm, "DwmSetWindowAttribute");
        if (setAttr) {
            DWORD pref = 2; // DWMWCP_ROUND
            setAttr(h, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */, &pref, sizeof(pref));
        }
    }
}

// ---------------------------------------------------------------- 数据
struct Item {
    std::wstring name, url, glyph;
    Color col;
    bool custom;
    int cat;
};
struct Cat {
    std::wstring name, glyph;
    int icon;   // 0主页 1AI 2设计 3影视 4程序 5购物 6音乐 7游戏 8广告 9网络 10星标（自定义）
};

std::vector<Cat> g_cats;
std::vector<Item> g_items;

std::wstring g_cfgDir;
std::wstring g_iniPath;
HINSTANCE g_inst = nullptr;
HWND g_hwnd = nullptr;
HWND g_search = nullptr;
HBRUSH g_brushEdit = nullptr;    // EDIT 控件背景画刷
WNDPROC g_searchOldProc = nullptr;
HFONT g_editFont = nullptr;
ULONG_PTR g_gdiToken = 0;
bool g_gdiReady = false;

int g_w = 0, g_h = 0;
int g_cat = 0;
int g_hotTile = -1;
int g_hotSide = -1;
bool g_hotClose = false;
bool g_hotSearch = false;
bool g_tracking = false;

// 添加弹窗
const wchar_t* kDlgClass = L"WmDesktopNavAdd";
HWND g_dlg = nullptr, g_dName = nullptr, g_dUrl = nullptr;
WNDPROC g_dNameOld = nullptr, g_dUrlOld = nullptr;

// 分类编辑弹窗（新建/重命名 + 图标选择）
const wchar_t* kCatDlgClass = L"WmDesktopNavCat";
HWND g_catDlg = nullptr, g_catName = nullptr;
WNDPROC g_catNameOld = nullptr;
int g_catEditIdx = -1;      // -1=新建，否则为被修改分类索引
int g_catEditIcon = 10;

// 固定按钮：默认像桌面组件一样常驻桌面（非置顶、失焦不隐藏）
bool g_pinned = true;
bool g_browserMax = false;   // 内嵌浏览器上次是否最大化（记住选择，下次点开沿用）
bool g_hotPin = false;
bool g_hotSideAdd = false;

// 搜索框可切换的搜索引擎（点左上角圆形图标弹出列表）
struct SearchEngine {
    const wchar_t* name;
    const wchar_t* glyph;
    const wchar_t* home;
    const wchar_t* query;
    int r, g, b;
};
static const SearchEngine kEnginesZh[] = {
    { L"百度", L"百",  L"https://www.baidu.com",      L"https://www.baidu.com/s?wd=",       41, 103, 255 },
    { L"必应", L"必",  L"https://cn.bing.com",        L"https://cn.bing.com/search?q=",      0, 114, 196 },
    { L"谷歌", L"G",   L"https://www.google.com",     L"https://www.google.com/search?q=",  66, 133, 244 },
    { L"搜狗", L"搜",  L"https://www.sogou.com",      L"https://www.sogou.com/web?query=", 255, 102,   0 },
    { L"360",  L"360", L"https://www.so.com",         L"https://www.so.com/s?q=",           28, 156,  88 },
};
static const SearchEngine kEnginesEn[] = {
    { L"Google",     L"G",   L"https://www.google.com",     L"https://www.google.com/search?q=",           66, 133, 244 },
    { L"Bing",       L"B",   L"https://www.bing.com",       L"https://www.bing.com/search?q=",              0, 114, 196 },
    { L"DuckDuckGo", L"DDG", L"https://duckduckgo.com",     L"https://duckduckgo.com/?q=",                222,  90,  44 },
    { L"Yahoo",      L"Y!",  L"https://search.yahoo.com",   L"https://search.yahoo.com/search?p=",         96,  46, 168 },
    { L"YouTube",    L"YT",  L"https://www.youtube.com",    L"https://www.youtube.com/results?search_query=", 255, 0, 0 },
};
static const SearchEngine* Engines() { return UiIsEN() ? kEnginesEn : kEnginesZh; }
static const int EngineCount() { return 5; }   // 中英文各 5 个引擎
int g_engine = 0;              // 当前搜索引擎下标
bool g_engineMenu = false;     // 下拉列表是否展开
bool g_hotSearchIcon = false;  // 鼠标在搜索框左侧引擎按钮上
int g_hotEngine = -1;          // 下拉列表内悬停项

// 网站图标（favicon）：后台线程下载到 navicons 缓存目录，主线程解码缓存并重绘
CRITICAL_SECTION g_icCs;
bool g_icCsInit = false;
std::vector<std::wstring> g_icQueue;
std::set<std::wstring> g_icTried;     // 已入队/已尝试过的域名（主线程访问）
std::map<std::wstring, Bitmap*> g_icMap;   // 已成功加载的图标（仅主线程访问）
HANDLE g_icThread = nullptr;
HANDLE g_icEvent = nullptr;
volatile LONG g_icStop = 0;
const UINT kMsgIconDone = WM_APP + 7;

// ---------------------------------------------------------------- 布局（桌面组件风格窗口：可拖动、可缩放、记住位置）
const int kRailX = 12, kRailY = 16, kRailW = 58, kRailPadX = 10;
const int kRowH = 44, kRowPitch = 48, kIconSide = 38;
const int kGridX0 = 160, kTileW = 104, kTileH = 112, kIcon = 62;
const int kSearchH = 44, kSearchY = 68;
const int kGrip = 18;
const int kDefW = 800, kDefH = 520;

int g_wx = 0, g_wy = 0;          // 窗口左上角（屏幕坐标）
bool g_geoLoaded = false;
bool g_dragging = false, g_resizing = false;
POINT g_dragCursor = {0, 0}, g_dragWin = {0, 0};
POINT g_rsCursor = {0, 0};
int g_rsW = 0, g_rsH = 0;
bool g_hotGrip = false;

void CloseAddDialog();
void AcceptAddDialog();
void DoSearch();
void SaveGeo();
std::wstring MakeGlyph(const std::wstring& name);
void LayoutSearch();
extern HWND g_searchHost;

std::vector<int> CatItems(int cat) {
    std::vector<int> v;
    for (int i = 0; i < (int)g_items.size(); ++i)
        if (g_items[i].cat == cat) v.push_back(i);
    return v;
}

int SearchW() {
    int w = g_w - kGridX0 - 100;
    if (w > 560) w = 560;
    if (w < 220) w = 220;
    return w;
}

int SearchX() {
    return kGridX0 + (g_w - 18 - kGridX0 - SearchW()) / 2;
}

// 侧栏顶部不再放 Logo，只留少量呼吸间距
int SideTop() { return kRailY + 12; }

float SidePitch() {
    int n = (int)g_cats.size();
    if (n < 1) n = 1;
    // 底部留给「+ 新建分类」
    float avail = (float)(g_h - kRailY - SideTop() - 58);
    float p = avail / (float)n;
    if (p > (float)kRowPitch) p = (float)kRowPitch;
    if (p < 30.0f) p = 30.0f;
    return p;
}

int GridCols() {
    int cols = (g_w - kGridX0 - 34) / kTileW;
    return cols < 1 ? 1 : cols;
}

int GridRows() {
    int n = (int)CatItems(g_cat).size();
    if (n > 300) n = 300;
    int cols = GridCols();
    return (n + 1 + cols - 1) / cols;
}

int SideStart() {
    int n = (int)g_cats.size();
    int top = SideTop();
    int bottom = g_h - kRailY - 58;
    float avail = (float)(bottom - top) - n * SidePitch();
    int s = top + (int)(avail / 2.0f);
    if (s < top) s = top;
    return s;
}

// 侧栏底部「+ 新建分类」按钮的中心 y；分类过多时隐藏
bool SideAddRect(RECT& r) {
    if ((int)g_cats.size() >= 16) return false;
    int n = (int)g_cats.size();
    float pitch = SidePitch();
    float bottom = (float)SideStart() + n * pitch;
    float cy = bottom + 24.0f;
    if (cy + 18.0f > (float)(g_h - kRailY + 8)) return false;
    r.left = kRailX + (kRailW - 34) / 2;
    r.right = r.left + 34;
    r.top = (LONG)(cy - 17.0f);
    r.bottom = r.top + 34;
    return true;
}

int GridY0() {
    int rows = GridRows();
    int top = kSearchY + kSearchH + 14;   // 搜索框下移后，站点网格跟着让出空间
    int avail = g_h - top - 20 - rows * kTileH;
    int y = top + avail / 2;
    if (y < top + 8) y = top + 8;
    return y;
}

int MinW() {
    int w = kGridX0 + 34 + 3 * kTileW;
    if (w < 460) w = 460;
    return w;
}

int MinH() {
    int h = kSearchY + kSearchH + 34 + GridRows() * kTileH;
    if (h < 496) h = 496;   // 侧栏 10 项分类 + 顶部 Logo 至少需要的高度
    return h;
}

// 搜索引擎下拉列表：紧贴搜索框左下角
int EngineMenuW() { return 156; }
int EngineItemH() { return 38; }
int EngineMenuX() { return SearchX(); }
int EngineMenuY() { return kSearchY + kSearchH + 8; }
int EngineMenuH() { return EngineCount() * EngineItemH() + 12; }
bool EnginePanelAt(int x, int y) {
    return x >= EngineMenuX() && x < EngineMenuX() + EngineMenuW() &&
           y >= EngineMenuY() && y < EngineMenuY() + EngineMenuH();
}
int EngineItemAt(int x, int y) {
    if (!EnginePanelAt(x, y)) return -1;
    int rel = y - (EngineMenuY() + 6);
    if (rel < 0) return -1;
    int i = rel / EngineItemH();
    if (i < 0 || i >= EngineCount()) return -1;
    return i;
}
std::wstring EngineIniPath() { return g_cfgDir + L"\\nav_search.ini"; }
void LoadSearchEngine() {
    int e = GetPrivateProfileIntW(L"search", L"engine", 0, EngineIniPath().c_str());
    if (e < 0 || e >= EngineCount()) e = 0;
    g_engine = e;
}
void SaveSearchEngine() {
    wchar_t buf[16] = {};
    swprintf_s(buf, L"%d", g_engine);
    WritePrivateProfileStringW(L"search", L"engine", buf, EngineIniPath().c_str());
}

struct Hit {
    int side = -1;
    bool sideAdd = false;
    int tile = -1;   // 0..n-1 站点，n=添加按钮
    bool close = false;
    bool pin = false;
    bool search = false;
    bool searchIcon = false;
    bool grip = false;
};

Hit HitTest(int x, int y) {
    Hit h;
    if (x >= g_w - kGrip && y >= g_h - kGrip) { h.grip = true; return h; }
    {
        int dx = x - (g_w - 32), dy = y - 30;
        if (dx * dx + dy * dy <= 20 * 20) { h.close = true; return h; }
    }
    {
        int dx = x - (g_w - 64), dy = y - 30;
        if (dx * dx + dy * dy <= 20 * 20) { h.pin = true; return h; }
    }
    int sx = SearchX();
    if (x >= sx && x < sx + SearchW() && y >= kSearchY && y < kSearchY + kSearchH) {
        if (x < sx + 52) h.searchIcon = true;
        else h.search = true;
        return h;
    }
    int ss = SideStart();
    float pitch = SidePitch();
    for (int i = 0; i < (int)g_cats.size(); ++i) {
        int top = ss + (int)(i * pitch);
        if (x >= kRailX && x <= kRailX + kRailW + 76 && y >= top && y < top + kRowH) { h.side = i; return h; }
    }
    {
        RECT ar;
        if (SideAddRect(ar) && x >= ar.left && x < ar.right && y >= ar.top && y < ar.bottom) { h.sideAdd = true; return h; }
    }
    int cols = GridCols();
    int gy = GridY0();
    int n = (int)CatItems(g_cat).size();
    for (int i = 0; i <= n && i < 320; ++i) {
        int tx = kGridX0 + (i % cols) * kTileW;
        int ty = gy + (i / cols) * kTileH;
        if (x >= tx && x < tx + kTileW && y >= ty && y < ty + kTileH) { h.tile = i; return h; }
    }
    return h;
}

Color Lighten(const Color& c, float k) {
    return C(c.GetA(),
             (int)(c.GetR() + (255 - c.GetR()) * k),
             (int)(c.GetG() + (255 - c.GetG()) * k),
             (int)(c.GetB() + (255 - c.GetB()) * k));
}

// ---------------------------------------------------------------- 网站图标（favicon 后台下载 + 本地缓存）
std::wstring DomainOf(const std::wstring& url) {
    size_t p = url.find(L"://");
    size_t s = (p == std::wstring::npos) ? 0 : p + 3;
    size_t e = url.find(L'/', s);
    std::wstring d = (e == std::wstring::npos) ? url.substr(s) : url.substr(s, e - s);
    size_t q = d.find_first_of(L"?#");
    if (q != std::wstring::npos) d = d.substr(0, q);
    for (auto& ch : d) ch = (wchar_t)towlower(ch);
    return d;
}

std::wstring IconDir() { return g_cfgDir + L"\\navicons"; }
std::wstring IconPath(const std::wstring& domain) { return IconDir() + L"\\" + domain + L".ico"; }

DWORD WINAPI IconThreadProc(LPVOID) {
    HINTERNET net = InternetOpenW(L"WallMotionNav/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    DWORD to = 4000;
    if (net) {
        InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
        InternetSetOptionW(net, INTERNET_OPTION_SEND_TIMEOUT, &to, sizeof(to));
        InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &to, sizeof(to));
    }
    while (!g_icStop) {
        WaitForSingleObject(g_icEvent, 400);
        while (!g_icStop) {
            std::wstring dom;
            EnterCriticalSection(&g_icCs);
            if (g_icQueue.empty()) { LeaveCriticalSection(&g_icCs); break; }
            dom = g_icQueue.front();
            g_icQueue.erase(g_icQueue.begin());
            LeaveCriticalSection(&g_icCs);
            if (!dom.empty() && net) {
                // 先直连站点 /favicon.ico，失败再走公共 favicon 服务兜底
                std::wstring urls[2] = {L"https://" + dom + L"/favicon.ico",
                                        L"https://api.iowen.cn/favicon/" + dom + L".png"};
                std::string data;
                for (int ui = 0; ui < 2 && data.empty() && !g_icStop; ++ui) {
                    HINTERNET h = InternetOpenUrlW(net, urls[ui].c_str(), nullptr, 0,
                                                   INTERNET_FLAG_RELOAD | INTERNET_FLAG_SECURE | INTERNET_FLAG_NO_CACHE_WRITE, 0);
                    if (!h) continue;
                    DWORD rd = 0;
                    char buf[4096];
                    while (InternetReadFile(h, buf, sizeof(buf), &rd) && rd > 0) {
                        data.append(buf, rd);
                        if (data.size() > 512 * 1024) break;
                    }
                    InternetCloseHandle(h);
                    if (data.size() >= 16) {
                        const unsigned char* d = (const unsigned char*)data.data();
                        bool img = (d[0] == 0 && d[1] == 0 && d[2] == 1 && d[3] == 0) ||   // ICO
                                   (d[0] == 0x89 && d[1] == 0x50 && d[2] == 0x4E && d[3] == 0x47) || // PNG
                                   (d[0] == 0x42 && d[1] == 0x4D) ||   // BMP
                                   (d[0] == 0x47 && d[1] == 0x49 && d[2] == 0x46) ||   // GIF
                                   (d[0] == 0xFF && d[1] == 0xD8);     // JPEG
                        if (!img) data.clear();
                    } else {
                        data.clear();
                    }
                }
                if (!data.empty()) {
                    CreateDirectoryW(IconDir().c_str(), nullptr);
                    std::wstring path = IconPath(dom);
                    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                    if (f != INVALID_HANDLE_VALUE) {
                        DWORD wr = 0;
                        WriteFile(f, data.data(), (DWORD)data.size(), &wr, nullptr);
                        CloseHandle(f);
                    }
                }
            }
            if (g_hwnd) {
                wchar_t* heap = new wchar_t[dom.size() + 1]();
                if (!dom.empty()) memcpy(heap, dom.c_str(), dom.size() * sizeof(wchar_t));
                PostMessageW(g_hwnd, kMsgIconDone, 0, (LPARAM)heap);
            }
        }
    }
    if (net) InternetCloseHandle(net);
    return 0;
}

void StartIconWorker() {
    if (g_icThread) return;
    InitializeCriticalSection(&g_icCs);
    g_icCsInit = true;
    g_icEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    g_icStop = 0;
    CreateDirectoryW(IconDir().c_str(), nullptr);
    g_icThread = CreateThread(nullptr, 0, IconThreadProc, nullptr, 0, nullptr);
}

void StopIconWorker() {
    if (!g_icThread) return;
    InterlockedExchange(&g_icStop, 1);
    if (g_icEvent) SetEvent(g_icEvent);
    WaitForSingleObject(g_icThread, 3500);
    CloseHandle(g_icThread);
    g_icThread = nullptr;
    if (g_icEvent) { CloseHandle(g_icEvent); g_icEvent = nullptr; }
    for (auto& kv : g_icMap) delete kv.second;
    g_icMap.clear();
    if (g_icCsInit) { DeleteCriticalSection(&g_icCs); g_icCsInit = false; }
}

void EnqueueIconsForCat(int cat) {
    if (!g_icCsInit) return;
    std::vector<int> ids = CatItems(cat);
    bool any = false;
    for (int gi : ids) {
        std::wstring dom = DomainOf(g_items[gi].url);
        if (dom.empty()) continue;
        if (g_icTried.count(dom)) continue;
        g_icTried.insert(dom);
        std::wstring path = IconPath(dom);
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            Bitmap* bmp = Bitmap::FromFile(path.c_str());
            if (bmp && bmp->GetLastStatus() == Ok && bmp->GetWidth() > 0) {
                g_icMap[dom] = bmp;
                continue;
            }
            if (bmp) delete bmp;
            DeleteFileW(path.c_str());
        }
        EnterCriticalSection(&g_icCs);
        g_icQueue.push_back(dom);
        LeaveCriticalSection(&g_icCs);
        any = true;
    }
    if (any && g_icEvent) SetEvent(g_icEvent);
}

// ---------------------------------------------------------------- 绘制
void DrawGrip(Graphics& g, bool hot) {
    Pen p(hot ? C(230, 56, 100, 184) : C(120, 90, 104, 136), 1.6f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    float x = (float)g_w, y = (float)g_h;
    for (int i = 1; i <= 3; ++i) {
        float o = i * 4.5f;
        g.DrawLine(&p, x - 4 - o, y - 4, x - 4, y - 4 - o);
    }
}

// 侧边栏矢量分类图标（20px 线框风格）
void DrawCatIcon(Graphics& g, int icon, float cx, float cy, float s, const Color& col) {
    Pen p(col, 2.0f);
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    p.SetLineJoin(LineJoinRound);
    SolidBrush br(col);
    float u = s / 20.0f;
    auto X = [&](float v) { return cx + v * u; };
    auto Y = [&](float v) { return cy + v * u; };
    switch (icon) {
    case 0: // 主页：小房子
        g.DrawLine(&p, X(-8), Y(-1), X(0), Y(-8));
        g.DrawLine(&p, X(0), Y(-8), X(8), Y(-1));
        g.DrawLine(&p, X(-6), Y(-2), X(-6), Y(7));
        g.DrawLine(&p, X(-6), Y(7), X(6), Y(7));
        g.DrawLine(&p, X(6), Y(7), X(6), Y(-2));
        g.DrawLine(&p, X(-1.6f), Y(7), X(-1.6f), Y(2));
        g.DrawLine(&p, X(-1.6f), Y(2), X(1.6f), Y(2));
        g.DrawLine(&p, X(1.6f), Y(2), X(1.6f), Y(7));
        break;
    case 1: { // AI：大星芒 + 小星
        float a[8][2] = {{0, -9}, {2, -2}, {9, 0}, {2, 2}, {0, 9}, {-2, 2}, {-9, 0}, {-2, -2}};
        PointF poly[8];
        for (int i = 0; i < 8; ++i) poly[i] = PointF(X(a[i][0]), Y(a[i][1]));
        g.FillPolygon(&br, poly, 8);
        float b[8][2] = {{5.6f, -6.2f}, {6.5f, -3.8f}, {8.9f, -3}, {6.5f, -2.2f}, {5.6f, 0.2f}, {4.7f, -2.2f}, {2.3f, -3}, {4.7f, -3.8f}};
        PointF poly2[8];
        for (int i = 0; i < 8; ++i) poly2[i] = PointF(X(b[i][0]), Y(b[i][1]));
        g.FillPolygon(&br, poly2, 8);
        break;
    }
    case 2: { // 设计：调色盘
        g.DrawEllipse(&p, X(-9), Y(-7.5f), 18 * u, 15 * u);
        FillCircle(g, X(-3.6f), Y(-2.6f), 1.6f * u, col);
        FillCircle(g, X(2.6f), Y(-4.0f), 1.6f * u, col);
        FillCircle(g, X(4.2f), Y(2.0f), 1.6f * u, col);
        FillCircle(g, X(-2.0f), Y(3.6f), 1.6f * u, col);
        break;
    }
    case 3: { // 影视：播放
        g.DrawEllipse(&p, X(-9), Y(-9), 18 * u, 18 * u);
        PointF tri[3] = {PointF(X(-3.2f), Y(-5)), PointF(X(6.6f), Y(0)), PointF(X(-3.2f), Y(5))};
        g.FillPolygon(&br, tri, 3);
        break;
    }
    case 4: // 程序：代码
        g.DrawLine(&p, X(-4), Y(-5), X(-9), Y(0));
        g.DrawLine(&p, X(-9), Y(0), X(-4), Y(5));
        g.DrawLine(&p, X(4), Y(-5), X(9), Y(0));
        g.DrawLine(&p, X(9), Y(0), X(4), Y(5));
        g.DrawLine(&p, X(2.2f), Y(-7), X(-2.2f), Y(7));
        break;
    case 5: { // 购物：购物车
        g.DrawLine(&p, X(-9), Y(-7), X(-6), Y(-7));
        g.DrawLine(&p, X(-6), Y(-7), X(-3.5f), Y(3));
        g.DrawLine(&p, X(-3.5f), Y(3), X(6), Y(3));
        g.DrawLine(&p, X(6), Y(3), X(8), Y(-4));
        g.DrawLine(&p, X(8), Y(-4), X(-4.5f), Y(-4));
        FillCircle(g, X(-2.0f), Y(7), 1.8f * u, col);
        FillCircle(g, X(5.0f), Y(7), 1.8f * u, col);
        break;
    }
    case 6: { // 音乐：音符
        g.DrawLine(&p, X(-2), Y(6), X(-2), Y(-6));
        g.DrawLine(&p, X(-2), Y(-6), X(7), Y(-8));
        g.DrawLine(&p, X(7), Y(-8), X(7), Y(4));
        FillCircle(g, X(-4.5f), Y(6.5f), 2.8f * u, col);
        FillCircle(g, X(4.5f), Y(4.5f), 2.8f * u, col);
        break;
    }
    case 7: { // 游戏：手柄
        GraphicsPath gp;
        RoundPath(gp, X(-9), Y(-5.5f), 18 * u, 11 * u, 5.5f * u);
        g.DrawPath(&p, &gp);
        g.DrawLine(&p, X(-6), Y(0), X(-2), Y(0));
        g.DrawLine(&p, X(-4), Y(-2), X(-4), Y(2));
        FillCircle(g, X(3.0f), Y(-1.2f), 1.3f * u, col);
        FillCircle(g, X(5.6f), Y(1.2f), 1.3f * u, col);
        break;
    }
    case 8: { // 广告：喇叭
        PointF horn[4] = {PointF(X(-6), Y(-2.5f)), PointF(X(6), Y(-7)), PointF(X(6), Y(7)), PointF(X(-6), Y(2.5f))};
        g.DrawPolygon(&p, horn, 4);
        g.DrawLine(&p, X(-6), Y(-2.5f), X(-6), Y(2.5f));
        g.DrawLine(&p, X(-3), Y(3), X(-4.5f), Y(7));
        g.DrawArc(&p, X(7), Y(-4.5f), 6 * u, 9 * u, -60.0f, 120.0f);
        break;
    }
    case 9: // 网络：地球
        g.DrawEllipse(&p, X(-9), Y(-9), 18 * u, 18 * u);
        g.DrawEllipse(&p, X(-4.5f), Y(-9), 9 * u, 18 * u);
        g.DrawLine(&p, X(-9), Y(0), X(9), Y(0));
        g.DrawLine(&p, X(-6.5f), Y(-5), X(6.5f), Y(-5));
        g.DrawLine(&p, X(-6.5f), Y(5), X(6.5f), Y(5));
        break;
    default: { // 自定义分类：五角星
        PointF pts[10];
        for (int i = 0; i < 10; ++i) {
            float ang = -3.14159265f / 2.0f + i * 3.14159265f / 5.0f;
            float r = (i % 2 == 0) ? 9.0f : 4.0f;
            pts[i] = PointF(X(cosf(ang) * r), Y(sinf(ang) * r));
        }
        g.FillPolygon(&br, pts, 10);
        break;
    }
    }
}

void PaintNav(Graphics& g) {
    // 1. 白色毛玻璃卡片底（更通透，透出桌面）
    float rad = 12.0f;
    GraphicsPath card;
    RoundPath(card, 0.5f, 0.5f, (float)g_w - 1.0f, (float)g_h - 1.0f, rad);
    {
        LinearGradientBrush lg(PointF(0, 0), PointF((float)g_w, (float)g_h),
                               C(108, 250, 252, 255), C(70, 238, 243, 252));
        g.FillPath(&lg, &card);
        LinearGradientBrush sheen(PointF(0, 0), PointF((float)g_w, (float)g_h),
                                  C(64, 255, 255, 255), C(4, 255, 255, 255));
        g.FillPath(&sheen, &card);
        g.SetClip(&card);
        DrawGlow(g, (float)g_w - 40.0f, -20.0f, (float)g_w * 0.62f, C(40, 120, 160, 255));
        DrawGlow(g, -30.0f, (float)g_h + 20.0f, (float)g_w * 0.55f, C(26, 90, 150, 255));
        g.ResetClip();
    }
    StrokeRound(g, 0.5f, 0.5f, (float)g_w - 1.0f, (float)g_h - 1.0f, rad, C(72, 48, 62, 96), 1.0f);
    StrokeRound(g, 1.5f, 1.5f, (float)g_w - 3.0f, (float)g_h - 3.0f, rad - 1.0f, C(160, 255, 255, 255), 1.0f);

    // 2. 左侧分类栏：浅色半透明圆角窄条，图标只放在框内，分类文字在框外右侧
    float railH = (float)(g_h - 32);
    FillRound(g, (float)kRailX, (float)kRailY, (float)kRailW, railH, 22, C(170, 236, 241, 250));
    // 顶部柔光
    {
        float bx0 = (float)kRailX, by0 = (float)kRailY;
        LinearGradientBrush railSheen(PointF(bx0, by0), PointF(bx0 + kRailW, by0 + 180.0f),
                                      C(110, 255, 255, 255), C(0, 255, 255, 255));
        GraphicsPath rp;
        RoundPath(rp, (float)kRailX, (float)kRailY, (float)kRailW, 200.0f, 22);
        g.SetClip(&rp);
        g.FillRectangle(&railSheen, bx0, by0, (float)kRailW, 200.0f);
        g.ResetClip();
    }
    StrokeRound(g, kRailX + 0.5f, kRailY + 0.5f, kRailW - 1.0f, railH - 1.0f, 22, C(120, 255, 255, 255));
    int ss = SideStart();
    float pitch = SidePitch();
    for (int i = 0; i < (int)g_cats.size(); ++i) {
        int top = ss + (int)(i * pitch);
        bool act = (i == g_cat), hov = (i == g_hotSide);
        float bx = (float)(kRailX + kRailPadX);
        float by = top + (kRowH - kIconSide) / 2.0f;
        // 图标底：浅色栏上选中为白色浮起方块，悬停/默认很淡
        if (act) {
            DrawGlow(g, bx + kIconSide * 0.5f, by + kIconSide * 0.5f, 26, C(64, 90, 150, 255));
            FillRoundGrad(g, bx, by, (float)kIconSide, (float)kIconSide, 12,
                          C(248, 255, 255, 255), C(214, 234, 244, 255));
            StrokeRound(g, bx + 0.5f, by + 0.5f, kIconSide - 1.0f, kIconSide - 1.0f, 12, C(190, 255, 255, 255));
        } else if (hov) {
            FillRound(g, bx, by, (float)kIconSide, (float)kIconSide, 12, C(150, 255, 255, 255));
        } else {
            FillRound(g, bx, by, (float)kIconSide, (float)kIconSide, 12, C(40, 255, 255, 255));
        }
        Color ic = act ? C(255, 34, 100, 214) : (hov ? C(255, 30, 92, 170) : C(242, 58, 74, 104));
        DrawCatIcon(g, g_cats[i].icon, bx + kIconSide * 0.5f, by + kIconSide * 0.5f, 22.5f, ic);
        // 分类文字：完全在深色框外面，选中为蓝色加粗
        const float tx = kRailX + kRailW + 8.0f;
        const float tw = 72.0f;
        if (tw > 8.0f) {
            Color tc = act ? C(255, 34, 100, 214) : (hov ? C(255, 22, 34, 58) : C(250, 40, 54, 82));
            FontStyle fs = act ? FontStyleBold : FontStyleRegular;
            // 加一圈很淡的白色描边，透出桌面背景时也清晰
            Color halo(190, 255, 255, 255);
            TextIn(g, g_cats[i].name, RectF(tx - 1.0f, (float)top, tw, (float)kRowH), 15.0f, halo, fs, 0, 1);
            TextIn(g, g_cats[i].name, RectF(tx + 1.0f, (float)top, tw, (float)kRowH), 15.0f, halo, fs, 0, 1);
            TextIn(g, g_cats[i].name, RectF(tx, (float)top - 1.0f, tw, (float)kRowH), 15.0f, halo, fs, 0, 1);
            TextIn(g, g_cats[i].name, RectF(tx, (float)top + 1.0f, tw, (float)kRowH), 15.0f, halo, fs, 0, 1);
            TextIn(g, g_cats[i].name, RectF(tx, (float)top, tw, (float)kRowH), 15.0f, tc, fs, 0, 1);
        }
    }
    // 侧栏底部「+ 新建分类」：圆形描边加号
    {
        RECT ar;
        if (SideAddRect(ar)) {
            float cx = (ar.left + ar.right) / 2.0f, cy = (ar.top + ar.bottom) / 2.0f;
            FillCircle(g, cx, cy, 17.0f, g_hotSideAdd ? C(160, 255, 255, 255) : C(60, 255, 255, 255));
            Pen ring(g_hotSideAdd ? C(255, 34, 100, 214) : C(180, 112, 130, 164), 1.4f);
            g.DrawEllipse(&ring, cx - 16.3f, cy - 16.3f, 32.6f, 32.6f);
            Pen pp(g_hotSideAdd ? C(255, 34, 100, 214) : C(220, 92, 110, 146), 2.0f);
            pp.SetStartCap(LineCapRound);
            pp.SetEndCap(LineCapRound);
            g.DrawLine(&pp, cx - 6.0f, cy, cx + 6.0f, cy);
            g.DrawLine(&pp, cx, cy - 6.0f, cx, cy + 6.0f);
        }
    }

    // 3. 固定按钮 + 关闭按钮
    {
        // 固定图钉
        float px = (float)(g_w - 64), py = 30.0f;
        if (g_pinned) {
            DrawGlow(g, px, py, 24.0f, C(92, 90, 150, 255));
            FillCircleGrad(g, px, py, 14, C(255, 84, 144, 255), C(255, 42, 104, 226));
        } else {
            FillCircle(g, px, py, 14, g_hotPin ? C(210, 82, 152, 226) : C(62, 90, 104, 136));
        }
        Pen pp(C(255, 255, 255, 255), 1.7f);
        pp.SetStartCap(LineCapRound);
        pp.SetEndCap(LineCapRound);
        if (g_pinned) {
            FillCircle(g, px, py - 3.6f, 4.0f, C(255, 255, 255, 255));
            g.DrawLine(&pp, px - 2.4f, py + 0.2f, px + 2.4f, py + 0.2f);
            g.DrawLine(&pp, px, py + 1.0f, px, py + 7.0f);
        } else {
            g.DrawEllipse(&pp, px - 3.8f, py - 7.4f, 7.6f, 7.6f);
            g.DrawLine(&pp, px - 2.4f, py + 0.6f, px + 2.4f, py + 0.6f);
            g.DrawLine(&pp, px, py + 1.2f, px, py + 7.0f);
        }
        // 关闭
        float cx = (float)(g_w - 32), cy = 30.0f;
        FillCircle(g, cx, cy, 14, g_hotClose ? C(236, 226, 60, 70) : C(62, 90, 104, 136));
        Pen pen(C(255, 255, 255, 255), 1.8f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        g.DrawLine(&pen, cx - 5, cy - 5, cx + 5, cy + 5);
        g.DrawLine(&pen, cx + 5, cy - 5, cx - 5, cy + 5);
    }

    // 4. 搜索框（白底圆角，EDIT 宿主窗口覆盖在内）
    {
        int sw = SearchW();
        float sx = (float)SearchX(), sy = (float)kSearchY;
        DrawGlow(g, sx + sw / 2.0f, sy + kSearchH / 2.0f + 4.0f, sw * 0.46f, C(44, 80, 110, 170));
        FillRoundGrad(g, sx, sy, (float)sw, (float)kSearchH, kSearchH / 2.0f, C(255, 255, 255, 252), C(244, 247, 252, 252));
        StrokeRound(g, sx + 0.5f, sy + 0.5f, (float)sw - 1.0f, (float)kSearchH - 1.0f, kSearchH / 2.0f,
                    g_hotSearch ? C(255, 110, 150, 226) : C(150, 150, 172, 200), 1.2f);
        const SearchEngine& eng = Engines()[g_engine];
        FillCircleGrad(g, sx + 28, sy + kSearchH / 2.0f, 14,
                       C(255, eng.r + 30, eng.g + 30, eng.b + 20), C(255, eng.r, eng.g, eng.b));
        const float gpx = (wcslen(eng.glyph) >= 3) ? 9.0f : 13.0f;
        TextIn(g, eng.glyph, RectF(sx + 14, sy + kSearchH / 2.0f - 11.0f, 28, 22), gpx,
               C(255, 255, 255, 255), FontStyleBold, 1, 1);
        // 小三角提示可切换搜索引擎
        {
            Pen cp(C(g_hotSearchIcon || g_engineMenu ? 255 : 175, 90, 104, 128), 1.6f);
            cp.SetStartCap(LineCapRound);
            cp.SetEndCap(LineCapRound);
            g.DrawLine(&cp, sx + 43.0f, sy + kSearchH / 2.0f - 2.0f, sx + 46.5f, sy + kSearchH / 2.0f + 1.8f);
            g.DrawLine(&cp, sx + 50.0f, sy + kSearchH / 2.0f - 2.0f, sx + 46.5f, sy + kSearchH / 2.0f + 1.8f);
        }
    }

    // 5. 站点网格
    {
        std::vector<int> ids = CatItems(g_cat);
        int n = (int)ids.size();
        int cols = GridCols();
        int gy = GridY0();
        for (int i = 0; i <= n; ++i) {
            int tx = kGridX0 + (i % cols) * kTileW;
            int ty = gy + (i / cols) * kTileH;
            float cx = tx + kTileW / 2.0f;
            float ix = cx - kIcon / 2.0f, iy = (float)ty + 4.0f;
            bool hov = (i == g_hotTile);
            if (i < n) {
                const Item& it = g_items[ids[i]];
                if (hov) {
                    DrawGlow(g, cx, iy + kIcon / 2.0f, 58.0f, C(60, 110, 150, 255));
                    FillRound(g, ix - 6, iy - 6, (float)kIcon + 12.0f, (float)kIcon + 12.0f, 25, C(46, 130, 170, 255));
                }
                FillRound(g, ix, iy + 4, (float)kIcon, (float)kIcon, 18, C(46, 40, 60, 100));
                Bitmap* fav = nullptr;
                {
                    std::wstring dom = DomainOf(it.url);
                    auto fnd = g_icMap.find(dom);
                    if (fnd != g_icMap.end()) fav = fnd->second;
                }
                if (fav && fav->GetWidth() > 0 && fav->GetHeight() > 0) {
                    // 真实网站图标：白色圆角玻璃底 + 居中图标
                    FillRoundGrad(g, ix, iy, (float)kIcon, (float)kIcon, 18, C(255, 255, 255, 252), C(236, 240, 247, 250));
                    StrokeRound(g, ix + 0.5f, iy + 0.5f, (float)kIcon - 1.0f, (float)kIcon - 1.0f, 18, C(146, 150, 170, 200), 1.0f);
                    float bw = (float)fav->GetWidth(), bh = (float)fav->GetHeight();
                    float box = 38.0f;
                    float sc = box / std::max(bw, bh);
                    float dw = bw * sc, dh = bh * sc;
                    float dx = ix + (kIcon - dw) / 2.0f, dy = iy + (kIcon - dh) / 2.0f;
                    InterpolationMode oldMode = g.GetInterpolationMode();
                    g.SetInterpolationMode(std::max(bw, bh) <= 24.0f ? InterpolationModeNearestNeighbor : InterpolationModeHighQualityBicubic);
                    g.DrawImage(fav, RectF(dx, dy, dw, dh), 0.0f, 0.0f, bw, bh, UnitPixel);
                    g.SetInterpolationMode(oldMode);
                } else {
                    // 未取到图标：品牌色字标兜底
                    FillRoundGrad(g, ix, iy, (float)kIcon, (float)kIcon, 18, Lighten(it.col, 0.26f), it.col);
                    FillRound(g, ix + 1, iy + 1, (float)kIcon - 2.0f, kIcon * 0.46f, 17, C(46, 255, 255, 255));
                    StrokeRound(g, ix + 0.5f, iy + 0.5f, (float)kIcon - 1.0f, (float)kIcon - 1.0f, 18, C(96, 255, 255, 255));
                    float gpx = it.glyph.size() <= 1 ? 29.0f : (it.glyph.size() == 2 ? 23.0f : 17.0f);
                    TextIn(g, it.glyph, RectF(ix, iy + 1.5f, (float)kIcon, (float)kIcon), gpx, C(90, 0, 0, 0), FontStyleBold, 1, 1);
                    TextIn(g, it.glyph, RectF(ix, iy, (float)kIcon, (float)kIcon), gpx, C(255, 255, 255, 255), FontStyleBold, 1, 1);
                }
                TextIn(g, it.name, RectF((float)tx, (float)ty + 74, (float)kTileW, 22), 13.5f,
                       hov ? C(255, 30, 84, 198) : C(255, 48, 58, 82), FontStyleRegular, 1, 0);
            } else {
                // 添加按钮
                if (hov) {
                    DrawGlow(g, cx, iy + kIcon / 2.0f, 56.0f, C(56, 110, 150, 255));
                    FillRound(g, ix, iy, (float)kIcon, (float)kIcon, 18, C(44, 110, 150, 255));
                }
                GraphicsPath p;
                RoundPath(p, ix + 1, iy + 1, (float)kIcon - 2.0f, (float)kIcon - 2.0f, 17);
                Pen pen(hov ? C(225, 56, 100, 190) : C(160, 110, 130, 172), 2.0f);
                pen.SetDashStyle(DashStyleDash);
                g.DrawPath(&pen, &p);
                Pen pp(hov ? C(255, 56, 100, 190) : C(230, 110, 130, 172), 2.6f);
                pp.SetStartCap(LineCapRound);
                pp.SetEndCap(LineCapRound);
                g.DrawLine(&pp, cx - 11, iy + kIcon / 2.0f, cx + 11, iy + kIcon / 2.0f);
                g.DrawLine(&pp, cx, iy + kIcon / 2.0f - 11, cx, iy + kIcon / 2.0f + 11);
                TextIn(g, Tr(L"添加", L"Add"), RectF((float)tx, (float)ty + 74, (float)kTileW, 22), 13.5f,
                       hov ? C(255, 30, 84, 198) : C(255, 76, 90, 122), FontStyleRegular, 1, 0);
            }
        }
    }

    // 5.5 搜索引擎下拉列表（点搜索框左侧圆形图标展开）
    if (g_engineMenu) {
        const float mx0 = (float)EngineMenuX(), my0 = (float)EngineMenuY();
        const float mw = (float)EngineMenuW(), mh = (float)EngineMenuH();
        // 阴影 + 白底圆角卡片
        FillRound(g, mx0, my0 + 4.0f, mw, mh, 16, C(46, 20, 34, 60));
        FillRoundGrad(g, mx0, my0, mw, mh, 16, C(252, 255, 255, 255), C(248, 246, 251, 255));
        StrokeRound(g, mx0 + 0.5f, my0 + 0.5f, mw - 1.0f, mh - 1.0f, 16, C(190, 160, 172, 210), 1.0f);
        for (int i = 0; i < EngineCount(); ++i) {
            const SearchEngine& e = Engines()[i];
            float iy = my0 + 6.0f + i * (float)EngineItemH();
            const bool cur = (i == g_engine), hov = (i == g_hotEngine);
            if (cur || hov)
                FillRound(g, mx0 + 6.0f, iy + 2.0f, mw - 12.0f, (float)EngineItemH() - 4.0f, 11,
                          cur ? C(58, 86, 156, 244) : C(40, 90, 104, 132));
            float cy = iy + EngineItemH() * 0.5f;
            FillCircleGrad(g, mx0 + 27.0f, cy, 12.0f,
                           C(255, e.r + 34, e.g + 34, e.b + 24), C(255, e.r, e.g, e.b));
            const float gpx = wcslen(e.glyph) >= 3 ? 8.0f : 11.0f;
            TextIn(g, e.glyph, RectF(mx0 + 15.0f, cy - 10.0f, 24.0f, 20.0f), gpx,
                   C(255, 255, 255, 255), FontStyleBold, 1, 1);
            TextIn(g, e.name, RectF(mx0 + 48.0f, iy, 70.0f, (float)EngineItemH()), 14.0f,
                   cur ? C(255, 36, 96, 214) : C(240, 40, 54, 82), cur ? FontStyleBold : FontStyleRegular, 0, 1);
            if (cur)
                TextIn(g, L"✓", RectF(mx0 + mw - 36.0f, iy, 24.0f, (float)EngineItemH()), 13.0f,
                       C(255, 36, 96, 214), FontStyleBold, 1, 1);
        }
    }

    // 6. 右下角缩放 grip
    DrawGrip(g, g_hotGrip || g_resizing);
}

void PaintNavWindow() {
    if (!g_hwnd || g_w <= 0 || g_h <= 0) return;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_w;
    bi.bmiHeader.biHeight = -g_h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.Clear(Color(0, 0, 0, 0));
            PaintNav(g);
        }
        POINT ptSrc = {0, 0};
        SIZE sz = {g_w, g_h};
        BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        // pptDst 传 nullptr：保持窗口当前位置（窗口可被拖动）
        UpdateLayeredWindow(g_hwnd, screen, nullptr, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);
}

// ---------------------------------------------------------------- 自定义站点存储
void AppendIni(const Item& it) {
    if (g_iniPath.empty()) return;
    std::wstring line = std::to_wstring(it.cat) + L"|" + it.name + L"|" + it.url + L"\r\n";
    std::string u8 = WideToUtf8(line);
    HANDLE f = CreateFileW(g_iniPath.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        WriteFile(f, u8.data(), (DWORD)u8.size(), &wr, nullptr);
        CloseHandle(f);
    }
}

void RewriteIni() {
    if (g_iniPath.empty()) return;
    std::string all;
    // 分类（名称+图标）持久化，使新增/修改的分类在重启后保留
    for (int i = 0; i < (int)g_cats.size(); ++i) {
        std::wstring cl = L"cat|" + std::to_wstring(i) + L"|" + g_cats[i].name + L"|" +
                          std::to_wstring(g_cats[i].icon) + L"\r\n";
        all += WideToUtf8(cl);
    }
    for (const Item& it : g_items) {
        if (!it.custom) continue;
        std::wstring line = std::to_wstring(it.cat) + L"|" + it.name + L"|" + it.url + L"\r\n";
        all += WideToUtf8(line);
    }
    {
        std::wstring geo = L"geo|" + std::to_wstring(g_wx) + L"|" + std::to_wstring(g_wy) + L"|" +
                           std::to_wstring(g_w) + L"|" + std::to_wstring(g_h) + L"\r\n";
        all += WideToUtf8(geo);
        std::wstring dockl = L"dock|" + std::to_wstring(g_pinned ? 1 : 0) + L"\r\n";
        all += WideToUtf8(dockl);
        std::wstring maxl = L"max|" + std::to_wstring(g_browserMax ? 1 : 0) + L"\r\n";
        all += WideToUtf8(maxl);
    }
    HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f != INVALID_HANDLE_VALUE) {
        DWORD wr = 0;
        if (!all.empty()) WriteFile(f, all.data(), (DWORD)all.size(), &wr, nullptr);
        CloseHandle(f);
    }
}

void SaveGeo() {
    RewriteIni();
}

// 内置分类在中文 / 英文下的默认名：用于判断 nav.ini 里保存的分类名是「默认名」还是用户改过的名字
static bool IsBuiltinCatName(int idx, const std::wstring& nm) {
    static const wchar_t* zh[10] = { L"主页", L"AI工具", L"设计", L"影视", L"程序", L"购物", L"音乐", L"游戏", L"广告", L"网络" };
    static const wchar_t* en[10] = { L"Home", L"AI", L"Design", L"Video", L"Dev", L"Shop", L"Music", L"Games", L"Social", L"Tools" };
    if (idx < 0 || idx >= 10) return false;
    return nm == zh[idx] || nm == en[idx];
}

void LoadIni() {
    if (g_iniPath.empty()) return;
    HANDLE f = CreateFileW(g_iniPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD sz = GetFileSize(f, nullptr);
    if (sz == INVALID_FILE_SIZE || sz > 1024 * 256) { CloseHandle(f); return; }
    std::string buf(sz, 0);
    DWORD rd = 0;
    ReadFile(f, &buf[0], sz, &rd, nullptr);
    CloseHandle(f);
    buf.resize(rd);
    // 去掉 UTF-8 BOM
    if (buf.size() >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB && (unsigned char)buf[2] == 0xBF)
        buf.erase(0, 3);
    std::wstring all = Utf8ToWide(buf);
    size_t pos = 0;
    while (pos <= all.size()) {
        size_t nl = all.find(L'\n', pos);
        std::wstring line = (nl == std::wstring::npos) ? all.substr(pos) : all.substr(pos, nl - pos);
        pos = (nl == std::wstring::npos) ? all.size() + 1 : nl + 1;
        line = Trim(line);
        if (line.empty()) continue;
        if (line.rfind(L"dock|", 0) == 0) {
            g_pinned = _wtoi(line.substr(5).c_str()) != 0;
            continue;
        }
        if (line.rfind(L"max|", 0) == 0) {
            g_browserMax = _wtoi(line.substr(4).c_str()) != 0;
            continue;
        }
        if (line.rfind(L"cat|", 0) == 0) {
            // cat|idx|名称|图标id
            std::vector<std::wstring> parts;
            size_t st = 4;
            while (true) {
                size_t q = line.find(L'|', st);
                if (q == std::wstring::npos) { parts.push_back(line.substr(st)); break; }
                parts.push_back(line.substr(st, q - st));
                st = q + 1;
            }
            if (parts.size() >= 3) {
                int idx = _wtoi(parts[0].c_str());
                std::wstring nm = Trim(parts[1]);
                int ic = _wtoi(parts[2].c_str());
                if (ic < 0 || ic > 10) ic = 10;
                if (!nm.empty() && idx >= 0 && idx <= 20) {
                    if (idx < (int)g_cats.size()) {
                        if (idx < 10 && IsBuiltinCatName(idx, nm)) continue;   // 旧语言默认名不覆盖当前语言默认名
                        g_cats[idx].name = nm;
                        g_cats[idx].glyph = MakeGlyph(nm);
                        g_cats[idx].icon = ic;
                    } else if (idx == (int)g_cats.size() && idx < 16) {
                        Cat c;
                        c.name = nm;
                        c.glyph = MakeGlyph(nm);
                        c.icon = ic;
                        g_cats.push_back(c);
                    }
                }
            }
            continue;
        }
        if (line.rfind(L"geo|", 0) == 0) {
            // geo|x|y|w|h
            std::vector<std::wstring> parts;
            size_t st = 0;
            while (true) {
                size_t q = line.find(L'|', st);
                if (q == std::wstring::npos) { parts.push_back(line.substr(st)); break; }
                parts.push_back(line.substr(st, q - st));
                st = q + 1;
            }
            if (parts.size() >= 5) {
                g_wx = _wtoi(parts[1].c_str());
                g_wy = _wtoi(parts[2].c_str());
                g_w = _wtoi(parts[3].c_str());
                g_h = _wtoi(parts[4].c_str());
                if (g_w >= 400 && g_h >= 300) g_geoLoaded = true;
            }
            continue;
        }
        size_t p1 = line.find(L'|');
        if (p1 == std::wstring::npos) continue;
        size_t p2 = line.find(L'|', p1 + 1);
        if (p2 == std::wstring::npos) continue;
        int cat = _wtoi(line.substr(0, p1).c_str());
        if (cat < 0 || cat >= (int)g_cats.size()) continue;
        std::wstring name = Trim(line.substr(p1 + 1, p2 - p1 - 1));
        std::wstring url = Trim(line.substr(p2 + 1));
        if (name.empty() || url.empty()) continue;
        Item it;
        it.name = name;
        it.url = url;
        // 字形：取名称首字符
        it.glyph = name.substr(0, 1);
        it.col = C(255, 82, 128, 224);
        it.custom = true;
        it.cat = cat;
        g_items.push_back(it);
    }
}

// ---------------------------------------------------------------- 默认站点
std::wstring MakeGlyph(const std::wstring& name) {
    if (name.empty()) return L"?";
    wchar_t c0 = name[0];
    if (c0 < 128) {
        std::wstring up;
        for (size_t i = 0; i < name.size() && up.size() < 2; ++i) {
            wchar_t ch = name[i];
            if ((ch >= L'a' && ch <= L'z') || (ch >= L'A' && ch <= L'Z') || (ch >= L'0' && ch <= L'9'))
                up.push_back((wchar_t)towupper(ch));
        }
        return up.empty() ? L"W" : up;
    }
    return name.substr(0, 1);
}

Color PaletteColor(const std::wstring& name) {
    static const Color pal[] = {
        C(255, 76, 132, 240), C(255, 255, 112, 67), C(255, 56, 160, 120), C(255, 138, 96, 232),
        C(255, 238, 160, 62), C(255, 232, 78, 120), C(255, 64, 152, 214), C(255, 110, 178, 92),
        C(255, 232, 102, 172), C(255, 84, 110, 238),
    };
    unsigned h = 5381;
    for (wchar_t c : name) h = h * 33 + (unsigned)c;
    int idx = (int)(h % (sizeof(pal) / sizeof(pal[0])));
    return pal[idx];
}

void BuildDefaults() {
    auto add = [](int cat, const wchar_t* name, const wchar_t* url, const wchar_t* glyph, int r, int g, int b) {
        Item it;
        it.name = name; it.url = url; it.glyph = glyph; it.col = C(255, r, g, b); it.custom = false; it.cat = cat;
        g_items.push_back(it);
    };
    if (UiIsEN()) {
        // 英文界面：推荐英文常用网址（10 个分类 × 8 个站点）
        g_cats = {
            {L"Home", L"H", 0}, {L"AI", L"AI", 1}, {L"Design", L"D", 2}, {L"Video", L"V", 3}, {L"Dev", L"C", 4},
            {L"Shop", L"S", 5}, {L"Music", L"M", 6}, {L"Games", L"G", 7}, {L"Social", L"@", 8}, {L"Tools", L"T", 9},
        };
        // 0 Home
        add(0, L"Google",    L"https://www.google.com",    L"G",  66, 133, 244);
        add(0, L"YouTube",   L"https://www.youtube.com",   L"YT", 255, 0, 0);
        add(0, L"Gmail",     L"https://mail.google.com",   L"M",  234, 67, 53);
        add(0, L"Wikipedia", L"https://www.wikipedia.org", L"W",  60, 64, 72);
        add(0, L"Reddit",    L"https://www.reddit.com",    L"R",  255, 69, 0);
        add(0, L"X",         L"https://x.com",             L"X",  20, 22, 28);
        add(0, L"Amazon",    L"https://www.amazon.com",    L"A",  255, 153, 0);
        add(0, L"Netflix",   L"https://www.netflix.com",   L"N",  229, 9, 20);
        // 1 AI
        add(1, L"ChatGPT",     L"https://chatgpt.com",           L"GPT", 16, 163, 127);
        add(1, L"Claude",      L"https://claude.ai",             L"CL",  217, 119, 87);
        add(1, L"Gemini",      L"https://gemini.google.com",     L"GM",  66, 133, 244);
        add(1, L"Perplexity",  L"https://www.perplexity.ai",     L"PX",  32, 148, 148);
        add(1, L"Midjourney",  L"https://www.midjourney.com",    L"MJ",  40, 40, 60);
        add(1, L"Grok",        L"https://grok.com",              L"GK",  20, 22, 28);
        add(1, L"Copilot",     L"https://copilot.microsoft.com", L"CP",  0, 120, 212);
        add(1, L"HuggingFace", L"https://huggingface.co",        L"HF",  255, 196, 32);
        // 2 Design
        add(2, L"Figma",    L"https://www.figma.com", L"F",  162, 89, 255);
        add(2, L"Canva",    L"https://www.canva.com", L"C",  0, 196, 204);
        add(2, L"Dribbble", L"https://dribbble.com",  L"D",  234, 76, 137);
        add(2, L"Behance",  L"https://www.behance.net", L"B", 23, 110, 255);
        add(2, L"Unsplash", L"https://unsplash.com",  L"U",  20, 22, 28);
        add(2, L"Pexels",   L"https://www.pexels.com", L"PX", 5, 160, 129);
        add(2, L"Adobe CC", L"https://www.adobe.com/creativecloud.html", L"Ad", 250, 0, 0);
        add(2, L"Framer",   L"https://www.framer.com", L"FR", 0, 90, 255);
        // 3 Video
        add(3, L"YouTube",     L"https://www.youtube.com",  L"YT", 255, 0, 0);
        add(3, L"Netflix",     L"https://www.netflix.com",  L"N",  229, 9, 20);
        add(3, L"Twitch",      L"https://www.twitch.tv",    L"TW", 145, 70, 255);
        add(3, L"Disney+",     L"https://www.disneyplus.com", L"D+", 17, 60, 207);
        add(3, L"Hulu",        L"https://www.hulu.com",     L"H",  28, 180, 92);
        add(3, L"Prime Video", L"https://www.primevideo.com", L"PV", 0, 168, 225);
        add(3, L"Vimeo",       L"https://vimeo.com",        L"V",  26, 183, 234);
        add(3, L"IMDb",        L"https://www.imdb.com",     L"I",  245, 197, 24);
        // 4 Dev
        add(4, L"GitHub",         L"https://github.com",            L"GH", 36, 41, 47);
        add(4, L"Stack Overflow", L"https://stackoverflow.com",     L"SO", 244, 128, 36);
        add(4, L"MDN",            L"https://developer.mozilla.org", L"MD", 0, 0, 0);
        add(4, L"npm",            L"https://www.npmjs.com",         L"npm", 203, 56, 55);
        add(4, L"Docker",         L"https://hub.docker.com",        L"D",  28, 136, 226);
        add(4, L"Vercel",         L"https://vercel.com",            L"V",  20, 22, 28);
        add(4, L"Hacker News",    L"https://news.ycombinator.com",  L"HN", 255, 102, 0);
        add(4, L"LeetCode",       L"https://leetcode.com",          L"LC", 255, 161, 22);
        // 5 Shop
        add(5, L"Amazon",   L"https://www.amazon.com", L"A",  255, 153, 0);
        add(5, L"eBay",     L"https://www.ebay.com",   L"eB", 230, 50, 40);
        add(5, L"Walmart",  L"https://www.walmart.com", L"W", 0, 113, 206);
        add(5, L"Etsy",     L"https://www.etsy.com",   L"E",  241, 100, 35);
        add(5, L"Target",   L"https://www.target.com", L"T",  204, 0, 42);
        add(5, L"Best Buy", L"https://www.bestbuy.com", L"BB", 0, 70, 190);
        add(5, L"Alibaba",  L"https://www.alibaba.com", L"AL", 255, 106, 0);
        add(5, L"Temu",     L"https://www.temu.com",   L"TM", 251, 98, 44);
        // 6 Music
        add(6, L"Spotify",       L"https://open.spotify.com",   L"S",  30, 185, 84);
        add(6, L"Apple Music",   L"https://music.apple.com",    L"AM", 250, 45, 80);
        add(6, L"SoundCloud",    L"https://soundcloud.com",     L"SC", 255, 85, 0);
        add(6, L"YouTube Music", L"https://music.youtube.com",  L"YM", 255, 0, 0);
        add(6, L"Bandcamp",      L"https://bandcamp.com",       L"BC", 28, 160, 190);
        add(6, L"Tidal",         L"https://tidal.com",          L"TD", 20, 22, 28);
        add(6, L"Deezer",        L"https://www.deezer.com",     L"DZ", 160, 60, 220);
        add(6, L"Audible",       L"https://www.audible.com",    L"AU", 245, 140, 20);
        // 7 Games
        add(7, L"Steam",       L"https://store.steampowered.com", L"ST", 27, 60, 110);
        add(7, L"Epic Games",  L"https://store.epicgames.com",    L"EP", 44, 44, 52);
        add(7, L"IGN",         L"https://www.ign.com",            L"IGN", 191, 19, 19);
        add(7, L"GameSpot",    L"https://www.gamespot.com",       L"GS", 226, 34, 34);
        add(7, L"itch.io",     L"https://itch.io",                L"IT", 250, 92, 138);
        add(7, L"GOG",         L"https://www.gog.com",            L"GOG", 134, 60, 200);
        add(7, L"EA",          L"https://www.ea.com",             L"EA", 220, 30, 40);
        add(7, L"PlayStation", L"https://www.playstation.com",    L"PS", 0, 67, 156);
        // 8 Social
        add(8, L"X",         L"https://x.com",         L"X",  20, 22, 28);
        add(8, L"Reddit",    L"https://www.reddit.com", L"R", 255, 69, 0);
        add(8, L"Discord",   L"https://discord.com",   L"DC", 88, 101, 242);
        add(8, L"LinkedIn",  L"https://www.linkedin.com", L"IN", 10, 102, 194);
        add(8, L"Instagram", L"https://www.instagram.com", L"IG", 225, 48, 108);
        add(8, L"Facebook",  L"https://www.facebook.com", L"FB", 24, 119, 242);
        add(8, L"TikTok",    L"https://www.tiktok.com", L"TT", 24, 24, 28);
        add(8, L"Pinterest", L"https://www.pinterest.com", L"P", 230, 0, 35);
        // 9 Tools
        add(9, L"Speedtest",    L"https://www.speedtest.net",   L"SP", 30, 190, 110);
        add(9, L"Cloudflare",   L"https://www.cloudflare.com",  L"CF", 243, 128, 32);
        add(9, L"AWS",          L"https://aws.amazon.com",      L"AWS", 255, 153, 0);
        add(9, L"Google Cloud", L"https://cloud.google.com",    L"GC", 66, 133, 244);
        add(9, L"Azure",        L"https://azure.microsoft.com", L"AZ", 0, 120, 212);
        add(9, L"DigitalOcean", L"https://www.digitalocean.com", L"DO", 0, 105, 255);
        add(9, L"Archive.org",  L"https://archive.org",         L"AR", 54, 110, 90);
        add(9, L"DownDetector", L"https://downdetector.com",    L"DD", 232, 72, 44);
        return;
    }
    g_cats = {
        {L"主页", L"主", 0}, {L"AI工具", L"AI", 1}, {L"设计", L"设", 2}, {L"影视", L"影", 3}, {L"程序", L"码", 4},
        {L"购物", L"购", 5}, {L"音乐", L"乐", 6}, {L"游戏", L"游", 7}, {L"广告", L"广", 8}, {L"网络", L"网", 9},
    };
    // 0 主页
    add(0, L"今日头条", L"https://www.toutiao.com", L"头", 246, 72, 72);
    add(0, L"百度", L"https://www.baidu.com", L"百", 41, 103, 255);
    add(0, L"抖音", L"https://www.douyin.com", L"抖", 28, 28, 34);
    add(0, L"淘宝", L"https://www.taobao.com", L"淘", 255, 102, 0);
    add(0, L"小红书", L"https://www.xiaohongshu.com", L"红", 255, 40, 70);
    add(0, L"京东", L"https://www.jd.com", L"京", 224, 36, 46);
    add(0, L"哔哩哔哩", L"https://www.bilibili.com", L"B", 251, 114, 153);
    add(0, L"微博", L"https://weibo.com", L"微", 230, 22, 45);
    add(0, L"知乎", L"https://www.zhihu.com", L"知", 0, 106, 255);
    add(0, L"腾讯视频", L"https://v.qq.com", L"腾", 16, 166, 250);
    add(0, L"爱奇艺", L"https://www.iqiyi.com", L"爱", 0, 190, 60);
    add(0, L"网易新闻", L"https://www.163.com", L"易", 210, 30, 30);
    // 1 AI工具
    add(1, L"豆包", L"https://www.doubao.com", L"豆", 62, 110, 255);
    add(1, L"DeepSeek", L"https://chat.deepseek.com", L"DS", 76, 96, 255);
    add(1, L"KIMI", L"https://www.kimi.com", L"K", 42, 44, 60);
    add(1, L"通义千问", L"https://tongyi.aliyun.com", L"通", 104, 78, 240);
    add(1, L"文心一言", L"https://yiyan.baidu.com", L"文", 41, 103, 255);
    add(1, L"ChatGPT", L"https://chat.openai.com", L"G", 16, 163, 127);
    add(1, L"即梦", L"https://jimeng.jianying.com", L"即", 58, 62, 232);
    add(1, L"可灵", L"https://klingai.kuaishou.com", L"可", 255, 84, 44);
    // 2 设计
    add(2, L"站酷", L"https://www.zcool.com.cn", L"站", 255, 200, 32);
    add(2, L"花瓣", L"https://huaban.com", L"花", 232, 52, 100);
    add(2, L"即时设计", L"https://js.design", L"即", 64, 100, 255);
    add(2, L"Figma", L"https://www.figma.com", L"F", 162, 89, 255);
    add(2, L"Canva", L"https://www.canva.cn", L"可", 0, 196, 204);
    add(2, L"千图网", L"https://www.58pic.com", L"千", 255, 120, 34);
    add(2, L"包图网", L"https://ibaotu.com", L"包", 250, 78, 90);
    add(2, L"稿定设计", L"https://www.gaoding.com", L"稿", 44, 126, 255);
    // 3 影视
    add(3, L"腾讯视频", L"https://v.qq.com", L"腾", 16, 166, 250);
    add(3, L"爱奇艺", L"https://www.iqiyi.com", L"爱", 0, 190, 60);
    add(3, L"优酷", L"https://www.youku.com", L"优", 255, 58, 92);
    add(3, L"芒果TV", L"https://www.mgtv.com", L"芒", 255, 128, 0);
    add(3, L"哔哩哔哩", L"https://www.bilibili.com", L"B", 251, 114, 153);
    add(3, L"抖音", L"https://www.douyin.com", L"抖", 28, 28, 34);
    add(3, L"YouTube", L"https://www.youtube.com", L"Y", 255, 0, 0);
    add(3, L"TikTok", L"https://www.tiktok.com", L"T", 24, 24, 28);
    // 4 程序
    add(4, L"GitHub", L"https://github.com", L"GH", 36, 41, 47);
    add(4, L"Gitee", L"https://gitee.com", L"G", 200, 34, 46);
    add(4, L"CSDN", L"https://www.csdn.net", L"C", 220, 44, 44);
    add(4, L"掘金", L"https://juejin.cn", L"掘", 30, 110, 255);
    add(4, L"StackOverflow", L"https://stackoverflow.com", L"SO", 244, 128, 36);
    add(4, L"博客园", L"https://www.cnblogs.com", L"博", 60, 140, 90);
    add(4, L"npm", L"https://www.npmjs.com", L"npm", 203, 56, 55);
    add(4, L"Docker", L"https://hub.docker.com", L"D", 28, 136, 226);
    // 5 购物
    add(5, L"淘宝", L"https://www.taobao.com", L"淘", 255, 102, 0);
    add(5, L"天猫", L"https://www.tmall.com", L"猫", 226, 30, 40);
    add(5, L"京东", L"https://www.jd.com", L"京", 224, 36, 46);
    add(5, L"拼多多", L"https://www.pinduoduo.com", L"拼", 230, 44, 64);
    add(5, L"1688", L"https://www.1688.com", L"16", 255, 108, 0);
    add(5, L"小红书", L"https://www.xiaohongshu.com", L"红", 255, 40, 70);
    add(5, L"唯品会", L"https://www.vip.com", L"唯", 240, 70, 140);
    add(5, L"苏宁", L"https://www.suning.com", L"苏", 255, 200, 0);
    // 6 音乐
    add(6, L"网易云音乐", L"https://music.163.com", L"云", 216, 30, 34);
    add(6, L"QQ音乐", L"https://y.qq.com", L"Q", 40, 180, 90);
    add(6, L"酷狗音乐", L"https://www.kugou.com", L"酷", 40, 130, 255);
    add(6, L"酷我音乐", L"https://www.kuwo.cn", L"我", 255, 160, 0);
    add(6, L"咪咕音乐", L"https://music.migu.cn", L"咪", 226, 30, 90);
    add(6, L"Spotify", L"https://open.spotify.com", L"S", 30, 185, 84);
    add(6, L"喜马拉雅", L"https://www.ximalaya.com", L"喜", 255, 90, 0);
    add(6, L"汽水音乐", L"https://music.douyin.com", L"汽", 30, 190, 190);
    // 7 游戏
    add(7, L"Steam", L"https://store.steampowered.com", L"ST", 27, 60, 110);
    add(7, L"Epic", L"https://store.epicgames.com", L"EP", 44, 44, 52);
    add(7, L"原神", L"https://ys.mihoyo.com", L"原", 74, 110, 214);
    add(7, L"星穹铁道", L"https://sr.mihoyo.com", L"星", 84, 96, 178);
    add(7, L"WeGame", L"https://www.wegame.com.cn", L"W", 255, 140, 0);
    add(7, L"4399", L"https://www.4399.com", L"43", 255, 108, 34);
    add(7, L"TapTap", L"https://www.taptap.cn", L"T", 0, 196, 204);
    add(7, L"游民星空", L"https://www.gamersky.com", L"游", 44, 92, 190);
    // 8 广告
    add(8, L"巨量引擎", L"https://engine.oceanengine.com", L"巨", 38, 100, 240);
    add(8, L"腾讯广告", L"https://e.qq.com", L"腾", 16, 166, 250);
    add(8, L"百度营销", L"https://e.baidu.com", L"百", 41, 103, 255);
    add(8, L"阿里妈妈", L"https://www.alimama.com", L"阿", 255, 96, 0);
    add(8, L"小红书聚光", L"https://ad.xiaohongshu.com", L"聚", 255, 40, 70);
    add(8, L"抖音创作者", L"https://creator.douyin.com", L"创", 36, 36, 44);
    add(8, L"微信公众平台", L"https://mp.weixin.qq.com", L"公", 40, 178, 92);
    add(8, L"飞书", L"https://www.feishu.cn", L"飞", 64, 130, 255);
    // 9 网络
    add(9, L"七麦数据", L"https://www.qimai.cn", L"七", 255, 150, 30);
    add(9, L"阿里云", L"https://www.aliyun.com", L"阿", 255, 108, 0);
    add(9, L"腾讯云", L"https://cloud.tencent.com", L"云", 38, 122, 255);
    add(9, L"站长工具", L"https://tool.chinaz.com", L"站", 44, 130, 240);
    add(9, L"IP138", L"https://www.ip138.com", L"IP", 54, 154, 90);
    add(9, L"Speedtest", L"https://www.speedtest.net", L"SP", 30, 190, 110);
    add(9, L"小皮面板", L"https://www.xp.cn", L"皮", 250, 90, 60);
    add(9, L"网易邮箱", L"https://mail.163.com", L"邮", 210, 30, 30);
}

// ---------------------------------------------------------------- 内嵌浏览器视图（在导航面板内用系统自带 Edge WebView2 打开）
void SyncBrowserRect() {
    if (!navbrowser::IsOpen() || !g_hwnd) return;
    RECT rc = {};
    GetWindowRect(g_hwnd, &rc);
    navbrowser::SetRect(rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top);
}

void OpenUrlOrEmbedded(const std::wstring& url) {
    RECT rc = {};
    if (!g_hwnd || !GetWindowRect(g_hwnd, &rc)) { OpenUrl(url); return; }
    if (g_searchHost) ShowWindow(g_searchHost, SW_HIDE);
    std::wstring dataDir = g_cfgDir + L"\\webview2";
    if (!navbrowser::Open(g_hwnd, g_pinned, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, url, dataDir, g_browserMax)) {
        // 本机无 WebView2 运行时：回退系统默认浏览器
        LayoutSearch();
        OpenUrl(url);
    }
}

// ---------------------------------------------------------------- 搜索
void DoSearch() {
    wchar_t buf[512] = {0};
    if (g_search) GetWindowTextW(g_search, buf, 512);
    std::wstring q = Trim(buf);
    const SearchEngine& eng = Engines()[g_engine];
    std::wstring url = q.empty() ? std::wstring(eng.home) : (std::wstring(eng.query) + UrlEncodeUtf8(q));
    if (g_search) SetWindowTextW(g_search, L"");
    OpenUrlOrEmbedded(url);
}

// ---------------------------------------------------------------- 添加弹窗
void RefreshNav() {
    if (g_hwnd && IsWindowVisible(g_hwnd)) PaintNavWindow();
}

void CloseAddDialog() {
    if (g_dlg) { DestroyWindow(g_dlg); g_dlg = nullptr; g_dName = g_dUrl = nullptr; }
    if (g_hwnd) { SetForegroundWindow(g_hwnd); if (g_search) SetFocus(g_search); RefreshNav(); }
}

void AcceptAddDialog() {
    if (!g_dlg || !g_dName || !g_dUrl) return;
    wchar_t nb[128] = {0}, ub[512] = {0};
    GetWindowTextW(g_dName, nb, 128);
    GetWindowTextW(g_dUrl, ub, 512);
    std::wstring name = Trim(nb), url = Trim(ub);
    if (url.empty()) { SetFocus(g_dUrl); return; }
    if (name.empty()) name = url;
    if (url.find(L"://") == std::wstring::npos) {
        if (url.find(L'.') == std::wstring::npos) { SetFocus(g_dUrl); return; }
        url = L"https://" + url;
    }
    Item it;
    it.name = name;
    it.url = url;
    it.glyph = MakeGlyph(name);
    it.col = PaletteColor(name);
    it.custom = true;
    it.cat = g_cat;
    g_items.push_back(it);
    AppendIni(it);
    CloseAddDialog();
}

// EDIT 占位提示：系统未启用视觉样式时 EM_SETCUEBANNER 不生效，EDIT 自绘文本后再叠画占位（同 search.cpp）
void DrawCueEdit(HWND h, const wchar_t* cue) {
    if (GetWindowTextLengthW(h) != 0) return;
    HDC dc = GetDC(h);
    RECT rc = {};
    GetClientRect(h, &rc);
    HGDIOBJ of = SelectObject(dc, g_editFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(150, 160, 178));
    RECT rt = {8, 0, rc.right - 8, rc.bottom};
    DrawTextW(dc, cue, -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    ReleaseDC(h, dc);
}

LRESULT CALLBACK DlgEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) { AcceptAddDialog(); return 0; }
        if (wp == VK_ESCAPE) { CloseAddDialog(); return 0; }
    }
    WNDPROC old = (h == g_dName) ? g_dNameOld : g_dUrlOld;
    return CallWindowProcW(old, h, msg, wp, lp);
}

LRESULT CALLBACK DlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        int w = 420, ht = 248;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w, ht);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            g.Clear(C(255, 250, 251, 253));
            StrokeRound(g, 0.5f, 0.5f, w - 1.0f, ht - 1.0f, 16, C(255, 200, 206, 220), 1.2f);
            std::wstring title = L"添加到「" + (g_cat >= 0 && g_cat < (int)g_cats.size() ? g_cats[g_cat].name : L"") + L"」";
            TextIn(g, title, RectF(28, 20, 364, 26), 16.5f, C(255, 32, 38, 56), FontStyleBold, 0, 0);
            TextIn(g, L"名称（如：淘宝）", RectF(28, 60, 200, 20), 12.5f, C(255, 108, 118, 140), FontStyleRegular, 0, 0);
            TextIn(g, L"网址（如：taobao.com）", RectF(28, 126, 260, 20), 12.5f, C(255, 108, 118, 140), FontStyleRegular, 0, 0);
            // 取消
            FillRound(g, 206, 198, 84, 34, 10, C(255, 238, 241, 247));
            StrokeRound(g, 206.5f, 198.5f, 83, 33, 10, C(255, 214, 220, 232));
            TextIn(g, L"取消", RectF(206, 198, 84, 34), 13.5f, C(255, 70, 80, 100), FontStyleRegular, 1, 1);
            // 添加
            FillRoundGrad(g, 300, 198, 92, 34, 10, C(255, 84, 146, 255), C(255, 46, 104, 240));
            TextIn(g, L"添加", RectF(300, 198, 92, 34), 13.5f, C(255, 255, 255, 255), FontStyleBold, 1, 1);
        }
        BitBlt(dc, 0, 0, w, ht, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT r = DefWindowProcW(h, msg, wp, lp);
        if (r == HTCLIENT) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            if (pt.y < 46) return HTCAPTION;
        }
        return r;
    }
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (x >= 206 && x < 290 && y >= 198 && y < 232) { CloseAddDialog(); return 0; }
        if (x >= 300 && x < 392 && y >= 198 && y < 232) { AcceptAddDialog(); return 0; }
        return 0;
    }
    case WM_CLOSE:
        CloseAddDialog();
        return 0;
    case WM_DESTROY:
        g_dlg = nullptr;
        g_dName = g_dUrl = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void OpenAddDialog() {
    if (g_dlg) return;
    int w = 420, ht = 248;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int x = g_wx + (g_w - w) / 2, y = g_wy + (g_h - ht) / 2 - 30;
    if (x < 10) x = 10;
    if (x + w > sw - 10) x = sw - 10 - w;
    if (y < 10) y = 10;
    if (y + ht > sh - 10) y = sh - 10 - ht;
    g_dlg = CreateWindowExW(WS_EX_TOOLWINDOW | (g_pinned ? 0 : WS_EX_TOPMOST), kDlgClass, L"添加网址导航", WS_POPUP,
                            x, y, w, ht, g_hwnd, nullptr, g_inst, nullptr);
    if (!g_dlg) return;
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, ht + 1, 32, 32);
    SetWindowRgn(g_dlg, rgn, TRUE);
    auto mkEdit = [&](int ex, int ey, int ew, int eh, int id) -> HWND {
        HWND e = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
                                 ex, ey, ew, eh, g_dlg, (HMENU)(INT_PTR)id, g_inst, nullptr);
        SendMessageW(e, WM_SETFONT, (WPARAM)g_editFont, TRUE);
        SendMessageW(e, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
        return e;
    };
    g_dName = mkEdit(28, 82, 364, 34, 201);
    g_dUrl = mkEdit(28, 148, 364, 34, 202);
    g_dNameOld = (WNDPROC)SetWindowLongPtrW(g_dName, GWLP_WNDPROC, (LONG_PTR)DlgEditProc);
    g_dUrlOld = (WNDPROC)SetWindowLongPtrW(g_dUrl, GWLP_WNDPROC, (LONG_PTR)DlgEditProc);
    ShowWindow(g_dlg, SW_SHOW);
    UpdateWindow(g_dlg);
    SetForegroundWindow(g_dlg);
    SetFocus(g_dName);
}

// ---------------------------------------------------------------- 分类编辑弹窗（新建/修改名称与图标）
void CloseCatDialog() {
    if (g_catDlg) { DestroyWindow(g_catDlg); g_catDlg = nullptr; g_catName = nullptr; }
    if (g_hwnd && IsWindowVisible(g_hwnd)) { SetForegroundWindow(g_hwnd); RefreshNav(); }
}

void AcceptCatDialog() {
    if (!g_catDlg || !g_catName) return;
    wchar_t nb[64] = {0};
    GetWindowTextW(g_catName, nb, 64);
    std::wstring name = Trim(nb);
    if (name.empty()) { SetFocus(g_catName); return; }
    if (g_catEditIdx < 0) {
        if ((int)g_cats.size() >= 16) { CloseCatDialog(); return; }
        Cat c;
        c.name = name;
        c.glyph = MakeGlyph(name);
        c.icon = g_catEditIcon;
        g_cats.push_back(c);
        g_cat = (int)g_cats.size() - 1;
        EnqueueIconsForCat(g_cat);
    } else if (g_catEditIdx < (int)g_cats.size()) {
        g_cats[g_catEditIdx].name = name;
        g_cats[g_catEditIdx].glyph = MakeGlyph(name);
        g_cats[g_catEditIdx].icon = g_catEditIcon;
    }
    RewriteIni();
    CloseCatDialog();
}

LRESULT CALLBACK CatEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) { AcceptCatDialog(); return 0; }
        if (wp == VK_ESCAPE) { CloseCatDialog(); return 0; }
    }
    return CallWindowProcW(g_catNameOld, h, msg, wp, lp);
}

LRESULT CALLBACK CatDlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        int w = 420, ht = 248;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, w, ht);
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            g.Clear(C(255, 250, 251, 253));
            StrokeRound(g, 0.5f, 0.5f, w - 1.0f, ht - 1.0f, 16, C(255, 200, 206, 220), 1.2f);
            std::wstring title = (g_catEditIdx < 0) ? L"新建分类" : L"编辑分类";
            TextIn(g, title, RectF(28, 20, 364, 26), 16.5f, C(255, 32, 38, 56), FontStyleBold, 0, 0);
            TextIn(g, L"名称（如：工具）", RectF(28, 60, 260, 20), 12.5f, C(255, 108, 118, 140), FontStyleRegular, 0, 0);
            TextIn(g, L"图标（点击切换）", RectF(96, 150, 260, 20), 12.5f, C(255, 108, 118, 140), FontStyleRegular, 0, 0);
            // 图标预览按钮
            FillRoundGrad(g, 28, 148, 44, 44, 12, C(255, 255, 255, 255), C(232, 240, 255, 255));
            StrokeRound(g, 28.5f, 148.5f, 43, 43, 12, C(255, 190, 204, 234), 1.2f);
            DrawCatIcon(g, g_catEditIcon, 50.0f, 170.0f, 22.0f, C(255, 40, 96, 214));
            TextIn(g, L"自定义分类可添加到侧栏，随时右键修改", RectF(96, 172, 300, 20), 12.0f, C(255, 140, 150, 168), FontStyleRegular, 0, 0);
            // 取消
            FillRound(g, 206, 198, 84, 34, 10, C(255, 238, 241, 247));
            StrokeRound(g, 206.5f, 198.5f, 83, 33, 10, C(255, 214, 220, 232));
            TextIn(g, L"取消", RectF(206, 198, 84, 34), 13.5f, C(255, 70, 80, 100), FontStyleRegular, 1, 1);
            // 确定
            FillRoundGrad(g, 300, 198, 92, 34, 10, C(255, 84, 146, 255), C(255, 46, 104, 240));
            TextIn(g, (g_catEditIdx < 0) ? L"创建" : L"保存", RectF(300, 198, 92, 34), 13.5f, C(255, 255, 255, 255), FontStyleBold, 1, 1);
        }
        BitBlt(dc, 0, 0, w, ht, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_NCHITTEST: {
        LRESULT r = DefWindowProcW(h, msg, wp, lp);
        if (r == HTCLIENT) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            if (pt.y < 46) return HTCAPTION;
        }
        return r;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (pt.x >= 24 && pt.x < 78 && pt.y >= 144 && pt.y < 196) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (x >= 24 && x < 78 && y >= 144 && y < 196) {
            g_catEditIcon = (g_catEditIcon + 1) % 11;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (x >= 206 && x < 290 && y >= 198 && y < 232) { CloseCatDialog(); return 0; }
        if (x >= 300 && x < 392 && y >= 198 && y < 232) { AcceptCatDialog(); return 0; }
        return 0;
    }
    case WM_CLOSE:
        CloseCatDialog();
        return 0;
    case WM_DESTROY:
        g_catDlg = nullptr;
        g_catName = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void OpenCatDialog(int idx) {
    if (g_catDlg) { return; }
    if (g_dlg) CloseAddDialog();
    g_catEditIdx = idx;
    if (idx >= 0 && idx < (int)g_cats.size()) {
        g_catEditIcon = g_cats[idx].icon;
    } else {
        g_catEditIdx = -1;
        g_catEditIcon = 10;
    }
    int w = 420, ht = 248;
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int x = g_wx + (g_w - w) / 2, y = g_wy + (g_h - ht) / 2 - 40;
    if (x < 10) x = 10;
    if (x + w > sw - 10) x = sw - 10 - w;
    if (y < 10) y = 10;
    if (y + ht > sh - 10) y = sh - 10 - ht;
    g_catDlg = CreateWindowExW(WS_EX_TOOLWINDOW | (g_pinned ? 0 : WS_EX_TOPMOST), kCatDlgClass,
                               (idx < 0) ? L"新建分类" : L"编辑分类", WS_POPUP,
                               x, y, w, ht, g_hwnd, nullptr, g_inst, nullptr);
    if (!g_catDlg) return;
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, ht + 1, 32, 32);
    SetWindowRgn(g_catDlg, rgn, TRUE);
    g_catName = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
                                28, 82, 364, 34, g_catDlg, (HMENU)(INT_PTR)301, g_inst, nullptr);
    SendMessageW(g_catName, WM_SETFONT, (WPARAM)g_editFont, TRUE);
    SendMessageW(g_catName, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
    if (idx >= 0 && idx < (int)g_cats.size()) SetWindowTextW(g_catName, g_cats[idx].name.c_str());
    g_catNameOld = (WNDPROC)SetWindowLongPtrW(g_catName, GWLP_WNDPROC, (LONG_PTR)CatEditProc);
    ShowWindow(g_catDlg, SW_SHOW);
    UpdateWindow(g_catDlg);
    SetForegroundWindow(g_catDlg);
    SetFocus(g_catName);
    SendMessageW(g_catName, EM_SETSEL, 0, -1);
}

// ---------------------------------------------------------------- 搜索框 EDIT 宿主（独立非分层弹窗，内含子 EDIT：ULW 父窗口会盖住子控件）
const wchar_t* kSearchHostClass = L"WmNavSearchHost";
HWND g_searchHost = nullptr;
bool g_searchSuppressed = false;   // 打开桌面弹窗（壁纸选择器/功能面板）时临时隐藏桌面搜索框

LRESULT CALLBACK SearchHostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        // 常驻桌面时紧贴在网址导航面板正上方，不浮到普通窗口上面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && g_pinned && g_hwnd && !(wpz->flags & SWP_NOZORDER)) {
            HWND above = GetWindow(g_hwnd, GW_HWNDPREV);
            if (above == h) above = GetWindow(h, GW_HWNDPREV);
            wpz->hwndInsertAfter = above ? above : HWND_TOP;
        }
        break;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(dc, &rc, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(32, 38, 56));
        SetBkColor(dc, RGB(255, 255, 255));
        if (!g_brushEdit) g_brushEdit = CreateSolidBrush(RGB(255, 255, 255));
        return (LRESULT)g_brushEdit;
    }
    case WM_LBUTTONDOWN:
        if (g_search) { SetFocus(g_search); return 0; }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

LRESULT CALLBACK SearchProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN) {
        if (wp == VK_RETURN) { DoSearch(); return 0; }
        if (wp == VK_ESCAPE) { Close(); return 0; }
    }
    if (msg == WM_PAINT) {
        LRESULT r = CallWindowProcW(g_searchOldProc, h, msg, wp, lp);
        // 聚焦时只显示光标，不再叠画占位文字（否则会在窄条里被压扁）
        if (GetFocus() != h) DrawCueEdit(h, Tr(L"输入搜索内容，回车搜索", L"Search the web, press Enter"));
        return r;
    }
    if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n')) return 0;
    return CallWindowProcW(g_searchOldProc, h, msg, wp, lp);
}

void CreateSearchEdit() {
    int w = 200, ht = kSearchH - 12;
    g_searchHost = CreateWindowExW(WS_EX_TOOLWINDOW, kSearchHostClass, L"",
                                   WS_POPUP | WS_VISIBLE, 0, 0, w, ht, g_hwnd, nullptr, g_inst, nullptr);
    if (!g_searchHost) return;
    g_search = CreateWindowExW(0, L"EDIT", L"",
                               WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_LEFT,
                               0, 0, w, ht, g_searchHost, (HMENU)1001, g_inst, nullptr);
    if (!g_search) return;
    SendMessageW(g_search, WM_SETFONT, (WPARAM)g_editFont, TRUE);
    SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)Tr(L"输入搜索内容，回车搜索", L"Search the web, press Enter"));
    SendMessageW(g_search, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(6, 10));
    g_searchOldProc = (WNDPROC)SetWindowLongPtrW(g_search, GWLP_WNDPROC, (LONG_PTR)SearchProc);
}

void LayoutSearch() {
    if (!g_searchHost || !g_search || !g_hwnd) return;
    if (g_searchSuppressed) { ShowWindow(g_searchHost, SW_HIDE); return; }
    int sw = SearchW();
    int cx = SearchX() + 52;
    int cy = kSearchY + 6;
    int w = sw - 68, ht = kSearchH - 12;
    if (w < 80) w = 80;
    POINT pt = {cx, cy};
    ClientToScreen(g_hwnd, &pt);
    if (g_pinned) {
        // 常驻桌面（最底层）：紧贴在网址导航面板正上方，不盖住普通窗口
        HWND above = GetWindow(g_hwnd, GW_HWNDPREV);
        if (above == g_searchHost) above = GetWindow(g_searchHost, GW_HWNDPREV);
        if (!above) above = HWND_TOP;
        SetWindowPos(g_searchHost, above, pt.x, pt.y, w, ht, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    } else {
        SetWindowPos(g_searchHost, HWND_TOPMOST, pt.x, pt.y, w, ht, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, ht + 1, 18, 18);
    SetWindowRgn(g_searchHost, rgn, TRUE);
    SetWindowPos(g_search, nullptr, 0, 0, w, ht, SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------- 主窗口
void UpdateHover(int x, int y) {
    Hit h = (g_engineMenu && EnginePanelAt(x, y)) ? Hit{} : HitTest(x, y);
    int ei = g_engineMenu ? EngineItemAt(x, y) : -1;
    bool changed = (h.side != g_hotSide) || (h.tile != g_hotTile) || (h.close != g_hotClose) || (h.pin != g_hotPin) ||
                   (h.search != g_hotSearch) || (h.searchIcon != g_hotSearchIcon) || (h.grip != g_hotGrip) ||
                   (h.sideAdd != g_hotSideAdd) || (ei != g_hotEngine);
    g_hotSide = h.side; g_hotTile = h.tile; g_hotClose = h.close; g_hotPin = h.pin; g_hotSearch = h.search;
    g_hotSearchIcon = h.searchIcon; g_hotGrip = h.grip; g_hotSideAdd = h.sideAdd; g_hotEngine = ei;
    if (changed) RefreshNav();
}

void ClearHover() {
    if (g_hotSide != -1 || g_hotTile != -1 || g_hotClose || g_hotPin || g_hotSearch || g_hotSearchIcon || g_hotGrip || g_hotSideAdd || g_hotEngine != -1) {
        g_hotSide = g_hotTile = g_hotEngine = -1; g_hotClose = g_hotPin = g_hotSearch = g_hotSearchIcon = g_hotGrip = g_hotSideAdd = false;
        RefreshNav();
    }
}

void ApplyZOrder() {
    if (!g_hwnd) return;
    if (g_pinned) {
        // 常驻桌面：放在桌面壳之上、普通窗口之下（不用 HWND_BOTTOM，避免 Win10 沉到桌面下面）
        LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_TOPMOST) SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex & ~WS_EX_TOPMOST);
        PlaceDesktopLayerWindow(g_hwnd);
        if (g_searchHost) SetWindowPos(g_searchHost, g_hwnd, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    } else {
        SetWindowPos(g_hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        if (g_searchHost) SetWindowPos(g_searchHost, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
}

void TogglePin() {
    g_pinned = !g_pinned;
    ApplyZOrder();
    if (navbrowser::IsOpen()) navbrowser::SetDocked(g_pinned);
    SaveGeo();
    RefreshNav();
}

void ApplyDrag() {
    POINT cur;
    GetCursorPos(&cur);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int nx = g_dragWin.x + (cur.x - g_dragCursor.x);
    int ny = g_dragWin.y + (cur.y - g_dragCursor.y);
    if (nx < -(g_w - 120)) nx = -(g_w - 120);
    if (nx > sw - 120) nx = sw - 120;
    if (ny < 0) ny = 0;
    if (ny > sh - 100) ny = sh - 100;
    g_wx = nx; g_wy = ny;
    SetWindowPos(g_hwnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    LayoutSearch();
    SyncBrowserRect();
}

void ApplyResize() {
    POINT cur;
    GetCursorPos(&cur);
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int nw = g_rsW + (cur.x - g_rsCursor.x);
    int nh = g_rsH + (cur.y - g_rsCursor.y);
    int maxW = sw - 40, maxH = sh - 80;
    if (nw < MinW()) nw = MinW();
    if (nw > maxW) nw = maxW;
    if (nh < MinH()) nh = MinH();
    if (nh > maxH) nh = maxH;
    if (g_wx + nw > sw - 10) {
        int fw = sw - 10 - g_wx;
        nw = fw > MinW() ? fw : MinW();
    }
    if (g_wy + nh > sh - 30) {
        int fh = sh - 30 - g_wy;
        nh = fh > MinH() ? fh : MinH();
    }
    if (nw == g_w && nh == g_h) return;
    g_w = nw; g_h = nh;
    SetWindowPos(g_hwnd, nullptr, 0, 0, nw, nh, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    LayoutSearch();
    SyncBrowserRect();
    PaintNavWindow();
}

void ResetSizeAndCenter() {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int nw = kDefW, nh = kDefH;
    if (nw > sw - 40) nw = sw - 40;
    if (nh > sh - 80) nh = sh - 80;
    g_w = nw; g_h = nh;
    g_wx = (sw - g_w) / 2;
    g_wy = (sh - g_h) / 2 - 20;
    SetWindowPos(g_hwnd, nullptr, g_wx, g_wy, g_w, g_h, SWP_NOZORDER | SWP_NOACTIVATE);
    LayoutSearch();
    SyncBrowserRect();
    PaintNavWindow();
    SaveGeo();
}

void HandleClick(int x, int y) {
    const bool wasMenu = g_engineMenu;
    if (g_engineMenu) {
        int item = EngineItemAt(x, y);
        if (item >= 0) {
            g_engine = item;
            SaveSearchEngine();
            g_engineMenu = false;
            g_hotEngine = -1;
            RefreshNav();
            if (g_search) { InvalidateRect(g_search, nullptr, TRUE); UpdateWindow(g_search); }
            return;
        }
        if (EnginePanelAt(x, y)) return;   // 点下拉面板空白处：不关闭也不穿透
        g_engineMenu = false;              // 点别处：收起列表，再继续处理这次点击
        RefreshNav();
    }
    Hit h = HitTest(x, y);
    if (h.close) { Close(); return; }
    if (h.pin) { TogglePin(); return; }
    if (h.searchIcon) {
        // 菜单展开时点引擎图标：上面已关闭菜单，不再重新打开；未展开时则打开
        g_engineMenu = !wasMenu;
        g_hotEngine = -1;
        RefreshNav();
        return;
    }
    if (h.search) { if (g_search) SetFocus(g_search); return; }
    if (h.sideAdd) { OpenCatDialog(-1); return; }
    if (h.side >= 0) {
        if (g_cat != h.side) {
            g_cat = h.side;
            ClearHover();
            EnqueueIconsForCat(g_cat);
            RefreshNav();
        }
        return;
    }
    if (h.tile >= 0) {
        std::vector<int> ids = CatItems(g_cat);
        if (h.tile < (int)ids.size()) {
            OpenUrlOrEmbedded(g_items[ids[h.tile]].url);
        } else {
            OpenAddDialog();
        }
        return;
    }
}

void RemoveCustomAt(int tile) {
    std::vector<int> ids = CatItems(g_cat);
    if (tile < 0 || tile >= (int)ids.size()) return;
    int gi = ids[tile];
    if (!g_items[gi].custom) return;
    g_items.erase(g_items.begin() + gi);
    RewriteIni();
    ClearHover();
    RefreshNav();
}

// 内嵌浏览器关闭后把网址导航面板拉回前台（未固定态避免被失焦自动隐藏）
ULONGLONG g_noAutoHideUntil = 0;
void ForceToFront(HWND h) {
    if (!h) return;
    HWND fg = GetForegroundWindow();
    DWORD tf = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD tm = GetCurrentThreadId();
    bool att = (tf && tf != tm && AttachThreadInput(tm, tf, TRUE));
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    BringWindowToTop(h);
    SetActiveWindow(h);
    if (att) AttachThreadInput(tm, tf, FALSE);
}

LRESULT CALLBACK NavWndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        // 固定常驻桌面时保持在桌面层：点击激活/重绘不浮到其它窗口上面，也不沉到 Win10 桌面壳下面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && g_pinned && !(wpz->flags & SWP_NOZORDER)) {
            HWND a = DesktopLayerAnchor(h);
            if (a == h) wpz->flags |= SWP_NOZORDER;
            else wpz->hwndInsertAfter = a;
        }
        break;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        PaintNavWindow();
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (g_dragging) { ApplyDrag(); return 0; }
        if (g_resizing) { ApplyResize(); return 0; }
        if (!g_tracking) {
            TRACKMOUSEEVENT tme = {sizeof(tme), TME_LEAVE, h, 0};
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        UpdateHover(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false;
        ClearHover();
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        Hit ht = HitTest(x, y);
        // 搜索引擎下拉菜单展开时，点在菜单内不启动窗口拖动，交给 WM_LBUTTONUP 的 HandleClick 选引擎
        if (g_engineMenu && EnginePanelAt(x, y)) return 0;
        if (ht.grip) {
            g_resizing = true;
            g_rsW = g_w; g_rsH = g_h;
            GetCursorPos(&g_rsCursor);
            SetCapture(h);
            RefreshNav();
            return 0;
        }
        if (ht.side < 0 && ht.tile < 0 && !ht.close && !ht.pin && !ht.search && !ht.searchIcon && !ht.sideAdd) {
            // 空白处按住拖动窗口
            g_dragging = true;
            g_dragWin.x = g_wx; g_dragWin.y = g_wy;
            GetCursorPos(&g_dragCursor);
            SetCapture(h);
            return 0;
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_resizing) {
            g_resizing = false;
            ReleaseCapture();
            SaveGeo();
            RefreshNav();
            return 0;
        }
        if (g_dragging) {
            g_dragging = false;
            ReleaseCapture();
            SaveGeo();
            return 0;
        }
        HandleClick(GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        return 0;
    case WM_CAPTURECHANGED: {
        bool was = g_dragging || g_resizing;
        g_dragging = false;
        g_resizing = false;
        if (was) { SaveGeo(); RefreshNav(); }
        return 0;
    }
    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) PostMessageW(h, WM_APP + 1, 0, 0);
        return 0;
    case WM_APP + 1: {
        // 未固定：点击别处（失焦）自动隐藏；固定后常驻桌面不隐藏；内嵌浏览器打开期间不隐藏面板
        if (!g_hwnd || !IsWindowVisible(g_hwnd) || g_pinned || navbrowser::IsOpen()) return 0;
        if (GetTickCount64() < g_noAutoHideUntil) return 0;
        HWND fg = GetForegroundWindow();
        if (fg == h || (g_searchHost && (fg == g_searchHost || fg == g_search)) ||
            (g_dlg && (fg == g_dlg || fg == g_dName || fg == g_dUrl)) ||
            (g_catDlg && (fg == g_catDlg || fg == g_catName))) return 0;
        Close();
        return 0;
    }
    case kMsgIconDone: {
        wchar_t* pdom = (wchar_t*)lp;
        if (pdom) {
            std::wstring dom = pdom;
            delete[] pdom;
            if (!dom.empty() && !g_icMap.count(dom)) {
                std::wstring path = IconPath(dom);
                if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                    Bitmap* bmp = Bitmap::FromFile(path.c_str());
                    if (bmp && bmp->GetLastStatus() == Ok && bmp->GetWidth() > 0 && bmp->GetHeight() > 0) {
                        g_icMap[dom] = bmp;
                    } else {
                        if (bmp) delete bmp;
                        DeleteFileW(path.c_str());
                    }
                }
            }
            if (IsWindowVisible(h)) RefreshNav();
        }
        return 0;
    }
    case navbrowser::kMsgClosed: {
        // 内嵌浏览器已关闭（返回导航 / 最小化 / 点关闭键 / 初始化失败回退系统浏览器）：
        // 一律恢复网格与搜索框，网址导航面板保留在桌面上；不再随网页关闭而隐藏面板
        if (g_hwnd && IsWindowVisible(g_hwnd)) {
            if (!g_pinned) {
                g_noAutoHideUntil = GetTickCount64() + 600;
                ForceToFront(g_hwnd);
            }
            LayoutSearch();
            RefreshNav();
            if (g_search) SetWindowTextW(g_search, L"");
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        Hit ht = HitTest(x, y);
        HMENU m = CreatePopupMenu();
        POINT pt = {x, y};
        ClientToScreen(h, &pt);
        if (ht.side >= 0) {
            // 侧栏分类：编辑 / 新建
            AppendMenuW(m, MF_STRING, 10, Tr(L"编辑分类…", L"Edit category…"));
            AppendMenuW(m, MF_STRING, 11, Tr(L"新建分类…", L"New category…"));
            int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, h, nullptr);
            DestroyMenu(m);
            if (cmd == 10) OpenCatDialog(ht.side);
            else if (cmd == 11) OpenCatDialog(-1);
            return 0;
        }
        bool customTile = false;
        if (ht.tile >= 0) {
            std::vector<int> ids = CatItems(g_cat);
            if (ht.tile < (int)ids.size() && g_items[ids[ht.tile]].custom) {
                AppendMenuW(m, MF_STRING, 1, Tr(L"删除此快捷方式", L"Delete this shortcut"));
                customTile = true;
            }
        }
        if (customTile) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 11, Tr(L"新建分类…", L"New category…"));
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING | (g_pinned ? MF_CHECKED : 0), 4, Tr(L"固定在桌面", L"Pin to desktop"));
        AppendMenuW(m, MF_STRING, 2, Tr(L"重置大小", L"Reset size"));
        AppendMenuW(m, MF_STRING, 3, Tr(L"隐藏网址导航", L"Hide navigator"));
        int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY, pt.x, pt.y, 0, h, nullptr);
        DestroyMenu(m);
        if (cmd == 1) RemoveCustomAt(ht.tile);
        else if (cmd == 2) ResetSizeAndCenter();
        else if (cmd == 3) Close();
        else if (cmd == 4) TogglePin();
        else if (cmd == 11) OpenCatDialog(-1);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { Close(); return 0; }
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(32, 38, 56));
        SetBkColor(dc, RGB(255, 255, 255));
        if (!g_brushEdit) g_brushEdit = CreateSolidBrush(RGB(255, 255, 255));
        return (LRESULT)g_brushEdit;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            if (g_resizing || g_hotGrip) SetCursor(LoadCursorW(nullptr, IDC_SIZENWSE));
            else SetCursor(LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void EnsureWindow() {
    if (g_hwnd) return;
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = NavWndProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WmDesktopNav";
    RegisterClassExW(&wc);
    g_hwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW, L"WmDesktopNav", L"",
                             WS_POPUP, g_wx, g_wy, g_w, g_h, nullptr, nullptr, g_inst, nullptr);
    if (!g_hwnd) return;
    ApplyLightGlass(g_hwnd);
}

} // namespace

// ---------------------------------------------------------------- 对外接口
void Init(HINSTANCE inst, const std::wstring& cfgDir) {
    g_inst = inst;
    g_cfgDir = cfgDir;
    g_iniPath = cfgDir + L"\\nav.ini";
    LoadSearchEngine();
    GdiplusStartupInput si;
    if (GdiplusStartup(&g_gdiToken, &si, nullptr) == Ok) g_gdiReady = true;
    g_editFont = CreateFontW(-18, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0,
                             L"Microsoft YaHei UI");
    BuildDefaults();
    LoadIni();
    // 内嵌浏览器点最大化/还原时记住选择，下次点开沿用
    navbrowser::SetMaximizeCallback([](bool maximized) {
        if (g_browserMax != maximized) {
            g_browserMax = maximized;
            RewriteIni();
        }
    });
    // 注册弹窗类
    WNDCLASSEXW wc = {sizeof(wc)};
    wc.lpfnWndProc = DlgProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kDlgClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = CatDlgProc;
    wc.lpszClassName = kCatDlgClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = SearchHostProc;
    wc.lpszClassName = kSearchHostClass;
    RegisterClassExW(&wc);
    StartIconWorker();
}

void Shutdown() {
    navbrowser::Shutdown();
    StopIconWorker();
    if (g_catDlg) { DestroyWindow(g_catDlg); g_catDlg = nullptr; }
    if (g_dlg) { DestroyWindow(g_dlg); g_dlg = nullptr; }
    if (g_searchHost) { DestroyWindow(g_searchHost); g_searchHost = nullptr; g_search = nullptr; }
    if (g_hwnd) { DestroyWindow(g_hwnd); g_hwnd = nullptr; }
    if (g_brushEdit) { DeleteObject(g_brushEdit); g_brushEdit = nullptr; }
    if (g_editFont) { DeleteObject(g_editFont); g_editFont = nullptr; }
    if (g_gdiReady) { GdiplusShutdown(g_gdiToken); g_gdiReady = false; }
}

void OnLanguageChanged() {
    // 切换界面语言：搜索引擎回到当前语言的首选引擎
    g_engine = 0;
    SaveSearchEngine();
    g_engineMenu = false; g_hotEngine = -1;
    // 保留用户自定义快捷方式与自定义分类，按当前语言重建内置推荐站点（中文常用站 ↔ 英文常用站）
    std::vector<Item> customItems;
    for (const auto& it : g_items) if (it.custom) customItems.push_back(it);
    std::vector<Cat> customCats;
    for (size_t i = 10; i < g_cats.size(); ++i) customCats.push_back(g_cats[i]);
    std::vector<int> renameIdx;
    for (int i = 0; i < (int)g_cats.size() && i < 10; ++i)
        if (!IsBuiltinCatName(i, g_cats[i].name)) renameIdx.push_back(i);
    std::vector<Cat> renames;
    for (int i : renameIdx) renames.push_back(g_cats[i]);
    g_cats.clear(); g_items.clear();
    BuildDefaults();
    for (size_t k = 0; k < renames.size() && renameIdx[k] < (int)g_cats.size(); ++k) {
        g_cats[renameIdx[k]].name = renames[k].name;
        g_cats[renameIdx[k]].glyph = MakeGlyph(renames[k].name);
        g_cats[renameIdx[k]].icon = renames[k].icon;
    }
    for (const auto& c : customCats) g_cats.push_back(c);
    for (auto& it : customItems) {
        if (it.cat < 0 || it.cat >= (int)g_cats.size()) it.cat = 0;
        g_items.push_back(it);
    }
    g_cat = 0; g_hotSide = g_hotTile = -1;
    RewriteIni();
    if (g_search) SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)Tr(L"输入搜索内容，回车搜索", L"Search the web, press Enter"));
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void Open() {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (!g_geoLoaded) {
        g_w = kDefW; g_h = kDefH;
        g_wx = (sw - g_w) / 2;
        g_wy = (sh - g_h) / 2 - 20;
    }
    // 尺寸/位置合法性校验
    if (g_w < MinW()) g_w = MinW();
    if (g_w > sw - 40) g_w = sw - 40;
    if (g_h < MinH()) g_h = MinH();
    if (g_h > sh - 80) g_h = sh - 80;
    if (g_wx < -(g_w - 120)) g_wx = -(g_w - 120);
    if (g_wx > sw - 120) g_wx = sw - 120;
    if (g_wy < 0) g_wy = 0;
    if (g_wy > sh - 100) g_wy = sh - 100;
    EnsureWindow();
    if (!g_hwnd) return;
    if (!g_search) CreateSearchEdit();
    ShowWindow(g_hwnd, SW_SHOW);
    // 固定后像桌面组件一样贴在窗口最底层（不置顶、不盖住打开的文件），未固定时置顶显示
    if (g_pinned) {
        LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
        if (ex & WS_EX_TOPMOST) SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex & ~WS_EX_TOPMOST);
        HWND a = DesktopLayerAnchor(g_hwnd);
        if (a == g_hwnd)
            SetWindowPos(g_hwnd, nullptr, g_wx, g_wy, g_w, g_h, SWP_NOZORDER | SWP_SHOWWINDOW);
        else
            SetWindowPos(g_hwnd, a, g_wx, g_wy, g_w, g_h, SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    } else {
        SetWindowPos(g_hwnd, HWND_TOPMOST, g_wx, g_wy, g_w, g_h, SWP_SHOWWINDOW);
    }
    LayoutSearch();
    EnqueueIconsForCat(g_cat);
    PaintNavWindow();
    if (g_search) SetWindowTextW(g_search, L"");
    if (!g_pinned) {
        SetForegroundWindow(g_hwnd);
        if (g_search) SetFocus(g_search);
    }
    g_tracking = false;
    g_hotSide = g_hotTile = -1; g_hotClose = g_hotSearch = g_hotSearchIcon = g_hotPin = g_hotGrip = false;
    g_engineMenu = false; g_hotEngine = -1;
    g_dragging = g_resizing = false;
}

void Close() {
    navbrowser::Close();
    if (g_catDlg) { DestroyWindow(g_catDlg); g_catDlg = nullptr; g_catName = nullptr; }
    if (g_dlg) { DestroyWindow(g_dlg); g_dlg = nullptr; }
    if (g_searchHost) ShowWindow(g_searchHost, SW_HIDE);
    if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
}

void Toggle() {
    if (IsOpen()) Close();
    else Open();
}

bool IsOpen() {
    return g_hwnd && IsWindowVisible(g_hwnd);
}

bool IsPinned() {
    return g_pinned;
}

// 桌面弹窗（壁纸选择器 / 桌面整理 / 桌面宠物 / 小组件 / 暂停动画）打开期间隐藏桌面搜索框，关闭后按原状态恢复
void SetModalOpen(bool modal) {
    static bool wasVisible = false;
    if (!g_searchHost) return;
    if (modal) {
        if (!g_searchSuppressed) wasVisible = IsWindowVisible(g_searchHost) != FALSE;
        g_searchSuppressed = true;
        ShowWindow(g_searchHost, SW_HIDE);
    } else {
        if (!g_searchSuppressed) return;
        g_searchSuppressed = false;
        if (wasVisible) LayoutSearch();
    }
}

void EnsureLayer() {
    if (g_hwnd && IsWindowVisible(g_hwnd) && g_pinned) PlaceDesktopLayerWindow(g_hwnd);
}

} // namespace nav