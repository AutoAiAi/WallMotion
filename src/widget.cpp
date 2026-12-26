// widget.cpp —— 桌面小组件：天气 / 日历 / 计算器
// 独立的无边框圆角桌面弹窗（Win32 + GDI+ 双缓冲），由托盘菜单「小组件 ▸」开关。
// 位置/开关状态保存在配置目录 widgets.ini（weather=1|x|y 等）。

#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <wininet.h>
#include <shlobj.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include "widget.h"
#include "deskzorder.h"

using namespace Gdiplus;
using std::min;
using std::max;

namespace widgets {
namespace {

const wchar_t* kClass = L"WmDesktopWidget";
const wchar_t* kEditHostClass = L"WmNoteEditHost";
const UINT kMsgWeatherDone = WM_APP + 58;
const UINT_PTR kTimerWeather = 1;
const UINT_PTR kTimerClock = 2;
const UINT_PTR kTimerSpin = 3;
const UINT_PTR kTimerSave = 4;
const UINT_PTR kTimerSavePos = 5;
const UINT_PTR kTimerShotMsg = 6;
const UINT_PTR kTimerWatch = 7;     // 小组件看门狗（40ms）：防止被桌面壳/壁纸瞬盖或误隐藏时“跳一下/闪一下”
const int kNoteEditId = 101;
const float kRadius = 8.0f;  // 与 Win11 DWM 圆角一致，避免亚克力底在四角露出方角
const int kBaseW = 300;      // 所有小组件的基准宽度（缩放时按 w/300 等比缩放绘制）
const float kPi = 3.14159265f;
std::wstring g_shotHotkeyLabel = L"Ctrl+Alt+A";   // 实际注册成功的截图快捷键（Ctrl+Alt+A 被占用时由主程序改为 Alt+A）
std::wstring g_shotSaveDir;                  // 上次截图保存的目录（空 = 默认 图片\Screenshots）
void (*g_shotDirSaver)(const std::wstring&) = nullptr;   // 主程序注入：记住用户另存为时选的目录

// 默认截图目录：图片\Screenshots
std::wstring DefaultShotDir() {
    wchar_t dir[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_MYPICTURES, nullptr, 0, dir) != S_OK) {
        wchar_t up[MAX_PATH] = {};
        GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
        swprintf(dir, MAX_PATH, L"%s\\Pictures", up);
    }
    return std::wstring(dir) + L"\\Screenshots";
}
// 截图保存位置的简短显示名：默认 → 图片\Screenshots；自定义 → 最后一段文件夹名
std::wstring ShotDirLabel() {
    if (g_shotSaveDir.empty()) return L"图片\\Screenshots";
    std::wstring d = g_shotSaveDir;
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    const size_t sl = d.find_last_of(L"\\/");
    return (sl == std::wstring::npos) ? d : d.substr(sl + 1);
}
std::wstring ShotSavedHint() { return L"已保存到 " + ShotDirLabel() + L" 并复制到剪贴板"; }

struct WeatherData {
    bool ok = false;
    std::wstring city;
    double temp = 0.0;
    int hum = 0;
    double wind = 0.0;
    int code = 0;
    bool hasFeels = false;
    double feels = 0.0;
    bool hasRange = false;
    double tmax = 0.0, tmin = 0.0;
    std::wstring err;   // 手动选城市失败等错误提示
    int gen = 0;        // 抓取代次：忽略过期线程结果
};

struct St {
    int id = -1;
    bool open = false;
    HWND hwnd = nullptr;
    int x = 0, y = 0, w = 0, h = 0;
    int hotKey = -1, pressKey = -1;
    bool tracking = false;

    // 天气
    bool wFetching = false;
    bool wHave = false;
    WeatherData wd;
    DWORD wLastTry = 0;
    std::wstring wErr;
    // 手动选择城市（默认 false = 自动按 IP 定位）
    bool wManual = false;
    std::wstring wCity;
    double wLat = 0.0, wLon = 0.0;
    int wGen = 0;

    // 日历
    int calY = 0, calM = 0;
    bool userNavigated = false;
    int lastToday = 0;

    // 计算器
    std::wstring expr;
    std::wstring result;
    bool justEval = false;
    bool calcErr = false;

    // 便签
    int noteIndex = 0;          // 便签编号（1 起，可同时存在多个便签）
    std::wstring notePath;      // 该便签自己的文本文件
    HWND editHost = nullptr;    // 编辑框宿主弹窗（分层窗口上子控件不显示，所以用独立弹出窗口承载 EDIT）
    HWND edit = nullptr;
    bool noteDirty = false;

    // 截图
    std::wstring shotMsg;       // 状态提示（已保存/已复制）
    DWORD shotMsgUntil = 0;

    // 缩放
    bool hotGrip = false;
    bool resizing = false;
    int rzStartW = 0, rzStartH = 0;
    POINT rzStartCursor = {0, 0};

    // 系统拖动（HTCAPTION 自带的移动循环）：记录按下时窗口矩形，松手时若只挪了几像素
    // （点击时的手抖 / 远程鼠标漂移）就还原原位——点一下小组件不应让它“跳一下”
    bool mvActive = false;
    RECT mvStart = {0, 0, 0, 0};
};

St g_w[5];
std::vector<St*> g_notes;       // 多个便签，St 指针保持稳定
int g_nextNoteSeq = 1;          // 下一个便签编号
std::wstring g_ini;
std::wstring g_cfgDir;
HINSTANCE g_inst = nullptr;
ULONG_PTR g_gdiToken = 0;
bool g_gdi = false;
HBRUSH g_noteBrush = nullptr;
HFONT g_noteFont = nullptr;
bool g_noteLoading = false;

const wchar_t* kCalcKeys[20] = {
    L"C", L"←", L"(", L")",
    L"7", L"8", L"9", L"÷",
    L"4", L"5", L"6", L"×",
    L"1", L"2", L"3", L"−",
    L"0", L".", L"=", L"+",
};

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

float MeasureW(Graphics& g, const std::wstring& s, float px, int style) {
    Font f(L"Microsoft YaHei UI", px, style, UnitPixel);
    StringFormat sf;
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    RectF in(0, 0, 4000, 1000), out;
    g.MeasureString(s.c_str(), (int)s.size(), &f, in, &sf, &out);
    return out.Width;
}

// 白色毛玻璃卡片底：乳白半透明底（透出 DWM 模糊）+ 斜向高光 + 淡彩柔光 + 玻璃描边
void DrawCardBase(Graphics& g, int w, int h, const Color& top, const Color& bot, const Color& accent, float rad) {
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w, (float)h),
                           Color(152, top.GetR(), top.GetG(), top.GetB()),
                           Color(108, bot.GetR(), bot.GetG(), bot.GetB()));
    g.FillRectangle(&lg, 0, 0, w, h);
    // 玻璃斜向反光（左上更亮）
    LinearGradientBrush sheen(PointF(0, 0), PointF((float)w, (float)h),
                              Color(36, 255, 255, 255), Color(4, 255, 255, 255));
    g.FillRectangle(&sheen, 0, 0, w, h);
    DrawGlow(g, (float)w - 20.0f, -16.0f, (float)w * 0.66f, Color(30, accent.GetR(), accent.GetG(), accent.GetB()));
    DrawGlow(g, -16.0f, (float)h + 14.0f, (float)w * 0.55f, Color(20, accent.GetR(), accent.GetG(), accent.GetB()));
    // 外圈淡灰蓝描边（白卡边缘更立体）+ 内侧白色玻璃高光
    GraphicsPath path;
    RoundPath(path, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, rad);
    Pen pen(Color(86, 48, 62, 96), 1.0f);
    g.DrawPath(&pen, &path);
    GraphicsPath inner;
    RoundPath(inner, 1.5f, 1.5f, (float)w - 3.0f, (float)h - 3.0f, max(1.0f, rad - 1.0f));
    Pen pen2(Color(190, 255, 255, 255), 1.0f);
    g.DrawPath(&pen2, &inner);
}

// Win10/11 无边框窗口的亚克力模糊（DWM Acrylic blur behind）
typedef BOOL (WINAPI *SetWindowCompositionAttributeFn)(HWND, void*);
struct WmAccentPolicy { DWORD AccentState; DWORD AccentFlags; DWORD GradientColor; DWORD AnimationId; };
struct WmCompData { DWORD Attrib; PVOID pvData; SIZE_T cbData; };

void ApplyGlass(HWND h) {
    HMODULE mod = GetModuleHandleW(L"user32.dll");
    if (!mod) return;
    auto fn = (SetWindowCompositionAttributeFn)GetProcAddress(mod, "SetWindowCompositionAttribute");
    if (!fn) return;
    WmAccentPolicy ap = {};
    ap.AccentState = 0;              // 不用系统亚克力（Win11 会把底涂成乳白），通透度交给逐像素 alpha
    ap.AccentFlags = 2;
    ap.GradientColor = 0x14FFF8F0;   // ABGR: 极淡乳白着色（alpha 0x14），更通透
    ap.AnimationId = 0;
    WmCompData data = {19 /* WCA_ACCENT_POLICY */, &ap, sizeof(ap)};
    fn(h, &data);
    // Win11：让 DWM 给窗口本身加圆角，亚克力底也随之裁成圆角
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

void Separator(Graphics& g, float x1, float x2, float y) {
    Pen pen(Color(36, 52, 66, 104), 1.0f);
    g.DrawLine(&pen, x1, y, x2, y);
}

// ---------------------------------------------------------------- 天气图标（矢量）
void DrawSun(Graphics& g, float cx, float cy, float r) {
    DrawGlow(g, cx, cy, r * 2.2f, Color(100, 255, 196, 92));
    Pen ray(Color(150, 255, 214, 124), max(1.6f, r * 0.12f));
    ray.SetStartCap(LineCapRound);
    ray.SetEndCap(LineCapRound);
    for (int i = 0; i < 8; ++i) {
        float a = (float)i * kPi / 4.0f;
        g.DrawLine(&ray, cx + cosf(a) * r * 1.30f, cy + sinf(a) * r * 1.30f,
                   cx + cosf(a) * r * 1.66f, cy + sinf(a) * r * 1.66f);
    }
    LinearGradientBrush disc(PointF(cx, cy - r), PointF(cx, cy + r),
                             Color(255, 255, 226, 130), Color(255, 255, 168, 68));
    g.FillEllipse(&disc, cx - r, cy - r, r * 2.0f, r * 2.0f);
}

void DrawCloud(Graphics& g, float cx, float cy, float w, float h, const Color& top, const Color& bot) {
    // 白卡上的云朵：垫一层淡蓝柔光让白边显出来
    DrawGlow(g, cx, cy, w * 0.82f, Color(82, 86, 126, 206));
    LinearGradientBrush br(PointF(cx, cy - h * 0.55f), PointF(cx, cy + h * 0.55f), top, bot);
    const float bh = h * 0.46f;
    const float baseY = cy + h * 0.04f;
    g.FillEllipse(&br, cx - w * 0.5f, baseY, bh, bh);
    g.FillEllipse(&br, cx + w * 0.5f - bh, baseY, bh, bh);
    g.FillRectangle(&br, cx - w * 0.5f + bh * 0.5f, baseY, w - bh, bh);
    g.FillEllipse(&br, cx - w * 0.32f, cy - h * 0.16f, h * 0.55f, h * 0.55f);
    g.FillEllipse(&br, cx - w * 0.08f, cy - h * 0.44f, h * 0.82f, h * 0.82f);
    g.FillEllipse(&br, cx + w * 0.06f, cy - h * 0.14f, h * 0.60f, h * 0.60f);
}

void DrawWeatherIcon(Graphics& g, float cx, float cy, float sz, int code) {
    const Color cTop(255, 255, 255, 255);
    const Color cBot(255, 182, 204, 240);
    if (code == 0) {
        DrawSun(g, cx, cy, sz * 0.34f);
        return;
    }
    const bool partly = (code == 1 || code == 2);
    const bool overcast = (code == 3);
    const bool fog = (code == 45 || code == 48);
    const bool snow = (code == 71 || code == 73 || code == 75 || code == 77 || code == 85 || code == 86);
    const bool thunder = (code >= 95);
    const bool rain = ((code >= 51 && code <= 67) || (code >= 80 && code <= 82));

    float ccy = cy - sz * 0.06f;
    if (partly) {
        DrawSun(g, cx + sz * 0.22f, cy - sz * 0.20f, sz * 0.21f);
        ccy = cy + sz * 0.05f;
        DrawCloud(g, cx - sz * 0.08f, ccy - sz * 0.06f, sz * 0.70f, sz * 0.50f, cTop, cBot);
    } else if (overcast) {
        DrawCloud(g, cx + sz * 0.12f, cy - sz * 0.12f, sz * 0.60f, sz * 0.43f,
                  Color(248, 250, 255, 255), Color(172, 196, 236, 250));
        DrawCloud(g, cx - sz * 0.06f, ccy + sz * 0.02f, sz * 0.78f, sz * 0.55f, cTop, cBot);
    } else {
        DrawCloud(g, cx, ccy, sz * 0.82f, sz * 0.56f, cTop, cBot);
    }

    if (rain) {
        Pen rp(Color(235, 48, 128, 246), 2.2f);
        rp.SetStartCap(LineCapRound);
        rp.SetEndCap(LineCapRound);
        for (int i = -1; i <= 1; ++i) {
            float dx = cx + i * sz * 0.20f;
            float dy = cy + sz * 0.26f;
            g.DrawLine(&rp, dx + 2.0f, dy, dx - 2.0f, dy + sz * 0.15f);
        }
    }
    if (snow) {
        SolidBrush sb(Color(240, 96, 146, 238));
        for (int i = -1; i <= 1; ++i) {
            g.FillEllipse(&sb, cx + i * sz * 0.20f - 2.8f, cy + sz * 0.30f, 5.6f, 5.6f);
        }
    }
    if (fog) {
        Pen fp(Color(150, 86, 112, 174), 2.2f);
        fp.SetStartCap(LineCapRound);
        fp.SetEndCap(LineCapRound);
        for (int i = 0; i < 4; ++i) {
            float y = cy + sz * 0.30f + i * sz * 0.09f;
            float ins = (i == 1) ? sz * 0.10f : 0.0f;
            g.DrawLine(&fp, cx - sz * 0.32f + ins, y, cx + sz * 0.32f - ins, y);
        }
    }
    if (thunder) {
        PointF pts[6];
        float px[6] = {0.10f, -0.08f, 0.02f, -0.05f, 0.14f, 0.03f};
        float py[6] = {0.16f, 0.38f, 0.38f, 0.58f, 0.30f, 0.30f};
        for (int i = 0; i < 6; ++i) pts[i] = PointF(cx + px[i] * sz, cy + py[i] * sz);
        SolidBrush bolt(Color(255, 240, 160, 36));
        g.FillPolygon(&bolt, pts, 6);
    }
}

// ---------------------------------------------------------------- 天气
std::wstring WeatherDesc(int code) {
    switch (code) {
    case 0: return L"晴";
    case 1: return L"少云";
    case 2: return L"多云";
    case 3: return L"阴";
    case 45: case 48: return L"雾";
    case 51: case 53: case 55: return L"毛毛雨";
    case 56: case 57: return L"冻毛毛雨";
    case 61: return L"小雨";
    case 63: return L"中雨";
    case 65: return L"大雨";
    case 66: case 67: return L"冻雨";
    case 71: return L"小雪";
    case 73: return L"中雪";
    case 75: return L"大雪";
    case 77: return L"米雪";
    case 80: return L"阵雨";
    case 81: return L"强阵雨";
    case 82: return L"暴雨";
    case 85: case 86: return L"阵雪";
    case 95: return L"雷阵雨";
    case 96: case 99: return L"雷暴冰雹";
    default: return L"多云";
    }
}

bool HttpGet(const wchar_t* url, std::string& out) {
    out.clear();
    HINTERNET hi = InternetOpenW(L"WallMotionWidget/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hi) return false;
    DWORD to = 6000;
    InternetSetOptionW(hi, INTERNET_OPTION_CONNECT_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_SEND_TIMEOUT, &to, sizeof(to));
    InternetSetOptionW(hi, INTERNET_OPTION_RECEIVE_TIMEOUT, &to, sizeof(to));
    HINTERNET hu = InternetOpenUrlW(hi, url, nullptr, 0,
                                    INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_NO_UI, 0);
    if (!hu) {
        InternetCloseHandle(hi);
        return false;
    }
    char buf[4096];
    DWORD n = 0;
    while (InternetReadFile(hu, buf, sizeof(buf), &n) && n > 0) {
        out.append(buf, n);
        if (out.size() > 400000) break;
    }
    InternetCloseHandle(hu);
    InternetCloseHandle(hi);
    return !out.empty();
}

bool JsonKeyPos(const std::string& s, size_t from, const char* key, size_t& pos) {
    std::string k = std::string("\"") + key + "\":";
    size_t p = s.find(k, from);
    if (p == std::string::npos) return false;
    p += k.size();
    while (p < s.size() && (s[p] == ' ' || s[p] == '\t' || s[p] == '\r' || s[p] == '\n')) ++p;
    pos = p;
    return true;
}

bool JsonNum(const std::string& s, size_t from, const char* key, double& v) {
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    const char* st = s.c_str() + p;
    char* end = nullptr;
    v = strtod(st, &end);
    return end != st;
}

bool JsonArrayFirst(const std::string& s, size_t from, const char* key, double& v) {
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    while (p < s.size() && s[p] != '[' && s[p] != '-' && !(s[p] >= '0' && s[p] <= '9')) ++p;
    if (p >= s.size()) return false;
    if (s[p] == '[') ++p;
    while (p < s.size() && s[p] != '-' && !(s[p] >= '0' && s[p] <= '9')) ++p;
    if (p >= s.size()) return false;
    const char* st = s.c_str() + p;
    char* end = nullptr;
    v = strtod(st, &end);
    return end != st;
}

std::wstring Utf8ToWide(const std::string& u) {
    if (u.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.c_str(), (int)u.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string u((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &u[0], n, nullptr, nullptr);
    return u;
}

std::string UrlEncodeUtf8(const std::string& u) {
    static const char* hex = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : u) {
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') out.push_back((char)c);
        else { out.push_back('%'); out.push_back(hex[c >> 4]); out.push_back(hex[c & 15]); }
    }
    return out;
}

bool JsonStr(const std::string& s, size_t from, const char* key, std::wstring& v) {
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    if (p >= s.size() || s[p] != '"') return false;
    ++p;
    size_t e = s.find('"', p);
    if (e == std::string::npos) return false;
    v = Utf8ToWide(s.substr(p, e - p));
    return !v.empty();
}

struct FetchArg {
    HWND hwnd = nullptr;
    bool manual = false;
    double lat = 0.0, lon = 0.0;
    std::wstring city;
    int gen = 0;
};

DWORD WINAPI WeatherThread(LPVOID lp) {
    FetchArg* arg = (FetchArg*)lp;
    HWND hwnd = arg->hwnd;
    const bool manual = arg->manual;
    const double mlat = arg->lat, mlon = arg->lon;
    const std::wstring mcity = arg->city;
    const int gen = arg->gen;
    delete arg;

    WeatherData* wd = new WeatherData();
    wd->gen = gen;
    double lat = 31.8206, lon = 117.229;
    std::wstring city;
    bool gotGeo = false;

    if (manual && (mlat != 0.0 || mlon != 0.0)) {
        // 手动选择城市（预设坐标）：直接使用，不再走 IP 定位
        lat = mlat; lon = mlon; city = mcity; gotGeo = true;
    } else if (manual && !mcity.empty()) {
        // 手动输入城市名：Open-Meteo 地理编码解析坐标
        std::string enc = UrlEncodeUtf8(WideToUtf8(mcity));
        std::wstring gurl = L"https://geocoding-api.open-meteo.com/v1/search?name=" + Utf8ToWide(enc) +
                            L"&count=1&language=zh&format=json";
        std::string gres;
        size_t rp = 0;
        if (HttpGet(gurl.c_str(), gres) && JsonKeyPos(gres, 0, "results", rp) &&
            JsonNum(gres, rp, "latitude", lat) && JsonNum(gres, rp, "longitude", lon)) {
            city = mcity;
            gotGeo = true;
        }
        if (!gotGeo) {
            wd->err = L"找不到城市「" + mcity + L"」，点击右上角重试或重新选择";
            if (!PostMessageW(hwnd, kMsgWeatherDone, 0, (LPARAM)wd)) delete wd;
            return 0;
        }
    }

    // 1) 自动定位：ip-api 中文城市优先，失败退回 ipwho.is
    std::string geo;
    if (!gotGeo && HttpGet(L"http://ip-api.com/json/?lang=zh-CN", geo)) {
        double la = 0, lo = 0;
        std::wstring c;
        if (JsonNum(geo, 0, "lat", la) && JsonNum(geo, 0, "lon", lo) && JsonStr(geo, 0, "city", c)) {
            lat = la; lon = lo; city = c; gotGeo = true;
        }
    }
    if (!gotGeo && HttpGet(L"https://ipwho.is/", geo)) {
        double la = 0, lo = 0;
        std::wstring c;
        if (JsonNum(geo, 0, "latitude", la) && JsonNum(geo, 0, "longitude", lo) && JsonStr(geo, 0, "city", c)) {
            lat = la; lon = lo; city = c; gotGeo = true;
        }
    }

    // 2) 当前天气（Open-Meteo，免 key）
    wchar_t url[640];
    swprintf(url, 640,
             L"https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             L"&current=temperature_2m,relative_humidity_2m,weather_code,apparent_temperature,wind_speed_10m"
             L"&daily=temperature_2m_max,temperature_2m_min&forecast_days=1&timezone=auto",
             lat, lon);
    std::string wx;
    if (HttpGet(url, wx)) {
        size_t from = 0, p = 0;
        if (JsonKeyPos(wx, 0, "current", p)) from = p;
        double t = 0, h = 0, code = 0, wind = 0, feels = 0;
        if (JsonNum(wx, from, "temperature_2m", t)) {
            wd->ok = true;
            wd->city = city;
            wd->temp = t;
            if (JsonNum(wx, from, "relative_humidity_2m", h)) wd->hum = (int)(h + 0.5);
            if (JsonNum(wx, from, "weather_code", code)) wd->code = (int)(code + 0.5);
            if (JsonNum(wx, from, "wind_speed_10m", wind)) wd->wind = wind;
            if (JsonNum(wx, from, "apparent_temperature", feels)) { wd->feels = feels; wd->hasFeels = true; }
        }
        size_t dp = 0;
        if (wd->ok && JsonKeyPos(wx, 0, "daily", dp)) {
            double mx = 0, mn = 0;
            bool a = JsonArrayFirst(wx, dp, "temperature_2m_max", mx);
            bool b = JsonArrayFirst(wx, dp, "temperature_2m_min", mn);
            if (a && b) { wd->tmax = mx; wd->tmin = mn; wd->hasRange = true; }
        }
    }
    if (!PostMessageW(hwnd, kMsgWeatherDone, 0, (LPARAM)wd)) delete wd;
    return 0;
}

void FetchWeather(St& s) {
    if (s.wFetching || !s.hwnd) return;
    s.wFetching = true;
    s.wLastTry = GetTickCount();
    s.wErr.clear();
    SetTimer(s.hwnd, kTimerSpin, 32, nullptr);
    FetchArg* a = new FetchArg();
    a->hwnd = s.hwnd;
    a->manual = s.wManual;
    a->lat = s.wLat;
    a->lon = s.wLon;
    a->city = s.wCity;
    a->gen = ++s.wGen;
    HANDLE th = CreateThread(nullptr, 0, WeatherThread, a, 0, nullptr);
    if (th) {
        CloseHandle(th);
    } else {
        delete a;
        s.wFetching = false;
        s.wErr = L"网络线程创建失败";
        KillTimer(s.hwnd, kTimerSpin);
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void DrawRefreshGlyph(Graphics& g, float cx, float cy, float r, float startDeg, const Color& c) {
    Pen pen(c, 1.7f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawArc(&pen, cx - r, cy - r, r * 2.0f, r * 2.0f, startDeg, 280.0f);
    float a = (startDeg + 280.0f) * kPi / 180.0f;
    float ax = cx + cosf(a) * r, ay = cy + sinf(a) * r;
    float tx = -sinf(a), ty = cosf(a);
    float nx = cosf(a), ny = sinf(a);
    PointF pts[3] = {
        PointF(ax + tx * 3.4f, ay + ty * 3.4f),
        PointF(ax - nx * 3.2f - tx * 1.0f, ay - ny * 3.2f - ty * 1.0f),
        PointF(ax + nx * 3.2f - tx * 1.0f, ay + ny * 3.2f - ty * 1.0f),
    };
    SolidBrush b(c);
    g.FillPolygon(&b, pts, 3);
}

void PaintWeather(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color acc(235, 42, 112, 232);         // 蓝色强调
    const Color accGlow(255, 92, 160, 250);     // 背景柔光
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 224, 236, 255), accGlow, kRadius / k);

    // 刷新按钮（圆形，抓取中旋转）
    {
        const float cx = (float)w - 30.0f, cy = 27.0f, r = 15.0f;
        bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        if (s.wFetching) FillCircle(g, cx, cy, r, Color(150, 255, 255, 255));
        else if (pr) FillCircle(g, cx, cy, r, Color(130, 196, 210, 242));
        else if (hot) FillCircle(g, cx, cy, r, Color(215, 255, 255, 255));
        else FillCircle(g, cx, cy, r, Color(120, 255, 255, 255));
        Pen ring(Color(90, 60, 80, 128), 1.0f);
        g.DrawEllipse(&ring, cx - r + 0.5f, cy - r + 0.5f, r * 2.0f - 1.0f, r * 2.0f - 1.0f);
        float ang = s.wFetching ? (float)((GetTickCount() / 3u) % 360u) : 0.0f;
        DrawRefreshGlyph(g, cx, cy, 5.6f, ang, Color(255, 48, 68, 108));
    }

    std::wstring city = (s.wHave && !s.wd.city.empty()) ? s.wd.city : (s.wManual && !s.wCity.empty() ? s.wCity : L"当前位置");
    // 城市名可点击切换（悬停显示浅色圆角底 + 小三角提示）
    const bool cityHot = s.hotKey == 1;
    if (!s.wHave) {
        TextIn(g, city, RectF(20, 40, 180, 24), 16.0f, Color(255, 26, 34, 54), 1, 0, 0);
        float cw0 = MeasureW(g, city, 16.0f, 1);
        TextIn(g, L"▾", RectF(24.0f + cw0, 39, 18, 24), 13.0f,
               cityHot ? Color(255, 42, 112, 232) : Color(180, 72, 88, 122), 0, 0, 1);
        std::wstring msg = s.wFetching ? L"正在获取天气…"
                          : (s.wErr.empty() ? L"点击右上角按钮刷新天气" : s.wErr);
        TextIn(g, msg, RectF(20, 82, (float)w - 40.0f, 30.0f), 14.0f, Color(220, 66, 82, 116), 0, 0, 1);
        TextIn(g, s.wManual ? L"手动选择城市 · 点击城市名可修改" : L"自动定位 · 点击城市名可手动选择",
               RectF(20, (float)h - 30.0f, (float)w - 40.0f, 18.0f), 11.5f, Color(190, 96, 110, 140), 0, 0, 0);
        return;
    }

    // 城市（点击弹出城市选择菜单）
    {
        float cw0 = MeasureW(g, city, 15.0f, 1);
        if (cityHot) FillRound(g, 14.0f, 30.0f, cw0 + 42.0f, 28.0f, 8.0f, Color(120, 255, 255, 255));
        TextIn(g, city, RectF(20, 33, 180, 22), 15.0f, Color(255, 28, 36, 58), 1, 0, 0);
        TextIn(g, L"▾", RectF(24.0f + cw0, 33, 18, 22), 13.0f,
               cityHot ? Color(255, 42, 112, 232) : Color(190, 72, 88, 122), 0, 0, 1);
    }

    // 大号温度 + 度符号（与城市名保留间距，度符号放在数字右上角外侧，不压住数字）
    wchar_t tb[32];
    swprintf(tb, 32, L"%.0f", s.wd.temp);
    std::wstring tempStr = tb;
    TextIn(g, tempStr, RectF(20, 60, 180, 54), 52.0f, Color(255, 22, 30, 52), 1, 0, 1);
    float tw = MeasureW(g, tempStr, 52.0f, 1);
    TextIn(g, L"°", RectF(20.0f + tw - 9.0f, 60, 36, 32), 26.0f, Color(220, 62, 78, 110), 0, 0, 0);

    // 天气状况 · 体感
    std::wstring cond = WeatherDesc(s.wd.code);
    TextIn(g, cond, RectF(20, 118, 100, 22), 14.0f, Color(255, 28, 36, 58), 1, 0, 0);
    float cw = MeasureW(g, cond, 14.0f, 1);
    if (s.wd.hasFeels) {
        wchar_t fb[48];
        swprintf(fb, 48, L"体感 %.0f°", s.wd.feels);
        TextIn(g, L"  ·  " + std::wstring(fb), RectF(20.0f + cw - 6.0f, 118, 160, 22), 13.0f,
               Color(215, 72, 88, 122), 0, 0, 0);
    }

    // 天气图标
    DrawWeatherIcon(g, (float)w - 64.0f, 84.0f, 72.0f, s.wd.code);

    // 底部信息条：湿度 / 风速
    {
        const float margin = 16.0f, gap = 8.0f, ty = (float)h - 37.0f, th = 27.0f;
        const float tw2 = ((float)w - margin * 2.0f - gap) * 0.5f;
        auto tile = [&](float x, const wchar_t* label, const std::wstring& val) {
            FillRound(g, x, ty, tw2, th, 10.0f, Color(120, 255, 255, 255));
            StrokeRound(g, x + 0.5f, ty + 0.5f, tw2 - 1.0f, th - 1.0f, 10.0f, Color(46, 60, 78, 104));
            TextIn(g, label, RectF(x + 11.0f, ty - 1.0f, 40.0f, th), 11.5f, Color(200, 86, 100, 128), 0, 0, 1);
            TextIn(g, val, RectF(x + tw2 - 86.0f, ty - 1.0f, 75.0f, th), 12.0f, Color(255, 30, 38, 62), 1, 2, 1);
        };
        wchar_t hb[32], wb[32];
        swprintf(hb, 32, L"%d%%", s.wd.hum);
        swprintf(wb, 32, L"%.0f km/h", s.wd.wind);
        tile(margin, L"湿度", hb);
        tile(margin + tw2 + gap, L"风速", wb);
    }
}

// ---------------------------------------------------------------- 日历
int DaysInMonth(int y, int m) {
    static const int d[12] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12) return 30;
    if (m == 2) {
        bool leaf = (y % 4 == 0 && y % 100 != 0) || (y % 400 == 0);
        return leaf ? 29 : 28;
    }
    return d[m - 1];
}

int FirstWeekdayMon(int y, int m) {
    SYSTEMTIME st = {};
    st.wYear = (WORD)y;
    st.wMonth = (WORD)m;
    st.wDay = 1;
    FILETIME ft = {};
    if (!SystemTimeToFileTime(&st, &ft)) return 0;
    SYSTEMTIME out = {};
    FileTimeToSystemTime(&ft, &out);
    return ((int)out.wDayOfWeek + 6) % 7;
}

void CalendarInitMonth(St& s) {
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    s.calY = lt.wYear;
    s.calM = lt.wMonth;
    s.userNavigated = false;
    s.lastToday = lt.wYear * 10000 + lt.wMonth * 100 + lt.wDay;
}

void PaintCalendar(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color accGlow(255, 150, 112, 250);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 236, 228, 255), accGlow, kRadius / k);

    // 月份 + 年份
    wchar_t mb[32];
    swprintf(mb, 32, L"%d年%d月", s.calY, s.calM);
    TextIn(g, mb, RectF(20, 9, 140, 32), 19.0f, Color(255, 30, 28, 58), 1, 0, 1);

    // 「今天」按钮
    {
        float x = (float)w - 150.0f, y = 13.0f, bw = 48.0f, bh = 26.0f;
        bool hot = s.hotKey == 2, pr = s.pressKey == 2;
        if (pr) FillRound(g, x, y, bw, bh, 13.0f, Color(160, 204, 212, 242));
        else if (hot) FillRound(g, x, y, bw, bh, 13.0f, Color(215, 255, 255, 255));
        else FillRound(g, x, y, bw, bh, 13.0f, Color(120, 255, 255, 255));
        StrokeRound(g, x + 0.5f, y + 0.5f, bw - 1.0f, bh - 1.0f, 13.0f, Color(84, 56, 74, 118));
        TextIn(g, L"今天", RectF(x, y - 1.0f, bw, bh), 12.5f, Color(255, 34, 40, 66), 0, 1, 1);
    }

    auto navBtn = [&](float cx, float cy, int key, bool right) {
        const float r = 13.0f;
        bool hot = s.hotKey == key, pr = s.pressKey == key;
        if (pr) FillCircle(g, cx, cy, r, Color(160, 204, 212, 242));
        else if (hot) FillCircle(g, cx, cy, r, Color(215, 255, 255, 255));
        else FillCircle(g, cx, cy, r, Color(120, 255, 255, 255));
        Pen ring(Color(88, 56, 74, 122), 1.0f);
        g.DrawEllipse(&ring, cx - r + 0.5f, cy - r + 0.5f, r * 2.0f - 1.0f, r * 2.0f - 1.0f);
        Pen pen(Color(255, 52, 64, 100), 1.7f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        float dx = right ? 2.6f : -2.6f;
        g.DrawLine(&pen, cx - dx, cy - 4.6f, cx + dx, cy);
        g.DrawLine(&pen, cx + dx, cy, cx - dx, cy + 4.6f);
    };
    navBtn((float)w - 86.0f, 26.0f, 0, false);
    navBtn((float)w - 52.0f, 26.0f, 1, true);

    Separator(g, 18.0f, (float)w - 18.0f, 47.5f);

    // 星期表头
    static const wchar_t* kWd[7] = {L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    const float margin = 12.0f;
    const float cw = ((float)w - margin * 2.0f) / 7.0f;
    for (int col = 0; col < 7; ++col) {
        float cx = margin + col * cw + cw * 0.5f;
        TextIn(g, kWd[col], RectF(cx - cw * 0.5f, 52.0f, cw, 20.0f), 12.0f,
               col >= 5 ? Color(220, 208, 78, 128) : Color(190, 92, 104, 136), 0, 1, 1);
    }

    // 日期网格
    const float gy = 76.0f, rh = 34.0f;
    const int dim = DaysInMonth(s.calY, s.calM);
    const int first = FirstWeekdayMon(s.calY, s.calM);
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    const bool thisMonth = (lt.wYear == s.calY && lt.wMonth == s.calM);
    for (int d = 1; d <= dim; ++d) {
        int idx = first + d - 1;
        int col = idx % 7;
        int row = idx / 7;
        if (row > 5) break;
        float cx = margin + col * cw + cw * 0.5f;
        float cy = gy + row * rh + rh * 0.5f;
        bool today = thisMonth && lt.wDay == d;
        if (today) {
            FillCircle(g, cx, cy, 19.0f, Color(58, 112, 138, 255));
            FillCircleGrad(g, cx, cy, 15.0f, Color(255, 128, 152, 255), Color(255, 84, 108, 246));
        }
        Color tc = today ? Color(255, 255, 255, 255)
                         : (col >= 5 ? Color(230, 206, 78, 128) : Color(255, 34, 40, 64));
        wchar_t db[8];
        swprintf(db, 8, L"%d", d);
        TextIn(g, db, RectF(cx - 20.0f, cy - 12.0f, 40.0f, 24.0f), 14.0f, tc, today ? 1 : 0, 1, 1);
    }

    // 底部：今天日期
    Separator(g, 18.0f, (float)w - 18.0f, 282.5f);
    static const wchar_t* kWdFull[7] = {L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日"};
    std::wstring fb = L"今天 · " + std::to_wstring(lt.wMonth) + L"月" + std::to_wstring(lt.wDay) +
                      L"日 · " + kWdFull[(lt.wDayOfWeek + 6) % 7];
    TextIn(g, fb, RectF(20, 286, (float)w - 40.0f, 20.0f), 12.0f, Color(196, 88, 102, 128), 0, 0, 0);
}

// ---------------------------------------------------------------- 计算器
struct CalcParser {
    const std::wstring& s;
    size_t p = 0;
    bool ok = true;
    explicit CalcParser(const std::wstring& x) : s(x) {}
    void Skip() {
        while (p < s.size() && (s[p] == L' ' || s[p] == L'\t')) ++p;
    }
    double ParseExpr() {
        double v = ParseTerm();
        while (ok) {
            Skip();
            if (p < s.size() && (s[p] == L'+' || s[p] == L'-' || s[p] == L'−')) {
                wchar_t c = s[p++];
                double r = ParseTerm();
                v = (c == L'+') ? v + r : v - r;
            } else break;
        }
        return v;
    }
    double ParseTerm() {
        double v = ParseUnary();
        while (ok) {
            Skip();
            if (p < s.size() && (s[p] == L'×' || s[p] == L'*' || s[p] == L'÷' || s[p] == L'/')) {
                wchar_t c = s[p++];
                double r = ParseUnary();
                if (c == L'×' || c == L'*') {
                    v *= r;
                } else {
                    if (r == 0.0) { ok = false; return 0; }
                    v /= r;
                }
                continue;
            }
            break;
        }
        return v;
    }
    double ParseUnary() {
        Skip();
        if (p < s.size() && s[p] == L'+') { ++p; return ParseUnary(); }
        if (p < s.size() && (s[p] == L'-' || s[p] == L'−')) { ++p; return -ParseUnary(); }
        return ParsePrimary();
    }
    double ParsePrimary() {
        Skip();
        if (p < s.size() && s[p] == L'(') {
            ++p;
            double v = ParseExpr();
            Skip();
            if (p < s.size() && s[p] == L')') ++p;
            else ok = false;
            return v;
        }
        const wchar_t* st = s.c_str() + p;
        wchar_t* end = nullptr;
        double v = wcstod(st, &end);
        if (end == st) { ok = false; return 0; }
        p += (size_t)(end - st);
        return v;
    }
};

bool CalcEval(const std::wstring& in, double& out) {
    if (in.empty() || in.size() > 64) return false;
    CalcParser ps(in);
    double v = ps.ParseExpr();
    ps.Skip();
    if (!ps.ok || ps.p != in.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

std::wstring FmtNum(double v) {
    wchar_t b[64];
    swprintf(b, 64, L"%.10g", v);
    return b;
}

void CalcPreview(St& s) {
    s.result.clear();
    s.calcErr = false;
    double v = 0;
    if (!s.expr.empty() && CalcEval(s.expr, v)) s.result = FmtNum(v);
}

void CalcFeed(St& s, const std::wstring& tok) {
    if (tok == L"C") {
        s.expr.clear();
        s.result.clear();
        s.justEval = false;
        s.calcErr = false;
        return;
    }
    if (tok == L"←") {
        if (s.justEval) s.justEval = false;
        if (!s.expr.empty()) s.expr.pop_back();
        CalcPreview(s);
        return;
    }
    if (tok == L"=") {
        double v = 0;
        if (s.expr.empty()) return;
        if (CalcEval(s.expr, v)) {
            s.expr = FmtNum(v);
            s.result.clear();
            s.justEval = true;
            s.calcErr = false;
        } else {
            s.calcErr = true;
        }
        return;
    }
    const bool isOp = (tok == L"+" || tok == L"−" || tok == L"×" || tok == L"÷");
    if (s.expr.size() >= 32) return;
    if (s.justEval) {
        if (!isOp) s.expr.clear();
        s.justEval = false;
    }
    if (tok == L".") {
        size_t lastOp = s.expr.find_last_of(L"+−×÷(");
        size_t seg = (lastOp == std::wstring::npos) ? 0 : lastOp + 1;
        if (s.expr.find(L'.', seg) != std::wstring::npos) return;
    }
    s.expr += tok;
    CalcPreview(s);
}

void PaintCalc(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color accGlow(255, 140, 170, 250);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 236, 242, 255), accGlow, kRadius / k);

    // 标题
    TextIn(g, L"计算器", RectF(19, 12, 100, 20), 12.5f, Color(215, 70, 84, 126), 0, 0, 0);

    // 显示屏内嵌面板（浅色玻璃）
    {
        const float px = 13.0f, py = 36.0f, pw = (float)w - 26.0f, ph = 66.0f;
        FillRoundGrad(g, px, py, pw, ph, 14.0f, Color(175, 246, 250, 255), Color(125, 228, 236, 250));
        StrokeRound(g, px + 0.5f, py + 0.5f, pw - 1.0f, ph - 1.0f, 14.0f, Color(80, 64, 82, 120));

        // 小号预览 / 错误
        if (s.calcErr) {
            TextIn(g, L"表达式错误", RectF(px + 12.0f, py + 7.0f, pw - 24.0f, 18.0f), 12.0f,
                   Color(255, 216, 64, 78), 0, 2, 0);
        } else if (!s.result.empty()) {
            TextIn(g, L"= " + s.result, RectF(px + 12.0f, py + 7.0f, pw - 24.0f, 18.0f), 12.5f,
                   Color(225, 64, 114, 226), 0, 2, 0);
        }

        // 大号输入/结果
        std::wstring big = s.expr.empty() ? L"0" : s.expr;
        float px2 = 31.0f;
        while (px2 > 17.0f && MeasureW(g, big, px2, 1) > pw - 24.0f) px2 -= 1.0f;
        if (MeasureW(g, big, px2, 1) > pw - 24.0f) {
            while (big.size() > 1 && MeasureW(g, L"…" + big, px2, 1) > pw - 24.0f) big.erase(big.begin());
            big = L"…" + big;
        }
        TextIn(g, big, RectF(px + 12.0f, py + 24.0f, pw - 24.0f, 38.0f), px2,
               s.expr.empty() ? Color(190, 96, 110, 142) : Color(255, 22, 28, 52), 1, 2, 1);
    }

    // 4 x 5 键盘
    const float m = 14.0f, gap = 8.0f, top = 116.0f, kh = 54.0f;
    const float kw = ((float)w - 2.0f * m - 3.0f * gap) / 4.0f;
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int idx = r * 4 + c;
            const float x = m + c * (kw + gap);
            const float y = top + r * (kh + gap);
            const std::wstring lbl = kCalcKeys[idx];
            const bool hot = s.hotKey == idx, pr = s.pressKey == idx;
            const bool isEq = (lbl == L"=");
            const bool isOp = (c == 3 && r >= 1);
            const bool isFunc = (r == 0);
            Color txt(255, 26, 34, 58);
            Color cTop, cBot;
            if (isEq) {
                DrawGlow(g, x + kw * 0.5f, y + kh * 0.5f, kw * 1.02f, Color(70, 84, 146, 250));
                if (pr) { cTop = Color(255, 70, 118, 240); cBot = Color(255, 50, 92, 222); }
                else if (hot) { cTop = Color(255, 132, 180, 255); cBot = Color(255, 90, 140, 252); }
                else { cTop = Color(255, 112, 164, 255); cBot = Color(255, 78, 126, 248); }
                txt = Color(255, 255, 255, 255);
            } else if (isOp) {
                if (pr) { cTop = Color(255, 70, 104, 200); cBot = Color(255, 54, 86, 180); }
                else if (hot) { cTop = Color(255, 108, 148, 252); cBot = Color(255, 82, 120, 238); }
                else { cTop = Color(255, 86, 122, 234); cBot = Color(255, 66, 100, 214); }
                txt = Color(255, 255, 255, 255);
            } else if (isFunc) {
                if (idx == 0) {
                    // C：淡珊瑚红
                    if (pr) { cTop = Color(255, 238, 132, 144); cBot = Color(255, 222, 110, 124); }
                    else if (hot) { cTop = Color(255, 255, 192, 200); cBot = Color(255, 250, 170, 180); }
                    else { cTop = Color(255, 255, 218, 224); cBot = Color(255, 250, 196, 205); }
                    txt = Color(255, 198, 52, 66);
                } else {
                    // ← ( )
                    if (pr) { cTop = Color(255, 190, 206, 234); cBot = Color(255, 172, 190, 222); }
                    else if (hot) { cTop = Color(255, 255, 255, 255); cBot = Color(255, 236, 242, 252); }
                    else { cTop = Color(255, 246, 248, 254); cBot = Color(255, 228, 235, 248); }
                    txt = Color(255, 52, 66, 100);
                }
            } else {
                if (pr) { cTop = Color(255, 196, 210, 236); cBot = Color(255, 180, 196, 226); }
                else if (hot) { cTop = Color(255, 255, 255, 255); cBot = Color(255, 240, 244, 252); }
                else { cTop = Color(255, 250, 251, 255); cBot = Color(255, 232, 238, 250); }
                txt = Color(255, 26, 34, 58);
            }
            FillRoundGrad(g, x, y, kw, kh, 13.0f, cTop, cBot);
            // 描边：等号键白高光，其它淡灰蓝边
            Color bd = isEq ? Color(130, 255, 255, 255) : (isOp ? Color(80, 255, 255, 255) : Color(84, 62, 80, 126));
            if (hot && !isEq && !isOp) bd = Color(110, 70, 90, 140);
            StrokeRound(g, x + 0.5f, y + 0.5f, kw - 1.0f, kh - 1.0f, 13.0f, bd);
            float fpx = lbl.size() == 1 ? ((isOp || isEq) ? 24.0f : 20.0f) : 17.0f;
            TextIn(g, lbl, RectF(x, y - 1.0f, kw, kh), fpx, txt, (isOp || isEq) ? 1 : 0, 1, 1);
        }
    }
}

// ---------------------------------------------------------------- 便签
void PaintNote(Graphics& g, St& s) {
    const int w = s.w, h = s.h;
    const Color accGlow(255, 255, 198, 118);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 250, 240, 224), accGlow, kRadius);

    FillCircle(g, 22.0f, 27.0f, 3.0f, Color(245, 232, 156, 40));
    TextIn(g, L"便签", RectF(31, 15, 90, 24), 13.0f, Color(225, 72, 62, 38), 0, 0, 0);

    // 清空按钮
    bool hot = s.hotKey == 0, pr = s.pressKey == 0;
    if (hot || pr) FillRound(g, (float)w - 58.0f, 13.0f, 42.0f, 24.0f, 12.0f,
                             pr ? Color(150, 220, 226, 244) : Color(205, 255, 255, 255));
    TextIn(g, L"清空", RectF((float)w - 58.0f, 12.0f, 42.0f, 24.0f), 12.0f,
           hot ? Color(255, 216, 70, 82) : Color(205, 106, 100, 104), 0, 1, 1);

    // 输入区底板（子 EDIT 背景色与它一致 RGB(236,240,248)）
    FillRound(g, 12.0f, 40.0f, (float)w - 24.0f, (float)h - 52.0f, 12.0f, Color(255, 236, 240, 248));
    StrokeRound(g, 12.5f, 40.5f, (float)w - 25.0f, (float)h - 53.0f, 12.0f, Color(74, 64, 80, 122));
}
// ---------------------------------------------------------------- 截图小组件
void PaintShot(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color acc(235, 48, 112, 232);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 228, 237, 255),
                 Color(255, 126, 176, 250), kRadius / k);

    FillCircle(g, 22.0f, 27.0f, 3.0f, acc);
    TextIn(g, L"截图", RectF(31, 15, 90, 24), 13.0f, Color(225, 48, 96, 204), 0, 0, 0);
    // 右上角小相机图标
    {
        const float cx = (float)w - 30.0f, cy = 27.0f;
        FillRound(g, cx - 10.0f, cy - 6.0f, 20.0f, 13.0f, 4.0f, Color(190, 255, 255, 255));
        StrokeRound(g, cx - 9.5f, cy - 5.5f, 19.0f, 12.0f, 4.0f, Color(140, 60, 84, 128));
        FillCircle(g, cx, cy + 0.5f, 3.6f, Color(255, 72, 96, 150));
        FillCircle(g, cx, cy + 0.5f, 1.6f, Color(255, 255, 255, 255));
    }

    // 主按钮：区域截图
    {
        const float bx = 16.0f, by = 52.0f, bw = (float)w - 32.0f, bh = 60.0f;
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        FillRoundGrad(g, bx, by, bw, bh, 14.0f,
                      pr ? Color(255, 58, 120, 224) : (hot ? Color(255, 88, 152, 255) : Color(255, 72, 132, 240)),
                      pr ? Color(255, 40, 96, 196) : Color(255, 52, 108, 220));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 14.0f, Color(120, 255, 255, 255));
        // 裁剪框图标
        const float ix = bx + 30.0f, iy = by + bh * 0.5f;
        Pen pen(Color(255, 255, 255, 255), 2.0f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        g.DrawLine(&pen, ix - 9.0f, iy - 7.0f, ix - 2.0f, iy - 7.0f);
        g.DrawLine(&pen, ix - 9.0f, iy - 7.0f, ix - 9.0f, iy);
        g.DrawLine(&pen, ix + 9.0f, iy - 3.0f, ix + 9.0f, iy + 7.0f);
        g.DrawLine(&pen, ix + 2.0f, iy + 7.0f, ix + 9.0f, iy + 7.0f);
        g.DrawLine(&pen, ix - 7.0f, iy - 4.0f, ix + 8.0f, iy + 4.0f);
        g.DrawLine(&pen, ix + 7.0f, iy - 4.0f, ix - 8.0f, iy + 4.0f);
        TextIn(g, L"区域截图", RectF(bx + 58.0f, by + 9.0f, bw - 70.0f, 24.0f), 16.0f,
               Color(255, 255, 255, 255), 1, 0, 0);
        TextIn(g, g_shotHotkeyLabel + L" 快捷截图，拖动框选后标注", RectF(bx + 58.0f, by + 33.0f, bw - 70.0f, 18.0f), 11.5f,
               Color(220, 255, 255, 255), 0, 0, 0);
    }

    // 次按钮：全屏截图
    {
        const float bx = 16.0f, by = 122.0f, bw = (float)w - 32.0f, bh = 38.0f;
        const bool hot = s.hotKey == 1, pr = s.pressKey == 1;
        FillRound(g, bx, by, bw, bh, 12.0f, pr ? Color(160, 214, 222, 244) : (hot ? Color(225, 255, 255, 255) : Color(125, 255, 255, 255)));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 12.0f, Color(56, 60, 78, 110));
        TextIn(g, L"全屏截图", RectF(bx, by - 1.0f, bw, bh), 14.0f,
               hot ? Color(255, 42, 112, 232) : Color(255, 42, 68, 108), 1, 1, 1);
    }

    std::wstring msg = (!s.shotMsg.empty() && GetTickCount() < s.shotMsgUntil)
                           ? s.shotMsg
                           : L"截取后复制到剪贴板，可直接粘贴到输入框";
    TextIn(g, msg, RectF(16.0f, 164.0f, (float)w - 32.0f, 16.0f), 11.5f,
           (!s.shotMsg.empty() && GetTickCount() < s.shotMsgUntil) ? Color(230, 42, 112, 232)
                                                                   : Color(190, 72, 88, 122),
           0, 1, 1);
}

void PaintWidget(Graphics& g, St& s, int lw, int lh) {
    if (s.id == kWeather) PaintWeather(g, s, lw, lh);
    else if (s.id == kCalendar) PaintCalendar(g, s, lw, lh);
    else if (s.id == kNote) PaintNote(g, s);
    else if (s.id == kShot) PaintShot(g, s, lw, lh);
    else PaintCalc(g, s, lw, lh);
}

// ---------------------------------------------------------------- 命中 / 交互
bool InRect(float x, float y, float rx, float ry, float rw, float rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

int BaseH(int id) {
    if (id == kWeather) return 184;
    if (id == kCalendar) return 316;
    if (id == kCalculator) return 432;
    if (id == kShot) return 184;
    return 300;
}

bool InGrip(const St& s, int x, int y) {
    return x >= s.w - 18 && x < s.w && y >= s.h - 18 && y < s.h;
}

int HitKey(const St& s, int px, int py) {
    float fx = (float)px, fy = (float)py;
    float w = (float)s.w;
    if (s.id != kNote) {
        float k = (float)s.w / (float)kBaseW;
        if (k <= 0.0f) k = 1.0f;
        fx /= k;
        fy /= k;
        w = (float)kBaseW;
    }
    if (s.id == kWeather) {
        if (InRect(fx, fy, w - 48.0f, 10.0f, 36.0f, 34.0f)) return 0;
        if (InRect(fx, fy, 14.0f, 35.0f, 170.0f, 30.0f)) return 1;   // 城市名：手动选择城市
        return -1;
    }
    if (s.id == kNote) {
        return InRect(fx, fy, w - 58.0f, 10.0f, 42.0f, 30.0f) ? 0 : -1;
    }
    if (s.id == kShot) {
        if (InRect(fx, fy, 16.0f, 52.0f, w - 32.0f, 60.0f)) return 0;    // 区域截图
        if (InRect(fx, fy, 16.0f, 122.0f, w - 32.0f, 38.0f)) return 1;   // 全屏截图
        return -1;
    }
    if (s.id == kCalendar) {
        if (InRect(fx, fy, w - 150.0f, 11.0f, 48.0f, 30.0f)) return 2;
        if (InRect(fx, fy, w - 99.0f, 12.0f, 26.0f, 28.0f)) return 0;
        if (InRect(fx, fy, w - 65.0f, 12.0f, 26.0f, 28.0f)) return 1;
        return -1;
    }
    const float m = 14.0f, gap = 8.0f, top = 116.0f, kh = 54.0f;
    const float kw = (w - 2.0f * m - 3.0f * gap) / 4.0f;
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 4; ++c) {
            float rx = m + c * (kw + gap);
            float ry = top + r * (kh + gap);
            if (InRect(fx, fy, rx, ry, kw, kh)) return r * 4 + c;
        }
    }
    return -1;
}

// 右下角缩放拖动指示（三条斜线）
void DrawResizeGrip(Graphics& g, int w, int h, bool hot) {
    Pen pen(hot ? Color(215, 42, 96, 204) : Color(120, 66, 84, 112), 1.4f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    for (int i = 0; i < 3; ++i) {
        float a = 15.0f - i * 5.0f;
        g.DrawLine(&pen, (float)w - a, (float)h - 4.0f, (float)w - 4.0f, (float)h - a);
    }
}

// ---------------------------------------------------------------- 便签存取
std::wstring NotePath(int idx) {
    if (idx <= 1) return g_cfgDir + L"note.txt";
    return g_cfgDir + L"note" + std::to_wstring(idx) + L".txt";
}

std::wstring GetEditText(HWND e) {
    if (!e) return L"";
    int len = GetWindowTextLengthW(e);
    if (len <= 0) return L"";
    std::wstring t((size_t)len + 1, L'\0');
    int n = GetWindowTextW(e, &t[0], len + 1);
    t.resize((size_t)(n > 0 ? n : 0));
    return t;
}

void SaveNoteText(const std::wstring& path, const std::wstring& text) {
    if (path.empty()) return;
    int n = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    std::string u(n > 0 ? (size_t)n : 0, '\0');
    if (n > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &u[0], n, nullptr, nullptr);
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    if (!u.empty()) fwrite(u.data(), 1, u.size(), f);
    fclose(f);
}

std::wstring LoadNoteText(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return L"";
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 200000) { fclose(f); return L""; }
    std::string u((size_t)sz, '\0');
    size_t rd = fread(&u[0], 1, (size_t)sz, f);
    fclose(f);
    u.resize(rd);
    size_t off = 0;
    if (u.size() >= 3 && (unsigned char)u[0] == 0xEF && (unsigned char)u[1] == 0xBB && (unsigned char)u[2] == 0xBF) off = 3;
    int n = MultiByteToWideChar(CP_UTF8, 0, u.c_str() + off, (int)(u.size() - off), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, u.c_str() + off, (int)(u.size() - off), &w[0], n);
    return w;
}

void SaveNoteNow(St& s) {
    if (s.id != kNote || !s.edit) return;
    SaveNoteText(s.notePath, GetEditText(s.edit));
    s.noteDirty = false;
}

void ClearNote(St& s) {
    if (s.id != kNote || !s.edit) return;
    SetWindowTextW(s.edit, L"");
    SaveNoteNow(s);
    if (s.hwnd) KillTimer(s.hwnd, kTimerSave);
}

// ---------------------------------------------------------------- 尺寸 / 缩放
// 编辑框宿主应该插到「便签窗口正上方」：SetWindowPos 的 hwndInsertAfter 是「排在被移动窗口下面」的参照，
// 要放在 owner 上面必须传「owner 上面紧邻的那个窗口」（没有就用 HWND_TOP）。
// 旧代码传 owner 自身，结果宿主被插到分层便签窗口底下，整片被盖住/点不到 → 便签无法输入文字。
HWND NoteHostInsertAfter(HWND owner, HWND self) {
    HWND above = GetWindow(owner, GW_HWNDPREV);
    if (above == self) return nullptr;            // 已经在正上方
    if (above && (GetWindowLongPtrW(above, GWL_EXSTYLE) & WS_EX_TOPMOST)) above = nullptr;
    return above ? above : HWND_TOP;
}

void ApplyNoteEditPadding(HWND e, int ew, int eh) {
    if (!e) return;
    RECT fr = { 10, 8, ew - 10, eh - 8 };
    SendMessageW(e, EM_SETRECTNP, 0, (LPARAM)&fr);
}

void SyncNoteEdit(St& s) {
    if (s.id != kNote || !s.editHost || !s.hwnd) return;
    RECT rc = {};
    if (!GetWindowRect(s.hwnd, &rc)) return;
    int ex = 22, ey = 49, ew = s.w - 44, eh = s.h - 69;
    if (ew < 40 || eh < 30) return;
    const int tx = rc.left + ex, ty = rc.top + ey;
    RECT hr = {};
    GetWindowRect(s.editHost, &hr);
    const bool sameRect = (hr.left == tx && hr.top == ty &&
                           (hr.right - hr.left) == ew && (hr.bottom - hr.top) == eh);
    const bool zOk = (GetWindow(s.hwnd, GW_HWNDPREV) == s.editHost);
    if (sameRect && zOk && IsWindowVisible(s.editHost)) {
        if (s.edit) {
            RECT er = {};
            GetWindowRect(s.edit, &er);
            if ((er.right - er.left) != ew || (er.bottom - er.top) != eh) {
                MoveWindow(s.edit, 0, 0, ew, eh, TRUE);
                ApplyNoteEditPadding(s.edit, ew, eh);
            }
        }
        return;
    }
    UINT flags = SWP_NOACTIVATE | SWP_SHOWWINDOW;
    HWND ins = HWND_TOP;
    if (zOk) flags |= SWP_NOZORDER;              // 只在几何变化：别动 z 序，避免闪一下
    else {
        ins = NoteHostInsertAfter(s.hwnd, s.editHost);
        if (!ins) { flags |= SWP_NOZORDER; ins = HWND_TOP; }
    }
    if (sameRect) flags |= SWP_NOSIZE;
    SetWindowPos(s.editHost, ins, tx, ty, ew, eh, flags);
    HRGN rgn = CreateRoundRectRgn(0, 0, ew + 1, eh + 1, 16, 16);
    if (rgn) SetWindowRgn(s.editHost, rgn, TRUE);
    if (s.edit) {
        MoveWindow(s.edit, 0, 0, ew, eh, TRUE);
        ApplyNoteEditPadding(s.edit, ew, eh);
    }
}

void ApplyWindowRegion(HWND h, int w, int h2) {
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h2 + 1, (int)(kRadius * 2.0f), (int)(kRadius * 2.0f));
    if (rgn) SetWindowRgn(h, rgn, TRUE);
}

void NormalizeSize(St& s) {
    if (s.id == kNote) {
        s.w = max(200, min(s.w, 900));
        s.h = max(150, min(s.h, 900));
    } else {
        s.w = max(220, min(s.w, 560));
        s.h = (int)((double)BaseH(s.id) * s.w / (double)kBaseW + 0.5);
    }
}

void ApplySize(St& s, int nw, int nh) {
    if (s.id == kNote) {
        nw = max(200, min(nw, 900));
        nh = max(150, min(nh, 900));
    } else {
        nw = max(220, min(nw, 560));
        nh = (int)((double)BaseH(s.id) * nw / (double)kBaseW + 0.5);
    }
    s.w = nw;
    s.h = nh;
    if (!s.hwnd) return;
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    s.x = max((int)wa.left, min(s.x, (int)wa.right - s.w));
    s.y = max((int)wa.top, min(s.y, (int)wa.bottom - s.h));
    SetWindowPos(s.hwnd, nullptr, s.x, s.y, s.w, s.h, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyWindowRegion(s.hwnd, s.w, s.h);
    if (s.id == kNote) SyncNoteEdit(s);
    InvalidateRect(s.hwnd, nullptr, TRUE);
}

// ---------------------------------------------------------------- 位置 / 配置
void DefaultPos(int id, int& x, int& y, int noteIdx = 0) {
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (id == kWeather)       { x = wa.right - 328; y = wa.bottom - 578; }
    else if (id == kCalendar) { x = wa.right - 328; y = wa.bottom - 370; }
    else if (id == kNote) {
        int off = ((max(noteIdx, 1) - 1) % 8) * 28;
        x = wa.right - 976 + off;
        y = wa.bottom - 480 + off;
    }
    else if (id == kShot)    { x = wa.right - 328; y = wa.bottom - 820; } else                    { x = wa.right - 652; y = wa.bottom - 480; }
}

void ClampToWork(St& s) {
    // 贴边/多屏位置保持原样不重置：只要窗口还有 ≥60x30 在虚拟屏幕内就直接保留；
    // 只有位置彻底跑丢（换过分辨率/拔掉副屏）才拉回主屏工作区。
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    RECT r = { s.x, s.y, s.x + s.w, s.y + s.h };
    RECT vr = { vx, vy, vx + vw, vy + vh };
    RECT inter = {};
    if (IntersectRect(&inter, &r, &vr) &&
        (inter.right - inter.left) >= 60 && (inter.bottom - inter.top) >= 30)
        return;
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    s.x = max((int)wa.left, min(s.x, (int)wa.right - s.w));
    s.y = max((int)wa.top, min(s.y, (int)wa.bottom - s.h));
}

St* FindNote(int idx) {
    for (St* n : g_notes) if (n->noteIndex == idx) return n;
    return nullptr;
}

St* MakeNote(int idx) {
    St* s = new St();
    s->id = kNote;
    s->noteIndex = idx;
    s->notePath = NotePath(idx);
    s->w = kBaseW;
    s->h = BaseH(kNote);
    DefaultPos(kNote, s->x, s->y, idx);
    ClampToWork(*s);
    g_notes.push_back(s);
    if (idx >= g_nextNoteSeq) g_nextNoteSeq = idx + 1;
    return s;
}

void SaveIni() {
    if (g_ini.empty()) return;
    FILE* f = _wfopen(g_ini.c_str(), L"w");
    if (!f) return;
    auto line = [&](const char* key, const St& s) {
        fprintf(f, "%s=%d|%d|%d|%d|%d\n", key, s.open ? 1 : 0, s.x, s.y, s.w, s.h);
    };
    line("weather", g_w[kWeather]);
    if (g_w[kWeather].wManual) {
        std::string u8 = WideToUtf8(g_w[kWeather].wCity);
        fprintf(f, "wcity=1|%.4f|%.4f|%s\n", g_w[kWeather].wLat, g_w[kWeather].wLon, u8.c_str());
    } else {
        fprintf(f, "wcity=0\n");
    }
    line("calendar", g_w[kCalendar]);
    line("calculator", g_w[kCalculator]);
    line("shot", g_w[kShot]);
    for (size_t i = 0; i < g_notes.size(); ++i) {
        St* n = g_notes[i];
        char key[32];
        if (n->noteIndex <= 1) lstrcpyA(key, "note");
        else sprintf(key, "note%d", n->noteIndex);
        line(key, *n);
    }
    fclose(f);
}

void LoadIni() {
    FILE* f = _wfopen(g_ini.c_str(), L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        if (!strcmp(line, "wcity")) {
            // wcity=0（自动定位） 或 wcity=1|lat|lon|城市名(UTF-8)
            const char* v = eq + 1;
            g_w[kWeather].wManual = false;
            g_w[kWeather].wCity.clear();
            g_w[kWeather].wLat = g_w[kWeather].wLon = 0.0;
            if (*v == '1') {
                const char* p = v + 1;
                if (*p == '|') ++p;
                char* e1 = nullptr;
                const double la = strtod(p, &e1);
                if (e1 && *e1 == '|') {
                    char* e2 = nullptr;
                    const double lo = strtod(e1 + 1, &e2);
                    if (e2 && *e2 == '|') {
                        std::string name(e2 + 1);
                        while (!name.empty() && (name.back() == '\r' || name.back() == '\n')) name.pop_back();
                        std::wstring wn = Utf8ToWide(name);
                        if (!wn.empty()) {
                            g_w[kWeather].wManual = true;
                            g_w[kWeather].wLat = la;
                            g_w[kWeather].wLon = lo;
                            g_w[kWeather].wCity = wn;
                        }
                    }
                }
            }
            continue;
        }
        int id = -1, nidx = 0;
        if (!strcmp(line, "weather")) id = kWeather;
        else if (!strcmp(line, "calendar")) id = kCalendar;
        else if (!strcmp(line, "calculator")) id = kCalculator;
        else if (!strcmp(line, "shot")) id = kShot;
        else if (!strcmp(line, "note")) { id = kNote; nidx = 1; }
        else if (!strncmp(line, "note", 4) && line[4] >= '1' && line[4] <= '9') { id = kNote; nidx = atoi(line + 4); }
        if (id < 0) continue;
        int en = 0, x = 0, y = 0, wv = 0, hv = 0;
        int got = sscanf(eq + 1, "%d|%d|%d|%d|%d", &en, &x, &y, &wv, &hv);
        if (got < 1) continue;
        St* s = nullptr;
        if (id == kNote) {
            if (nidx <= 0) continue;
            s = FindNote(nidx);
            if (!s) s = MakeNote(nidx);
        } else {
            s = &g_w[id];
        }
        s->open = (en != 0);
        if (got >= 3 && (x != 0 || y != 0)) { s->x = x; s->y = y; }
        if (got >= 5 && wv >= 100 && hv >= 100) {
            s->w = wv;
            s->h = hv;
            NormalizeSize(*s);
        }
    }
    fclose(f);
}

void SavePos(St& s) {
    RECT rc = {};
    if (GetWindowRect(s.hwnd, &rc)) {
        s.x = rc.left;
        s.y = rc.top;
    }
    SaveIni();
}

// ---------------------------------------------------------------- 天气：手动选择城市
struct CityPreset { const wchar_t* name; double lat, lon; };
const CityPreset kCityPresets[] = {
    { L"合肥", 31.8206, 117.2290 }, { L"北京", 39.9042, 116.4074 }, { L"上海", 31.2304, 121.4737 },
    { L"广州", 23.1291, 113.2644 }, { L"深圳", 22.5431, 114.0579 }, { L"杭州", 30.2741, 120.1551 },
    { L"南京", 32.0603, 118.7969 }, { L"武汉", 30.5928, 114.3055 }, { L"成都", 30.5728, 104.0668 },
    { L"重庆", 29.5630, 106.5516 }, { L"天津", 39.0842, 117.2009 }, { L"西安", 34.3416, 108.9398 },
    { L"苏州", 31.2989, 120.5853 }, { L"郑州", 34.7466, 113.6254 }, { L"长沙", 28.2282, 112.9388 },
    { L"青岛", 36.0671, 120.3826 }, { L"沈阳", 41.8057, 123.4315 }, { L"大连", 38.9140, 121.6147 },
    { L"厦门", 24.4798, 118.0894 }, { L"福州", 26.0745, 119.2965 }, { L"济南", 36.6512, 117.1201 },
    { L"昆明", 25.0389, 102.7183 }, { L"哈尔滨", 45.8038, 126.5349 }, { L"长春", 43.8171, 125.3235 },
    { L"石家庄", 38.0428, 114.5149 }, { L"太原", 37.8706, 112.5489 }, { L"南昌", 28.6820, 115.8579 },
    { L"贵阳", 26.6470, 106.6302 }, { L"南宁", 22.8170, 108.3665 }, { L"兰州", 36.0611, 103.8343 },
    { L"海口", 20.0440, 110.1999 }, { L"乌鲁木齐", 43.8256, 87.6168 }, { L"呼和浩特", 40.8424, 111.7490 },
    { L"银川", 38.4872, 106.2309 }, { L"西宁", 36.6171, 101.7782 }, { L"拉萨", 29.6500, 91.1000 },
};

struct CityDlgState {
    HWND hwnd = nullptr, edit = nullptr;
    bool done = false, ok = false;
    std::wstring text;
};
CityDlgState* g_cityDlg = nullptr;

LRESULT CALLBACK CityDlgProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == 1) {
            if (g_cityDlg && g_cityDlg->edit) {
                const int len = GetWindowTextLengthW(g_cityDlg->edit);
                std::wstring t((size_t)len + 1, L'\0');
                const int n = GetWindowTextW(g_cityDlg->edit, &t[0], len + 1);
                t.resize((size_t)(n > 0 ? n : 0));
                g_cityDlg->text = t;
            }
            if (g_cityDlg) g_cityDlg->ok = true;
            DestroyWindow(h);
            return 0;
        }
        if (id == 2 || id == IDCANCEL) { DestroyWindow(h); return 0; }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (g_cityDlg) g_cityDlg->done = true;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

std::wstring TrimW(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' || s[a] == 0x3000)) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n' || s[b - 1] == 0x3000)) --b;
    return s.substr(a, b - a);
}

bool PromptCityName(HWND owner, std::wstring& out) {
    RECT orc = {};
    if (!GetWindowRect(owner, &orc)) return false;
    const int x = (orc.left + orc.right) / 2 - 170;
    const int y = (orc.top + orc.bottom) / 2 - 80;
    CityDlgState st;
    g_cityDlg = &st;
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME, L"WmCityDlg", L"手动选择城市",
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, 348, 178,
                             owner, nullptr, g_inst, nullptr);
    if (!h) { g_cityDlg = nullptr; return false; }
    st.hwnd = h;
    HWND lab = CreateWindowExW(0, L"STATIC", L"输入城市名称（中文，如：合肥、北京、上海）", WS_CHILD | WS_VISIBLE,
                               16, 14, 310, 20, h, nullptr, g_inst, nullptr);
    HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                              16, 40, 310, 26, h, (HMENU)100, g_inst, nullptr);
    HWND ok = CreateWindowExW(0, L"BUTTON", L"确定", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                              162, 82, 80, 28, h, (HMENU)1, g_inst, nullptr);
    HWND ca = CreateWindowExW(0, L"BUTTON", L"取消", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                              248, 82, 78, 28, h, (HMENU)2, g_inst, nullptr);
    if (g_noteFont) {
        SendMessageW(lab, WM_SETFONT, (WPARAM)g_noteFont, TRUE);
        SendMessageW(ed, WM_SETFONT, (WPARAM)g_noteFont, TRUE);
        SendMessageW(ok, WM_SETFONT, (WPARAM)g_noteFont, TRUE);
        SendMessageW(ca, WM_SETFONT, (WPARAM)g_noteFont, TRUE);
    }
    st.edit = ed;
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(ed);
    MSG m;
    while (!st.done && IsWindow(h)) {
        const BOOL r = GetMessageW(&m, nullptr, 0, 0);
        if (r <= 0) {
            if (r == 0) PostQuitMessage((int)m.wParam);
            break;
        }
        if (!IsDialogMessageW(h, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    g_cityDlg = nullptr;
    out = TrimW(st.text);
    return st.ok && !out.empty();
}

void ApplyWeatherCity(St& s, bool manual, const std::wstring& name, double lat, double lon) {
    s.wManual = manual;
    if (manual) { s.wCity = name; s.wLat = lat; s.wLon = lon; }
    else { s.wCity.clear(); s.wLat = s.wLon = 0.0; }
    s.wFetching = false;
    if (s.hwnd) KillTimer(s.hwnd, kTimerSpin);
    s.wHave = false;
    s.wd = WeatherData();
    if (manual) s.wd.city = name;
    s.wErr.clear();
    SaveIni();
    FetchWeather(s);
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void ShowCityMenu(St& s) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING | (s.wManual ? 0 : MF_CHECKED), 1, L"自动定位（按当前网络位置）");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    const int n = (int)(sizeof(kCityPresets) / sizeof(kCityPresets[0]));
    for (int i = 0; i < n; ++i) {
        const bool cur = s.wManual && s.wCity == kCityPresets[i].name;
        AppendMenuW(m, MF_STRING | (cur ? MF_CHECKED : 0), 100 + i, kCityPresets[i].name);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, L"自定义城市…");
    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(s.hwnd);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, s.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        ApplyWeatherCity(s, false, L"", 0, 0);
    } else if (cmd == 2) {
        std::wstring name;
        if (PromptCityName(s.hwnd, name)) ApplyWeatherCity(s, true, name, 0, 0);
    } else if (cmd >= 100 && cmd < 100 + n) {
        const CityPreset& c = kCityPresets[cmd - 100];
        ApplyWeatherCity(s, true, c.name, c.lat, c.lon);
    }
}

// ---------------------------------------------------------------- 截图引擎（区域 / 全屏 + 保存 PNG + 复制剪贴板）
HBITMAP g_shotBmp = nullptr;
void* g_shotBits = nullptr;
int g_shotW = 0, g_shotH = 0, g_shotVx = 0, g_shotVy = 0;
enum ShotTool { ST_SELECT = 0, ST_RECT, ST_ELLIPSE, ST_ARROW, ST_PEN, ST_MOSAIC, ST_TEXT };
struct ShotAnno {
    int type = ST_RECT;
    RECT r = { 0, 0, 0, 0 };
    POINT a = { 0, 0 }, b = { 0, 0 };
    std::vector<POINT> pts;
    std::wstring text;
};
struct ShotSelState {
    HWND hwnd = nullptr;
    bool dragging = false;          // 正在拖拽框选新区域
    bool hasSel = false;
    POINT p0 = { 0, 0 }, p1 = { 0, 0 };
    bool done = false;
    int tool = ST_SELECT;
    bool drawing = false;
    POINT d0 = { 0, 0 }, d1 = { 0, 0 };
    std::vector<POINT> penPts;
    bool textActive = false;
    POINT textPos = { 0, 0 };
    std::wstring textBuf;
    std::vector<ShotAnno> annos;
    int hoverBtn = -1;
    int pressedBtn = -1;
    bool autoPaste = false;         // 点 ✅ 完成后自动粘贴到截图前的当前输入框
    std::wstring toast;
    DWORD toastUntil = 0;
} g_shotSel;

bool CaptureVirtualScreen() {
    if (g_shotBmp) { DeleteObject(g_shotBmp); g_shotBmp = nullptr; g_shotBits = nullptr; }
    g_shotVx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_shotVy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_shotW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g_shotH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (g_shotW <= 0 || g_shotH <= 0) return false;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = g_shotW;
    bi.bmiHeader.biHeight = -g_shotH;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC sdc = GetDC(nullptr);
    if (!sdc) return false;
    g_shotBmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &g_shotBits, nullptr, 0);
    HDC mdc = CreateCompatibleDC(sdc);
    bool ok = false;
    if (g_shotBmp && g_shotBits && mdc) {
        HGDIOBJ old = SelectObject(mdc, g_shotBmp);
        ok = BitBlt(mdc, 0, 0, g_shotW, g_shotH, sdc, g_shotVx, g_shotVy, SRCCOPY | CAPTUREBLT) != 0;
        SelectObject(mdc, old);
        if (ok) {
            DWORD* px = (DWORD*)g_shotBits;
            const size_t n = (size_t)g_shotW * (size_t)g_shotH;
            for (size_t i = 0; i < n; ++i) px[i] |= 0xFF000000u;   // 存 PNG 需要不透明 alpha
        }
    }
    if (mdc) DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
    if (!ok && g_shotBmp) { DeleteObject(g_shotBmp); g_shotBmp = nullptr; g_shotBits = nullptr; }
    return ok;
}

void DimScreenRect(HDC dc, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    static HDC oneDC = nullptr;
    static HBITMAP oneBmp = nullptr;
    if (!oneDC) {
        oneDC = CreateCompatibleDC(nullptr);
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 1;
        bi.bmiHeader.biHeight = 1;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        oneBmp = CreateDIBSection(oneDC, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (oneBmp && bits) { *(DWORD*)bits = 0xFF000000u; SelectObject(oneDC, oneBmp); }
    }
    if (!oneDC || !oneBmp) return;
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 118, 0 };
    AlphaBlend(dc, x, y, w, h, oneDC, 0, 0, 1, 1, bf);
}

HBITMAP CropShot(int x, int y, int w, int h);
void DeliverShot(St* s, HBITMAP bmp, int w, int h);
void DeliverShotClipboard(St* s, HBITMAP bmp, int w, int h);
void CopyShotToClipboard(HBITMAP bmp, int w, int h);
HBITMAP BuildShotResult();

const int kShotToolCount = 10;   // 0矩形 1椭圆 2箭头 3画笔 4马赛克 5文字 6撤销 7保存 8取消 9完成
struct ShotBarLayout { RECT bar = { 0, 0, 0, 0 }; RECT btn[kShotToolCount]; };

ShotBarLayout CalcShotBar(int W, int H, int x0, int y0, int x1, int y1) {
    ShotBarLayout L;
    const int bw = 34, bh = 42, gap = 2, pad = 8, barH = 46;
    const int barW = pad * 2 + kShotToolCount * bw + (kShotToolCount - 1) * gap;
    int bx = (x0 + x1) / 2 - barW / 2;
    bx = max(4, min(bx, W - barW - 4));
    int by = y1 + 10;
    if (by + barH > H - 6) by = y0 - barH - 10;
    if (by < 4) by = H - barH - 6;
    if (by < 4) by = 4;
    L.bar = { bx, by, bx + barW, by + barH };
    for (int i = 0; i < kShotToolCount; ++i) {
        const int x = bx + pad + i * (bw + gap);
        const int y = by + (barH - bh) / 2;
        L.btn[i] = { x, y, x + bw, y + bh };
    }
    return L;
}

int ShotHitButton(POINT pt) {
    if (!g_shotSel.hasSel) return -1;
    const int x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), x1 = max(g_shotSel.p0.x, g_shotSel.p1.x);
    const int y0 = min(g_shotSel.p0.y, g_shotSel.p1.y), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    const ShotBarLayout L = CalcShotBar(g_shotW, g_shotH, x0, y0, x1, y1);
    if (!PtInRect(&L.bar, pt)) return -1;
    for (int i = 0; i < kShotToolCount; ++i)
        if (PtInRect(&L.btn[i], pt)) return i;
    return -2;
}

bool ShotPtInSel(POINT pt) {
    if (!g_shotSel.hasSel) return false;
    const int x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), x1 = max(g_shotSel.p0.x, g_shotSel.p1.x);
    const int y0 = min(g_shotSel.p0.y, g_shotSel.p1.y), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    return pt.x >= x0 && pt.x <= x1 && pt.y >= y0 && pt.y <= y1;
}

POINT ShotClampPt(POINT pt) {
    const LONG x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), x1 = max(g_shotSel.p0.x, g_shotSel.p1.x);
    const LONG y0 = min(g_shotSel.p0.y, g_shotSel.p1.y), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    pt.x = max(x0, min(pt.x, x1));
    pt.y = max(y0, min(pt.y, y1));
    return pt;
}

// 生成一块像素化的马赛克位图（从原始截图 g_shotBits 的 (sx,sy) 起取 w×h）
HBITMAP MakeShotMosaic(int sx, int sy, int w, int h, int block = 12) {
    if (!g_shotBits || w <= 0 || h <= 0) return nullptr;
    sx = max(0, min(sx, g_shotW - 1));
    sy = max(0, min(sy, g_shotH - 1));
    w = min(w, g_shotW - sx);
    h = min(h, g_shotH - sy);
    if (w <= 0 || h <= 0) return nullptr;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC sdc = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, sdc);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); return nullptr; }
    const BYTE* src = (const BYTE*)g_shotBits;
    BYTE* dst = (BYTE*)bits;
    for (int by = 0; by < h; by += block) {
        const int bh = min(block, h - by);
        for (int bx = 0; bx < w; bx += block) {
            const int bw = min(block, w - bx);
            unsigned long long sr = 0, sg = 0, sb = 0;
            int cnt = 0;
            for (int yy = 0; yy < bh; ++yy) {
                const BYTE* p = src + (size_t)(sy + by + yy) * (size_t)g_shotW * 4 + (size_t)(sx + bx) * 4;
                for (int xx = 0; xx < bw; ++xx) {
                    sb += p[0]; sg += p[1]; sr += p[2]; ++cnt;
                    p += 4;
                }
            }
            const BYTE rb = (BYTE)(sb / cnt), gb = (BYTE)(sg / cnt), bb = (BYTE)(sr / cnt);
            for (int yy = 0; yy < bh; ++yy) {
                BYTE* p = dst + (size_t)(by + yy) * (size_t)w * 4 + (size_t)bx * 4;
                for (int xx = 0; xx < bw; ++xx) {
                    p[0] = rb; p[1] = gb; p[2] = bb; p[3] = 0xFF;
                    p += 4;
                }
            }
        }
    }
    return bmp;
}

// 在目标 DC（预览为整屏 mem，最终合成为裁剪后的位图）上画一条标注。
// offX/offY：标注坐标 -> 目标坐标的平移；srcX/srcY：马赛克取原始截图的偏移。
void DrawShotAnno(HDC dc, Graphics& g, const ShotAnno& a, int offX, int offY, int srcX, int srcY) {
    const Color col(255, 250, 81, 81);      // 微信截图风格的橙红标注色
    const Color dark(255, 43, 47, 54);
    const float lw = 3.0f;
    switch (a.type) {
    case ST_RECT: {
        const float x = (float)(min(a.a.x, a.b.x) - offX);
        const float y = (float)(min(a.a.y, a.b.y) - offY);
        const float w = (float)abs(a.b.x - a.a.x), h = (float)abs(a.b.y - a.a.y);
        Pen pen(col, lw);
        pen.SetLineJoin(LineJoinRound);
        g.DrawRectangle(&pen, x, y, w, h);
        break;
    }
    case ST_ELLIPSE: {
        const float x = (float)(min(a.a.x, a.b.x) - offX);
        const float y = (float)(min(a.a.y, a.b.y) - offY);
        const float w = (float)abs(a.b.x - a.a.x), h = (float)abs(a.b.y - a.a.y);
        Pen pen(col, lw);
        g.DrawEllipse(&pen, x, y, w, h);
        break;
    }
    case ST_ARROW: {
        const float x1 = (float)(a.a.x - offX), y1 = (float)(a.a.y - offY);
        const float x2 = (float)(a.b.x - offX), y2 = (float)(a.b.y - offY);
        float dx = x2 - x1, dy = y2 - y1;
        float len = sqrtf(dx * dx + dy * dy);
        if (len < 1.0f) break;
        dx /= len; dy /= len;
        const float head = min(16.0f, len * 0.5f + 4.0f);
        const float hw = head * 0.55f;
        const float bx = x2 - dx * head, by = y2 - dy * head;
        Pen pen(col, lw);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        g.DrawLine(&pen, x1, y1, bx, by);
        PointF tri[3] = {
            PointF(x2, y2),
            PointF(bx - dy * hw, by + dx * hw),
            PointF(bx + dy * hw, by - dx * hw)
        };
        SolidBrush br(col);
        g.FillPolygon(&br, tri, 3);
        break;
    }
    case ST_PEN: {
        if (a.pts.empty()) break;
        Pen pen(col, lw);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        pen.SetLineJoin(LineJoinRound);
        if (a.pts.size() == 1) {
            SolidBrush br(col);
            g.FillEllipse(&br, (float)(a.pts[0].x - offX) - 1.8f, (float)(a.pts[0].y - offY) - 1.8f, 3.6f, 3.6f);
        } else {
            std::vector<PointF> fp;
            fp.reserve(a.pts.size());
            for (const POINT& p : a.pts) fp.emplace_back((float)(p.x - offX), (float)(p.y - offY));
            g.DrawLines(&pen, fp.data(), (INT)fp.size());
        }
        break;
    }
    case ST_MOSAIC: {
        const int w = a.r.right - a.r.left, h = a.r.bottom - a.r.top;
        if (w <= 0 || h <= 0) break;
        HBITMAP mb = MakeShotMosaic(srcX + a.r.left, srcY + a.r.top, w, h, 12);
        if (!mb) break;
        HDC tdc = CreateCompatibleDC(nullptr);
        HGDIOBJ old = SelectObject(tdc, mb);
        g.Flush();
        BitBlt(dc, a.r.left - offX, a.r.top - offY, w, h, tdc, 0, 0, SRCCOPY);
        SelectObject(tdc, old);
        DeleteDC(tdc);
        DeleteObject(mb);
        break;
    }
    case ST_TEXT: {
        if (a.text.empty()) break;
        const float x = (float)(a.a.x - offX), y = (float)(a.a.y - offY);
        TextIn(g, a.text, RectF(x + 1.4f, y + 1.4f, 3000.0f, 60.0f), 19.0f, Color(140, 0, 0, 0), FontStyleBold);
        TextIn(g, a.text, RectF(x, y, 3000.0f, 60.0f), 19.0f, col, FontStyleBold);
        break;
    }
    }
}

void DrawShotBarIcon(Graphics& g, int idx, float cx, float cy, bool active) {
    const Color dark(255, 43, 47, 54);
    Pen pen(dark, 1.7f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    switch (idx) {
    case 0:
        g.DrawRectangle(&pen, cx - 8.0f, cy - 7.0f, 16.0f, 14.0f);
        break;
    case 1:
        g.DrawEllipse(&pen, cx - 8.0f, cy - 7.0f, 16.0f, 14.0f);
        break;
    case 2: {
        g.DrawLine(&pen, cx - 8.0f, cy + 7.0f, cx + 7.0f, cy - 8.0f);
        g.DrawLine(&pen, cx + 7.0f, cy - 8.0f, cx - 0.5f, cy - 7.0f);
        g.DrawLine(&pen, cx + 7.0f, cy - 8.0f, cx + 6.0f, cy + 0.5f);
        break;
    }
    case 3: {
        GraphicsPath p;
        p.AddBezier(cx - 8.0f, cy + 4.0f, cx - 4.0f, cy - 9.0f, cx + 1.0f, cy + 9.0f, cx + 8.0f, cy - 4.0f);
        g.DrawPath(&pen, &p);
        break;
    }
    case 4: {
        SolidBrush b(Color(255, 120, 128, 140));
        const float s = 6.0f, gap = 2.0f;
        for (int yy = 0; yy < 2; ++yy)
            for (int xx = 0; xx < 2; ++xx)
                g.FillRectangle(&b, cx - s - gap / 2 + xx * (s + gap), cy - s - gap / 2 + yy * (s + gap), s, s);
        break;
    }
    case 5:
        TextIn(g, L"T", RectF(cx - 10.0f, cy - 11.0f, 20.0f, 22.0f), 17.0f, dark, FontStyleBold, 1, 1);
        break;
    case 6: {
        GraphicsPath p;
        p.AddArc(cx - 8.0f, cy - 7.0f, 16.0f, 14.0f, 20.0f, 240.0f);
        g.DrawPath(&pen, &p);
        // 箭头（在左侧向上）
        g.DrawLine(&pen, cx - 8.5f, cy - 3.0f, cx - 8.5f, cy - 9.0f);
        g.DrawLine(&pen, cx - 8.5f, cy - 9.0f, cx - 2.5f, cy - 9.0f);
        break;
    }
    case 7: {
        g.DrawLine(&pen, cx, cy - 8.0f, cx, cy + 2.0f);
        g.DrawLine(&pen, cx, cy + 4.0f, cx - 4.5f, cy - 0.5f);
        g.DrawLine(&pen, cx, cy + 4.0f, cx + 4.5f, cy - 0.5f);
        g.DrawLine(&pen, cx - 8.0f, cy + 7.0f, cx + 8.0f, cy + 7.0f);
        break;
    }
    case 8: {
        Pen red(Color(255, 234, 66, 53), 2.0f);
        red.SetStartCap(LineCapRound);
        red.SetEndCap(LineCapRound);
        g.DrawLine(&red, cx - 6.5f, cy - 6.5f, cx + 6.5f, cy + 6.5f);
        g.DrawLine(&red, cx + 6.5f, cy - 6.5f, cx - 6.5f, cy + 6.5f);
        break;
    }
    case 9: {
        FillCircle(g, cx, cy, 13.0f, active ? Color(255, 6, 174, 86) : Color(255, 7, 193, 96));
        Pen white(Color(255, 255, 255, 255), 2.2f);
        white.SetStartCap(LineCapRound);
        white.SetEndCap(LineCapRound);
        white.SetLineJoin(LineJoinRound);
        g.DrawLine(&white, cx - 5.5f, cy + 0.5f, cx - 1.5f, cy + 4.5f);
        g.DrawLine(&white, cx - 1.5f, cy + 4.5f, cx + 6.0f, cy - 4.5f);
        break;
    }
    }
}

void PaintShotOverlay(HWND h) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    if (!dc) return;
    RECT cr;
    GetClientRect(h, &cr);
    const int W = cr.right, H = cr.bottom;
    HDC sdc = GetDC(nullptr);
    HDC src = CreateCompatibleDC(sdc);
    HDC mem = CreateCompatibleDC(sdc);
    HBITMAP back = CreateCompatibleBitmap(sdc, W, H);
    HGDIOBJ o1 = SelectObject(src, g_shotBmp);
    HGDIOBJ o2 = SelectObject(mem, back);
    BitBlt(mem, 0, 0, W, H, src, 0, 0, SRCCOPY);

    const bool previewSel = g_shotSel.dragging;
    const bool sel = g_shotSel.hasSel || previewSel;
    int x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), x1 = max(g_shotSel.p0.x, g_shotSel.p1.x);
    int y0 = min(g_shotSel.p0.y, g_shotSel.p1.y), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    x0 = max(0, x0); y0 = max(0, y0); x1 = min(W, x1); y1 = min(H, y1);
    const bool validSel = sel && (x1 - x0) >= 1 && (y1 - y0) >= 1;

    if (validSel) {
        DimScreenRect(mem, 0, 0, W, y0);
        DimScreenRect(mem, 0, y1, W, H - y1);
        DimScreenRect(mem, 0, y0, x0, y1 - y0);
        DimScreenRect(mem, x1, y0, W - x1, y1 - y0);
        BitBlt(mem, x0, y0, x1 - x0, y1 - y0, src, x0, y0, SRCCOPY);

        if (g_shotSel.hasSel) {
            // 已固定选区：先画标注（裁剪在选区内）
            {
                Graphics g(mem);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
                g.SetClip(RectF((float)x0, (float)y0, (float)(x1 - x0), (float)(y1 - y0)));
                for (const auto& a : g_shotSel.annos) DrawShotAnno(mem, g, a, 0, 0, 0, 0);
                // 正在拖拽绘制的预览
                if (g_shotSel.drawing) {
                    ShotAnno tmp;
                    tmp.type = g_shotSel.tool;
                    tmp.a = g_shotSel.d0;
                    tmp.b = g_shotSel.d1;
                    if (tmp.type == ST_PEN) { tmp.pts = g_shotSel.penPts; tmp.pts.push_back(g_shotSel.d1); }
                    if (tmp.type == ST_MOSAIC) {
                        tmp.r = { min(g_shotSel.d0.x, g_shotSel.d1.x), min(g_shotSel.d0.y, g_shotSel.d1.y),
                                  max(g_shotSel.d0.x, g_shotSel.d1.x), max(g_shotSel.d0.y, g_shotSel.d1.y) };
                    }
                    DrawShotAnno(mem, g, tmp, 0, 0, 0, 0);
                }
                if (g_shotSel.textActive) {
                    ShotAnno tmp;
                    tmp.type = ST_TEXT;
                    tmp.a = g_shotSel.textPos;
                    tmp.text = g_shotSel.textBuf;
                    DrawShotAnno(mem, g, tmp, 0, 0, 0, 0);
                    const float tw = MeasureW(g, g_shotSel.textBuf, 19.0f, FontStyleBold);
                    SolidBrush caret(Color(230, 250, 81, 81));
                    g.FillRectangle(&caret, (float)g_shotSel.textPos.x + tw + 1.5f,
                                    (float)g_shotSel.textPos.y + 2.0f, 1.8f, 20.0f);
                }
                g.ResetClip();
            }
            // 绿色选区边框 + 8 个控制点
            {
                Graphics g(mem);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                Pen gp(Color(255, 7, 193, 96), 2.0f);
                g.DrawRectangle(&gp, (float)x0 + 1.0f, (float)y0 + 1.0f,
                                (float)max(1, x1 - x0 - 2), (float)max(1, y1 - y0 - 2));
                auto handle = [&](float hx, float hy) {
                    const float hs = 3.5f;
                    SolidBrush wb(Color(255, 255, 255, 255));
                    Pen hp(Color(255, 7, 193, 96), 1.5f);
                    g.FillRectangle(&wb, hx - hs, hy - hs, hs * 2.0f, hs * 2.0f);
                    g.DrawRectangle(&hp, hx - hs, hy - hs, hs * 2.0f, hs * 2.0f);
                };
                const float mx = (x0 + x1) * 0.5f, my = (y0 + y1) * 0.5f;
                handle((float)x0, (float)y0); handle(mx, (float)y0); handle((float)x1, (float)y0);
                handle((float)x0, my); handle((float)x1, my);
                handle((float)x0, (float)y1); handle(mx, (float)y1); handle((float)x1, (float)y1);

                // 尺寸标注（选区左上角外侧）
                wchar_t sz[64];
                swprintf(sz, 64, L"%d × %d", x1 - x0, y1 - y0);
                Font f(L"Microsoft YaHei UI", 13.0f, FontStyleRegular, UnitPixel);
                StringFormat sf;
                sf.SetFormatFlags(StringFormatFlagsNoWrap);
                RectF measure;
                g.MeasureString(sz, -1, &f, PointF(0, 0), &sf, &measure);
                const float lw = max(56.0f, measure.Width + 18.0f), lh = 24.0f;
                float lx = (float)x0;
                float ly = (float)y0 - lh - 6.0f;
                if (ly < 4.0f) { lx = (float)x0 + 6.0f; ly = (float)y0 + 6.0f; }
                lx = max(4.0f, min(lx, (float)W - lw - 4.0f));
                FillRound(g, lx, ly, lw, lh, 6.0f, Color(215, 28, 34, 44));
                TextIn(g, sz, RectF(lx, ly, lw, lh), 13.0f, Color(255, 255, 255, 255), FontStyleRegular, 1, 1);

                // 悬浮工具栏
                const ShotBarLayout L = CalcShotBar(W, H, x0, y0, x1, y1);
                FillRound(g, (float)L.bar.left, (float)L.bar.top + 3.0f,
                          (float)(L.bar.right - L.bar.left), (float)(L.bar.bottom - L.bar.top), 22.0f,
                          Color(60, 0, 0, 0));
                FillRound(g, (float)L.bar.left, (float)L.bar.top,
                          (float)(L.bar.right - L.bar.left), (float)(L.bar.bottom - L.bar.top), 22.0f,
                          Color(250, 255, 255, 255));
                StrokeRound(g, (float)L.bar.left + 0.5f, (float)L.bar.top + 0.5f,
                            (float)(L.bar.right - L.bar.left) - 1.0f, (float)(L.bar.bottom - L.bar.top) - 1.0f,
                            21.5f, Color(46, 0, 0, 0), 1.0f);
                // 分隔线（工具组 / 操作组之间）
                Pen sep(Color(32, 0, 0, 0), 1.0f);
                g.DrawLine(&sep, (float)(L.btn[5].right + L.btn[6].left) * 0.5f, (float)L.bar.top + 11.0f,
                           (float)(L.btn[5].right + L.btn[6].left) * 0.5f, (float)L.bar.bottom - 11.0f);
                for (int i = 0; i < kShotToolCount; ++i) {
                    const RECT& b = L.btn[i];
                    const bool active = (i <= 5 && g_shotSel.tool == i + 1) ||
                                        (i < 8 && g_shotSel.pressedBtn == i) ||
                                        (i >= 8 && g_shotSel.hoverBtn == i && g_shotSel.pressedBtn == -1);
                    if (i < 8 && (active || g_shotSel.hoverBtn == i)) {
                        FillRound(g, (float)b.left + 1.0f, (float)b.top + 1.0f,
                                  (float)(b.right - b.left) - 2.0f, (float)(b.bottom - b.top) - 2.0f, 8.0f,
                                  active ? Color(38, 7, 193, 96) : Color(22, 0, 0, 0));
                    }
                    if (i == 8 && g_shotSel.hoverBtn == i)
                        FillRound(g, (float)b.left + 1.0f, (float)b.top + 1.0f,
                                  (float)(b.right - b.left) - 2.0f, (float)(b.bottom - b.top) - 2.0f, 8.0f,
                                  Color(26, 234, 66, 53));
                    if (i == 9 && g_shotSel.hoverBtn == i)
                        FillRound(g, (float)b.left + 1.0f, (float)b.top + 1.0f,
                                  (float)(b.right - b.left) - 2.0f, (float)(b.bottom - b.top) - 2.0f, 8.0f,
                                  Color(26, 7, 193, 96));
                    DrawShotBarIcon(g, i, (b.left + b.right) * 0.5f, (b.top + b.bottom) * 0.5f, active);
                }
            }
        } else {
            // 框选拖拽中的预览绿框 + 尺寸
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            Pen gp(Color(255, 7, 193, 96), 2.0f);
            g.DrawRectangle(&gp, (float)x0 + 1.0f, (float)y0 + 1.0f,
                            (float)max(1, x1 - x0 - 2), (float)max(1, y1 - y0 - 2));
        }
    } else {
        DimScreenRect(mem, 0, 0, W, H);
        // 顶部提示胶囊
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        const std::wstring tip = L"拖动鼠标框选截图区域   ·   框选后可用工具栏标注、保存、复制   ·   Esc / 右键取消";
        Font f(L"Microsoft YaHei UI", 15.0f, FontStyleRegular, UnitPixel);
        StringFormat sf;
        sf.SetFormatFlags(StringFormatFlagsNoWrap);
        RectF measure;
        g.MeasureString(tip.c_str(), (int)tip.size(), &f, PointF(0, 0), &sf, &measure);
        const float pw = measure.Width + 36.0f, ph = 36.0f;
        const float px = (W - pw) * 0.5f, py = 22.0f;
        FillRound(g, px, py, pw, ph, 18.0f, Color(200, 24, 30, 40));
        TextIn(g, tip, RectF(px, py, pw, ph), 15.0f, Color(255, 255, 255, 255), FontStyleRegular, 1, 1);
    }

    // 保存提示 toast
    if (g_shotSel.toastUntil && GetTickCount() < g_shotSel.toastUntil && !g_shotSel.toast.empty()) {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        Font f(L"Microsoft YaHei UI", 14.0f, FontStyleRegular, UnitPixel);
        StringFormat sf;
        sf.SetFormatFlags(StringFormatFlagsNoWrap);
        RectF measure;
        g.MeasureString(g_shotSel.toast.c_str(), (int)g_shotSel.toast.size(), &f, PointF(0, 0), &sf, &measure);
        const float pw = measure.Width + 32.0f, ph = 34.0f;
        const float px = (W - pw) * 0.5f, py = (float)H - 64.0f;
        FillRound(g, px, py, pw, ph, 17.0f, Color(225, 24, 30, 40));
        TextIn(g, g_shotSel.toast, RectF(px, py, pw, ph), 14.0f, Color(255, 255, 255, 255), FontStyleRegular, 1, 1);
    }

    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, o2);
    SelectObject(src, o1);
    DeleteObject(back);
    DeleteDC(mem);
    DeleteDC(src);
    ReleaseDC(nullptr, sdc);
    EndPaint(h, &ps);
}

void CommitShotText() {
    if (!g_shotSel.textActive) return;
    if (!g_shotSel.textBuf.empty()) {
        ShotAnno a;
        a.type = ST_TEXT;
        a.a = g_shotSel.textPos;
        a.text = g_shotSel.textBuf;
        g_shotSel.annos.push_back(a);
    }
    g_shotSel.textActive = false;
    g_shotSel.textBuf.clear();
}

void CancelShotText() {
    g_shotSel.textActive = false;
    g_shotSel.textBuf.clear();
}

void ShotUndo() {
    if (g_shotSel.textActive) { CancelShotText(); return; }
    if (!g_shotSel.annos.empty()) g_shotSel.annos.pop_back();
}

void ShotFinishOverlay(HWND h, bool saveOnly) {
    CommitShotText();
    if (!g_shotSel.hasSel) return;
    const int x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), y0 = min(g_shotSel.p0.y, g_shotSel.p1.y);
    const int x1 = max(g_shotSel.p0.x, g_shotSel.p1.x), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    const int cw = x1 - x0, ch = y1 - y0;
    if (cw < 3 || ch < 3) return;
    HBITMAP out = BuildShotResult();
    if (saveOnly) {
        if (out) DeliverShot(&g_w[kShot], out, cw, ch);
        g_shotSel.toast = ShotSavedHint();
        g_shotSel.toastUntil = GetTickCount() + 1800;
        SetTimer(h, 1, 200, nullptr);
        InvalidateRect(h, nullptr, FALSE);
    } else {
        // ✅ 完成：不保存文件、不弹另存为，只复制到剪贴板并直接粘贴到截图前的当前输入框
        if (out) DeliverShotClipboard(&g_w[kShot], out, cw, ch);
        g_shotSel.autoPaste = true;
        g_shotSel.done = true;
        DestroyWindow(h);
    }
}

void ShotBarAction(HWND h, int b) {
    if (b >= 0 && b <= 5) {
        CommitShotText();
        g_shotSel.tool = b + 1;
    } else if (b == 6) {
        ShotUndo();
    } else if (b == 7) {
        ShotFinishOverlay(h, true);
    } else if (b == 8) {
        CancelShotText();
        g_shotSel.done = false;
        DestroyWindow(h);
        return;
    } else if (b == 9) {
        ShotFinishOverlay(h, false);
        return;
    }
    InvalidateRect(h, nullptr, FALSE);
}

LRESULT CALLBACK ShotOverlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_SETCURSOR: {
        POINT pt;
        GetCursorPos(&pt);
        ScreenToClient(h, &pt);
        const int b = ShotHitButton(pt);
        SetCursor(LoadCursorW(nullptr, b >= 0 ? IDC_HAND : (g_shotSel.hasSel ? (ShotPtInSel(pt) && g_shotSel.tool != ST_SELECT ? IDC_CROSS : IDC_ARROW) : IDC_CROSS)));
        return TRUE;
    }
    case WM_PAINT:
        PaintShotOverlay(h);
        return 0;
    case WM_TIMER:
        if (wp == 1) {
            if (GetTickCount() >= g_shotSel.toastUntil) KillTimer(h, 1);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_shotSel.hasSel) {
            const int b = ShotHitButton(pt);
            if (b >= 0) {
                g_shotSel.pressedBtn = b;
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (b == -2) return 0;
            if (g_shotSel.tool == ST_SELECT) {
                if (!ShotPtInSel(pt)) {
                    CommitShotText();
                    g_shotSel.hasSel = false;
                    g_shotSel.annos.clear();
                    g_shotSel.dragging = true;
                    g_shotSel.p0 = g_shotSel.p1 = pt;
                    SetCapture(h);
                    InvalidateRect(h, nullptr, FALSE);
                }
                return 0;
            }
            if (!ShotPtInSel(pt)) return 0;
            CommitShotText();
            if (g_shotSel.tool == ST_TEXT) {
                g_shotSel.textActive = true;
                g_shotSel.textPos = pt;
                g_shotSel.textBuf.clear();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            pt = ShotClampPt(pt);
            g_shotSel.drawing = true;
            g_shotSel.d0 = g_shotSel.d1 = pt;
            g_shotSel.penPts.clear();
            g_shotSel.penPts.push_back(pt);
            SetCapture(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        g_shotSel.hasSel = false;
        g_shotSel.dragging = true;
        g_shotSel.p0 = g_shotSel.p1 = pt;
        SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_shotSel.dragging) {
            g_shotSel.p1 = pt;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (g_shotSel.drawing) {
            pt = ShotClampPt(pt);
            g_shotSel.d1 = pt;
            if (g_shotSel.tool == ST_PEN) {
                POINT last = g_shotSel.penPts.empty() ? pt : g_shotSel.penPts.back();
                const int ddx = pt.x - last.x, ddy = pt.y - last.y;
                if (ddx * ddx + ddy * ddy >= 4) g_shotSel.penPts.push_back(pt);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        const int b = ShotHitButton(pt);
        if (b != g_shotSel.hoverBtn) {
            g_shotSel.hoverBtn = b;
            InvalidateRect(h, nullptr, FALSE);
        }
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (g_shotSel.hoverBtn != -1) {
            g_shotSel.hoverBtn = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_shotSel.pressedBtn >= 0) {
            const int b = g_shotSel.pressedBtn;
            g_shotSel.pressedBtn = -1;
            ReleaseCapture();
            if (ShotHitButton(pt) == b) ShotBarAction(h, b);
            else InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (g_shotSel.dragging) {
            g_shotSel.dragging = false;
            ReleaseCapture();
            int ax = g_shotSel.p0.x, ay = g_shotSel.p0.y;
            int bx = pt.x, by = pt.y;
            ax = max(0, min(ax, g_shotW)); bx = max(0, min(bx, g_shotW));
            ay = max(0, min(ay, g_shotH)); by = max(0, min(by, g_shotH));
            const int sw = abs(bx - ax), sh = abs(by - ay);
            if (sw >= 8 && sh >= 8) {
                g_shotSel.p0.x = min(ax, bx); g_shotSel.p0.y = min(ay, by);
                g_shotSel.p1.x = max(ax, bx); g_shotSel.p1.y = max(ay, by);
                g_shotSel.hasSel = true;
                g_shotSel.tool = ST_SELECT;
                g_shotSel.annos.clear();
            } else {
                g_shotSel.hasSel = false;
                g_shotSel.p0 = g_shotSel.p1 = { ax, ay };
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (g_shotSel.drawing) {
            g_shotSel.drawing = false;
            ReleaseCapture();
            pt = ShotClampPt(pt);
            g_shotSel.d1 = pt;
            const int dx = g_shotSel.d1.x - g_shotSel.d0.x, dy = g_shotSel.d1.y - g_shotSel.d0.y;
            const int adx = abs(dx), ady = abs(dy);
            if (g_shotSel.tool == ST_PEN) {
                if (g_shotSel.penPts.empty() || abs(g_shotSel.penPts.back().x - pt.x) + abs(g_shotSel.penPts.back().y - pt.y) > 0)
                    g_shotSel.penPts.push_back(pt);
                if (g_shotSel.penPts.size() >= 2) {
                    ShotAnno a;
                    a.type = ST_PEN;
                    a.pts = g_shotSel.penPts;
                    g_shotSel.annos.push_back(a);
                }
            } else if (g_shotSel.tool == ST_MOSAIC) {
                if (adx >= 6 && ady >= 6) {
                    ShotAnno a;
                    a.type = ST_MOSAIC;
                    a.r = { min(g_shotSel.d0.x, g_shotSel.d1.x), min(g_shotSel.d0.y, g_shotSel.d1.y),
                            max(g_shotSel.d0.x, g_shotSel.d1.x), max(g_shotSel.d0.y, g_shotSel.d1.y) };
                    g_shotSel.annos.push_back(a);
                }
            } else if (adx >= 5 || ady >= 5) {
                ShotAnno a;
                a.type = g_shotSel.tool;
                a.a = g_shotSel.d0;
                a.b = g_shotSel.d1;
                g_shotSel.annos.push_back(a);
            }
            g_shotSel.penPts.clear();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        return 0;
    }
    case WM_RBUTTONUP:
        if (g_shotSel.drawing) {
            g_shotSel.drawing = false;
            g_shotSel.penPts.clear();
            ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE);
        } else if (g_shotSel.textActive) {
            CancelShotText();
            InvalidateRect(h, nullptr, FALSE);
        } else {
            g_shotSel.done = false;
            DestroyWindow(h);
        }
        return 0;
    case WM_CHAR:
        if (g_shotSel.textActive) {
            const wchar_t ch = (wchar_t)wp;
            if (ch == 8) {
                if (!g_shotSel.textBuf.empty()) g_shotSel.textBuf.pop_back();
            } else if (ch == 13) {
                CommitShotText();
            } else if (ch == 27) {
                CancelShotText();
            } else if (ch >= 32 && ch != 127) {
                if (g_shotSel.textBuf.size() < 120) g_shotSel.textBuf.push_back(ch);
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (g_shotSel.drawing) {
                g_shotSel.drawing = false;
                g_shotSel.penPts.clear();
                ReleaseCapture();
                InvalidateRect(h, nullptr, FALSE);
            } else if (g_shotSel.textActive) {
                CancelShotText();
                InvalidateRect(h, nullptr, FALSE);
            } else {
                g_shotSel.done = false;
                DestroyWindow(h);
            }
            return 0;
        }
        if (wp == VK_RETURN) {
            if (g_shotSel.textActive) { CommitShotText(); InvalidateRect(h, nullptr, FALSE); }
            else if (g_shotSel.hasSel) ShotBarAction(h, 9);
            return 0;
        }
        if ((wp == 'Z' || wp == 'z') && (GetKeyState(VK_CONTROL) & 0x8000)) {
            ShotUndo();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    case WM_DESTROY:
        g_shotSel.hwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

HBITMAP CropShot(int x, int y, int w, int h) {
    if (!g_shotBits || w <= 0 || h <= 0) return nullptr;
    x = max(0, min(x, g_shotW - 1));
    y = max(0, min(y, g_shotH - 1));
    w = min(w, g_shotW - x);
    h = min(h, g_shotH - y);
    if (w <= 0 || h <= 0) return nullptr;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC sdc = GetDC(nullptr);
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, sdc);
    if (bmp && bits) {
        const BYTE* srcBase = (const BYTE*)g_shotBits;
        BYTE* dst = (BYTE*)bits;
        for (int row = 0; row < h; ++row)
            memcpy(dst + (size_t)row * (size_t)w * 4,
                   srcBase + (size_t)(y + row) * (size_t)g_shotW * 4 + (size_t)x * 4,
                   (size_t)w * 4);
    }
    return bmp;
}

// 把当前选区裁剪出来并按顺序合成所有标注（矩形/椭圆/箭头/画笔/马赛克/文字）
HBITMAP BuildShotResult() {
    if (!g_shotBits || !g_shotSel.hasSel) return nullptr;
    const int x0 = min(g_shotSel.p0.x, g_shotSel.p1.x), y0 = min(g_shotSel.p0.y, g_shotSel.p1.y);
    const int x1 = max(g_shotSel.p0.x, g_shotSel.p1.x), y1 = max(g_shotSel.p0.y, g_shotSel.p1.y);
    const int cw = x1 - x0, ch = y1 - y0;
    if (cw < 3 || ch < 3) return nullptr;
    HBITMAP bmp = CropShot(x0, y0, cw, ch);
    if (!bmp) return nullptr;
    HDC sdc = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(sdc);
    ReleaseDC(nullptr, sdc);
    if (!dc) { DeleteObject(bmp); return nullptr; }
    HGDIOBJ old = SelectObject(dc, bmp);
    {
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        for (const auto& a : g_shotSel.annos) DrawShotAnno(dc, g, a, x0, y0, 0, 0);
        g.Flush();
    }
    SelectObject(dc, old);
    DeleteDC(dc);
    return bmp;
}

bool GetPngEncoderClsid(CLSID* clsid) {
    UINT num = 0, size = 0;
    if (GetImageEncodersSize(&num, &size) != Ok || size == 0 || num == 0) return false;
    std::vector<BYTE> buf(size);
    ImageCodecInfo* info = (ImageCodecInfo*)buf.data();
    if (GetImageEncoders(num, size, info) != Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (!wcscmp(info[i].MimeType, L"image/png")) {
            *clsid = info[i].Clsid;
            return true;
        }
    }
    return false;
}

bool SaveShotPng(HBITMAP hbmp, const std::wstring& path) {
    CLSID clsid;
    if (!GetPngEncoderClsid(&clsid)) return false;
    Bitmap bmp(hbmp, nullptr);
    if (bmp.GetLastStatus() != Ok) return false;
    return bmp.Save(path.c_str(), &clsid, nullptr) == Ok;
}

void CopyShotToClipboard(HBITMAP bmp, int w, int h) {
    if (!bmp || w <= 0 || h <= 0) return;
    const size_t imgBytes = (size_t)w * (size_t)h * 4;
    const size_t total = sizeof(BITMAPINFOHEADER) + imgBytes;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, total);
    if (!hMem) return;
    BYTE* dst = (BYTE*)GlobalLock(hMem);
    if (!dst) { GlobalFree(hMem); return; }
    BITMAPINFOHEADER bi = {};
    bi.biSize = sizeof(BITMAPINFOHEADER);
    bi.biWidth = w;
    bi.biHeight = h;          // 剪贴板 CF_DIB 用自下而上
    bi.biPlanes = 1;
    bi.biBitCount = 32;
    bi.biCompression = BI_RGB;
    bi.biSizeImage = (DWORD)imgBytes;
    memcpy(dst, &bi, sizeof(bi));
    HDC sdc = GetDC(nullptr);
    HDC mdc = CreateCompatibleDC(sdc);
    HGDIOBJ old = SelectObject(mdc, bmp);
    BITMAPINFO rb = {};
    rb.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    rb.bmiHeader.biWidth = w;
    rb.bmiHeader.biHeight = h;
    rb.bmiHeader.biPlanes = 1;
    rb.bmiHeader.biBitCount = 32;
    rb.bmiHeader.biCompression = BI_RGB;
    GetDIBits(mdc, bmp, 0, (UINT)h, dst + sizeof(BITMAPINFOHEADER), &rb, DIB_RGB_COLORS);
    SelectObject(mdc, old);
    DeleteDC(mdc);
    ReleaseDC(nullptr, sdc);
    GlobalUnlock(hMem);
    if (OpenClipboard(nullptr)) {
        EmptyClipboard();
        SetClipboardData(CF_DIB, hMem);
        CloseClipboard();
    } else {
        GlobalFree(hMem);
    }
}

// 截图保存时的「另存为」对话框：默认落在上次保存的目录，用户可当场改保存位置
static bool ShotSaveDialog(HWND owner, const std::wstring& dir, const std::wstring& defName, std::wstring& outPath) {
    wchar_t file[MAX_PATH] = {};
    const std::wstring initial = dir + L"\\" + defName;
    wcsncpy(file, initial.c_str(), MAX_PATH - 1);
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = owner;
    of.lpstrFilter = L"PNG 图片\0*.png\0所有文件\0*.*\0";
    of.nFilterIndex = 1;
    of.lpstrTitle = L"保存截图";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrInitialDir = dir.c_str();
    of.lpstrDefExt = L"png";
    of.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&of)) return false;
    outPath = file;
    if (outPath.size() < 4 || _wcsicmp(outPath.c_str() + outPath.size() - 4, L".png") != 0) outPath += L".png";
    return true;
}

void DeliverShot(St* s, HBITMAP bmp, int w, int h) {
    if (!bmp || w <= 0 || h <= 0) { if (bmp) DeleteObject(bmp); return; }
    // 默认目录：上次另存为选的目录；没有或不可用时回退 图片\Screenshots
    std::wstring outDir = g_shotSaveDir.empty() ? DefaultShotDir() : g_shotSaveDir;
    while (outDir.size() > 3 && (outDir.back() == L'\\' || outDir.back() == L'/')) outDir.pop_back();
    CreateDirectoryW(outDir.c_str(), nullptr);
    {
        const DWORD at = GetFileAttributesW(outDir.c_str());
        if (at == INVALID_FILE_ATTRIBUTES || !(at & FILE_ATTRIBUTE_DIRECTORY)) {
            outDir = DefaultShotDir();
            CreateDirectoryW(outDir.c_str(), nullptr);
        }
    }
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t name[96];
    swprintf(name, 96, L"Screenshot_%04d%02d%02d_%02d%02d%02d.png",
             st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);

    // 先复制到剪贴板，再弹「另存为」让用户当场选保存位置
    CopyShotToClipboard(bmp, w, h);
    std::wstring path;
    const HWND owner = (g_shotSel.hwnd && IsWindow(g_shotSel.hwnd)) ? g_shotSel.hwnd : nullptr;
    const bool picked = ShotSaveDialog(owner, outDir, name, path);
    bool saved = false;
    std::wstring msg;
    if (picked) {
        saved = SaveShotPng(bmp, path);
        // 记住这次选的目录，下次截图默认从这里开始
        std::wstring nd = path;
        const size_t sl = nd.find_last_of(L"\\/");
        if (sl != std::wstring::npos) {
            nd.resize(sl);
            if (nd.size() > 3 && nd.back() == L':') nd.push_back(L'\\');
            if (nd != outDir) {
                if (g_shotDirSaver) g_shotDirSaver(nd);
                else g_shotSaveDir = nd;
            }
        }
        msg = saved ? (L"已保存到 " + path + L"，并复制到剪贴板") : L"已复制到剪贴板（保存 PNG 失败）";
    } else {
        msg = L"已复制到剪贴板（未保存文件）";
    }
    if (s) {
        s->shotMsg = msg;
        s->shotMsgUntil = GetTickCount() + 4000;
        if (s->hwnd) {
            SetTimer(s->hwnd, kTimerShotMsg, 4200, nullptr);
            InvalidateRect(s->hwnd, nullptr, FALSE);
        }
    }
    DeleteObject(bmp);
}

// 只复制到剪贴板，不保存文件也不弹另存为（截图 ✅ 完成 / 全屏截图）
void DeliverShotClipboard(St* s, HBITMAP bmp, int w, int h) {
    if (!bmp || w <= 0 || h <= 0) { if (bmp) DeleteObject(bmp); return; }
    CopyShotToClipboard(bmp, w, h);
    DeleteObject(bmp);
    if (s) {
        s->shotMsg = L"已复制到剪贴板，可直接粘贴";
        s->shotMsgUntil = GetTickCount() + 4000;
        if (s->hwnd) {
            SetTimer(s->hwnd, kTimerShotMsg, 4200, nullptr);
            InvalidateRect(s->hwnd, nullptr, FALSE);
        }
    }
}

// 把剪贴板里的截图直接粘贴到截图前的当前输入框（目标不是本进程窗口时才粘贴）
void SendPasteToWindow(HWND target) {
    if (!target || !IsWindow(target)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(target, &pid);
    if (!pid || pid == GetCurrentProcessId()) return;
    wchar_t cls[64] = {};
    GetClassNameW(target, cls, 63);
    if (!lstrcmpiW(cls, L"Progman") || !lstrcmpiW(cls, L"WorkerW") || !lstrcmpiW(cls, L"SHELLDLL_DefView")) return;
    if (GetForegroundWindow() != target) {
        HWND fg = GetForegroundWindow();
        DWORD tf = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        DWORD tm = GetCurrentThreadId();
        const bool att = (tf && tf != tm && AttachThreadInput(tm, tf, TRUE));
        SetForegroundWindow(target);
        if (att) AttachThreadInput(tm, tf, FALSE);
        Sleep(70);
    }
    if (GetForegroundWindow() != target) return;   // 没抢到前台就不乱粘贴
    INPUT in[4] = {};
    in[0].type = INPUT_KEYBOARD; in[0].ki.wVk = VK_CONTROL;
    in[1].type = INPUT_KEYBOARD; in[1].ki.wVk = 'V';
    in[2].type = INPUT_KEYBOARD; in[2].ki.wVk = 'V'; in[2].ki.dwFlags = KEYEVENTF_KEYUP;
    in[3].type = INPUT_KEYBOARD; in[3].ki.wVk = VK_CONTROL; in[3].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(4, in, sizeof(INPUT));
}

void DoScreenshot(St& s, bool fullScreen) {
    if (!g_gdi) return;
    HWND pasteTarget = GetForegroundWindow();
    const bool hideSelf = s.hwnd && IsWindowVisible(s.hwnd);
    if (hideSelf) ShowWindow(s.hwnd, SW_HIDE);
    Sleep(90);
    const bool captured = CaptureVirtualScreen();
    g_shotSel = ShotSelState();
    if (captured && !fullScreen) {
        HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"WmShotOverlay", L"", WS_POPUP,
                                 g_shotVx, g_shotVy, g_shotW, g_shotH, nullptr, nullptr, g_inst, nullptr);
        if (h) {
            g_shotSel.hwnd = h;
            ShowWindow(h, SW_SHOW);
            SetForegroundWindow(h);
            SetFocus(h);
            SetCursor(LoadCursorW(nullptr, IDC_CROSS));
            MSG m;
            while (g_shotSel.hwnd && IsWindow(g_shotSel.hwnd)) {
                const BOOL r = GetMessageW(&m, nullptr, 0, 0);
                if (r <= 0) {
                    if (r == 0) PostQuitMessage((int)m.wParam);
                    break;
                }
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
        }
    }
    HBITMAP crop = nullptr;
    int cw = 0, ch = 0;
    bool autoPaste = g_shotSel.autoPaste;
    if (captured && fullScreen) {
        cw = g_shotW;
        ch = g_shotH;
        crop = CropShot(0, 0, cw, ch);
    }
    // 区域截图：ok / save / cancel 与带标注的合成都在覆盖层内完成（见 ShotFinishOverlay）
    if (g_shotBmp) { DeleteObject(g_shotBmp); g_shotBmp = nullptr; g_shotBits = nullptr; }
    if (hideSelf && s.hwnd) {
        ShowWindow(s.hwnd, SW_SHOW);
        PlaceDesktopLayerWindow(s.hwnd);
    }
    if (crop) {
        DeliverShotClipboard(&s, crop, cw, ch);
        autoPaste = true;
    }
    if (autoPaste) SendPasteToWindow(pasteTarget);
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void OnKey(St& s, int key) {
    if (s.id == kWeather) {
        if (key == 0) FetchWeather(s);
        else if (key == 1) ShowCityMenu(s);
    } else if (s.id == kShot) {
        if (key == 0) DoScreenshot(s, false);
        else if (key == 1) DoScreenshot(s, true);
    } else if (s.id == kCalendar) {
        if (key == 0) {
            if (--s.calM < 1) { s.calM = 12; --s.calY; }
            s.userNavigated = true;
        } else if (key == 1) {
            if (++s.calM > 12) { s.calM = 1; ++s.calY; }
            s.userNavigated = true;
        } else if (key == 2) {
            CalendarInitMonth(s);
        }
    } else if (s.id == kNote) {
        if (key == 0) ClearNote(s);
    } else if (s.id == kCalculator) {
        if (key >= 0 && key < 20) CalcFeed(s, kCalcKeys[key]);
    }
}

// ---------------------------------------------------------------- 窗口
void OpenNoteEditor(St& s) {
    // EDIT 放在独立的弹出宿主窗口里：分层窗口(ULW)会把子窗口盖住，独立弹窗不受影响，
    // 同时仍能正常使用输入法输中文。宿主窗口以便签窗口为 owner，始终浮在其上方。
    s.editHost = CreateWindowExW(WS_EX_TOOLWINDOW, kEditHostClass, L"", WS_POPUP,
                                 s.x, s.y, 10, 10, s.hwnd, nullptr, g_inst, &s);
    if (!s.editHost) return;
    s.edit = CreateWindowExW(0, L"EDIT", L"",
                             WS_CHILD | WS_VISIBLE | ES_MULTILINE | ES_WANTRETURN | ES_AUTOVSCROLL | ES_NOHIDESEL,
                             0, 0, 10, 10, s.editHost, (HMENU)(INT_PTR)kNoteEditId, g_inst, nullptr);
    if (s.edit) {
        SendMessageW(s.edit, WM_SETFONT, (WPARAM)g_noteFont, FALSE);
        SendMessageW(s.edit, EM_SETLIMITTEXT, 20000, 0);
        SendMessageW(s.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
        g_noteLoading = true;
        SetWindowTextW(s.edit, LoadNoteText(s.notePath).c_str());
        g_noteLoading = false;
        s.noteDirty = false;
    }
    SyncNoteEdit(s);
}

void OpenWidget(St& s) {
    if (s.hwnd) return;
    ClampToWork(s);
    wchar_t title[64] = {};
    if (s.id == kWeather) lstrcpyW(title, L"桌面小组件 · 天气");
    else if (s.id == kCalendar) lstrcpyW(title, L"桌面小组件 · 日历");
    else if (s.id == kNote) {
        if (s.noteIndex > 1) swprintf(title, 64, L"桌面小组件 · 便签 %d", s.noteIndex);
        else lstrcpyW(title, L"桌面小组件 · 便签");
    } else if (s.id == kShot) lstrcpyW(title, L"桌面小组件 · 截图");
    else lstrcpyW(title, L"桌面小组件 · 计算器");

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED, kClass, title, WS_POPUP | WS_CLIPCHILDREN,
                             s.x, s.y, s.w, s.h, nullptr, nullptr, g_inst, &s);
    if (!h) return;
    s.hwnd = h;
    s.open = true;
    ApplyWindowRegion(h, s.w, s.h);
    ApplyGlass(h);
    SetTimer(h, kTimerWatch, 40, nullptr);

    if (s.id == kWeather) {
        s.wFetching = false;
        s.wLastTry = 0;
        SetTimer(h, kTimerWeather, 60000, nullptr);
        FetchWeather(s);
    } else if (s.id == kCalendar) {
        CalendarInitMonth(s);
        SetTimer(h, kTimerClock, 60000, nullptr);
    } else if (s.id == kNote) {
        OpenNoteEditor(s);
    } else if (s.id == kShot) {
        s.shotMsg.clear();
        s.shotMsgUntil = 0;
    } else {
        s.expr.clear();
        s.result.clear();
        s.justEval = false;
        s.calcErr = false;
    }

    {
        HWND g = DesktopLayerAnchor(h);   // 桌面壳之上、普通应用窗口之下
        if (g == h) SetWindowPos(h, nullptr, s.x, s.y, s.w, s.h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else SetWindowPos(h, g, s.x, s.y, s.w, s.h, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOOWNERZORDER);
    }
    if (s.id == kNote) SyncNoteEdit(s);
    InvalidateRect(h, nullptr, TRUE);
}

void CloseWidget(St& s) {
    s.open = false;
    if (s.id == kNote && s.hwnd) SaveNoteNow(s);
    if (s.editHost) {
        HWND eh = s.editHost;
        s.editHost = nullptr;
        s.edit = nullptr;
        DestroyWindow(eh);
    }
    if (s.hwnd) {
        HWND h = s.hwnd;
        s.hwnd = nullptr;
        DestroyWindow(h);
    }
}

void RemoveNote(St* s) {
    if (!s) return;
    CloseWidget(*s);
    for (size_t i = 0; i < g_notes.size(); ++i) {
        if (g_notes[i] == s) { g_notes.erase(g_notes.begin() + i); break; }
    }
    delete s;
}

void DoAddNote() {
    if (!g_gdi) return;
    int idx = 1;
    for (St* n : g_notes) if (n->noteIndex >= idx) idx = n->noteIndex + 1;
    St* s = MakeNote(idx);
    OpenWidget(*s);
    SaveIni();
}

void ShowWidgetMenu(St& s, POINT pt) {
    HMENU m = CreatePopupMenu();
    if (s.id == kNote) AppendMenuW(m, MF_STRING, 5, L"新建便签");
    AppendMenuW(m, MF_STRING, 1, L"移到默认位置");
    AppendMenuW(m, MF_STRING, 4, L"重置大小");
    if (s.id == kNote) AppendMenuW(m, MF_STRING, 3, L"清空便签");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, s.id == kNote ? L"删除此便签" : L"移除小组件");
    SetForegroundWindow(s.hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, s.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        int nx = 0, ny = 0;
        DefaultPos(s.id, nx, ny, s.noteIndex);
        s.x = nx;
        s.y = ny;
        ClampToWork(s);
        SetWindowPos(s.hwnd, nullptr, s.x, s.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        if (s.id == kNote) SyncNoteEdit(s);
        SaveIni();
    } else if (cmd == 4) {
        ApplySize(s, kBaseW, BaseH(s.id));
        SaveIni();
    } else if (cmd == 5) {
        DoAddNote();
    } else if (cmd == 3) {
        ClearNote(s);
        InvalidateRect(s.hwnd, nullptr, FALSE);
    } else if (cmd == 2) {
        if (s.id == kNote) {
            RemoveNote(&s);   // 注意：此后 s 已释放，不能再访问
            SaveIni();
        } else SetEnabled(s.id, false);
    }
}

// 便签编辑框的宿主弹窗过程
LRESULT CALLBACK EditHostProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(h, msg, wp, lp);
    }
    St* sp = (St*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!sp) return DefWindowProcW(h, msg, wp, lp);
    St& s = *sp;
    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        // 便签编辑框始终紧贴在便签窗口正上方：既不落到分层便签后面（否则看不见、点不到），
        // 也不因点击激活而跳到普通应用窗口上面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && !(wpz->flags & SWP_NOZORDER) && s.hwnd) {
            if (GetWindow(s.hwnd, GW_HWNDPREV) == h) {
                wpz->flags |= SWP_NOZORDER;
            } else {
                HWND ins = NoteHostInsertAfter(s.hwnd, h);
                wpz->hwndInsertAfter = ins ? ins : HWND_TOP;
            }
        }
        break;
    }
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_SETFOCUS:
        if (s.edit) { SetFocus(s.edit); return 0; }
        break;
    case WM_CTLCOLOREDIT: {
        HDC hdc = (HDC)wp;
        SetTextColor(hdc, RGB(32, 38, 56));
        SetBkColor(hdc, RGB(236, 240, 248));
        return (LRESULT)g_noteBrush;
    }
    case WM_ERASEBKGND: {
        RECT rc;
        GetClientRect(h, &rc);
        FillRect((HDC)wp, &rc, g_noteBrush);
        return 1;
    }
    case WM_COMMAND:
        if (LOWORD(wp) == kNoteEditId) {
            const int code = HIWORD(wp);
            if (code == EN_CHANGE) {
                if (!g_noteLoading) {
                    s.noteDirty = true;
                    if (s.hwnd) SetTimer(s.hwnd, kTimerSave, 400, nullptr);
                }
                return 0;
            }
            if (code == EN_KILLFOCUS) {
                SaveNoteNow(s);
                if (s.hwnd) KillTimer(s.hwnd, kTimerSave);
                return 0;
            }
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

void PaintToWindow(HWND h, St& s) {
    const int w = s.w, hh = s.h;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -hh;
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
            // 天气/日历/计算器按 300 基准宽等比缩放绘制；便签自由拉伸，不缩放内容
            const float k = (s.id == kNote) ? 1.0f : (float)w / (float)kBaseW;
            if (k != 1.0f) g.ScaleTransform(k, k);
            PaintWidget(g, s, s.id == kNote ? w : kBaseW, s.id == kNote ? hh : BaseH(s.id));
            g.ResetTransform();
            DrawResizeGrip(g, w, hh, s.hotGrip);
        }
        POINT ptSrc = {0, 0};
        SIZE sz = {w, hh};
        BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(h, screen, nullptr, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);
}

LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return DefWindowProcW(h, msg, wp, lp);
    }
    St* sp = (St*)GetWindowLongPtrW(h, GWLP_USERDATA);
    if (!sp) return DefWindowProcW(h, msg, wp, lp);
    St& s = *sp;

    switch (msg) {
    case WM_WINDOWPOSCHANGING: {
        // 桌面小组件常驻桌面层：被点击/激活时也不浮到已打开的文件窗口上面，也不沉到 Win10 桌面壳下面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && !(wpz->flags & SWP_NOZORDER)) {
            HWND a = DesktopLayerAnchor(h);
            if (a == h) wpz->flags |= SWP_NOZORDER;
            else wpz->hwndInsertAfter = a;
        }
        break;
    }
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &pt);
        if (InGrip(s, pt.x, pt.y)) return HTCLIENT;
        return HitKey(s, pt.x, pt.y) >= 0 ? HTCLIENT : HTCAPTION;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt = {};
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (InGrip(s, pt.x, pt.y)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZENWSE));
                return TRUE;
            }
        }
        break;
    case WM_NCLBUTTONDBLCLK:
        return 0;
    case WM_NCMOUSEMOVE:
        if (s.hotKey != -1) { s.hotKey = -1; InvalidateRect(h, nullptr, FALSE); }
        break;
    case WM_MOUSEMOVE: {
        if (s.resizing) {
            POINT cp = {};
            GetCursorPos(&cp);
            int nw = s.rzStartW + (cp.x - s.rzStartCursor.x);
            int nh = s.rzStartH + (cp.y - s.rzStartCursor.y);
            ApplySize(s, nw, nh);
            return 0;
        }
        if (!s.tracking) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            s.tracking = true;
        }
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        bool g = InGrip(s, mx, my);
        if (g != s.hotGrip) { s.hotGrip = g; InvalidateRect(h, nullptr, FALSE); }
        int k = HitKey(s, mx, my);
        if (k != s.hotKey) { s.hotKey = k; InvalidateRect(h, nullptr, FALSE); }
        break;
    }
    case WM_MOUSELEAVE:
        s.tracking = false;
        if (s.hotKey != -1 || s.pressKey != -1 || s.hotGrip) {
            s.hotKey = -1;
            s.pressKey = -1;
            s.hotGrip = false;
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDOWN: {
        int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        if (s.id == kNote && my >= 40 && HitKey(s, mx, my) < 0) {
            // 兜底：点到便签输入区（万一编辑框宿主没在最上层）时，把宿主拉回正上方并聚焦输入框
            SyncNoteEdit(s);
            if (s.editHost) SetForegroundWindow(s.editHost);
            if (s.edit) SetFocus(s.edit);
            return 0;
        }
        if (InGrip(s, mx, my)) {
            s.resizing = true;
            s.rzStartW = s.w;
            s.rzStartH = s.h;
            GetCursorPos(&s.rzStartCursor);
            SetCapture(h);
            SetFocus(h);
            return 0;
        }
        int k = HitKey(s, mx, my);
        if (k >= 0) {
            s.pressKey = k;
            SetForegroundWindow(h);
            SetFocus(h);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (s.resizing) {
            s.resizing = false;
            ReleaseCapture();
            SaveIni();
            return 0;
        }
        if (s.pressKey >= 0) {
            int k = HitKey(s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            int pressed = s.pressKey;
            s.pressKey = -1;
            if (k == pressed) OnKey(s, k);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
    case WM_CAPTURECHANGED:
        if (s.resizing) {
            s.resizing = false;
            SaveIni();
        }
        break;
    case WM_RBUTTONUP: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(h, &pt);
        ShowWidgetMenu(s, pt);
        break;
    }
    case WM_NCRBUTTONUP: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ShowWidgetMenu(s, pt);
        break;
    }
    case WM_KEYDOWN:
        if (s.id == kCalculator) {
            if (wp == VK_RETURN) { CalcFeed(s, L"="); InvalidateRect(h, nullptr, FALSE); }
            else if (wp == VK_BACK) { CalcFeed(s, L"←"); InvalidateRect(h, nullptr, FALSE); }
            else if (wp == VK_ESCAPE) { CalcFeed(s, L"C"); InvalidateRect(h, nullptr, FALSE); }
        }
        break;
    case WM_CHAR:
        if (s.id == kCalculator) {
            wchar_t c = (wchar_t)wp;
            std::wstring tok;
            if (c >= L'0' && c <= L'9') tok.assign(1, c);
            else if (c == L'.' || c == L'(' || c == L')') tok.assign(1, c);
            else if (c == L'+') tok = L"+";
            else if (c == L'-' || c == L'−') tok = L"−";
            else if (c == L'*' || c == L'x' || c == L'X') tok = L"×";
            else if (c == L'/' || c == L'÷') tok = L"÷";
            else if (c == L'=') tok = L"=";
            else if (c == L'c' || c == L'C') tok = L"C";
            if (!tok.empty()) {
                CalcFeed(s, tok);
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        break;
    case WM_TIMER:
        if (wp == kTimerWatch) {
            // 看门狗：录屏里能看到小组件偶尔整块消失 ~130ms 再自己回来（被桌面壳/壁纸瞬盖或误隐藏）。
            // 这里 40ms 级自检一次：被隐藏就立即显示，被桌面壳 / 自家壁纸压住就立即重新插回桌面壳正上方。
            if (!IsWindowVisible(h)) {
                ShowWindow(h, SW_SHOWNA);
                InvalidateRect(h, nullptr, FALSE);
            } else {
                POINT c = { s.w / 2, s.h / 2 };
                ClientToScreen(h, &c);
                HWND at = WindowFromPoint(c);
                if (at && at != h) {
                    wchar_t cls[64] = {};
                    GetClassNameW(at, cls, 63);
                    const bool coveredByShell =
                        !lstrcmpW(cls, L"Progman") || !lstrcmpW(cls, L"WorkerW") ||
                        !lstrcmpW(cls, L"SHELLDLL_DefView") || !lstrcmpW(cls, L"SysListView32") ||
                        !lstrcmpW(cls, L"DynamicWallpaperWnd");
                    if (coveredByShell) PlaceDesktopLayerWindow(h);
                }
            }
        } else if (s.id == kWeather && wp == kTimerWeather) {
            if (GetTickCount() - s.wLastTry >= 10u * 60u * 1000u) FetchWeather(s);
        } else if (s.id == kWeather && wp == kTimerSpin) {
            if (s.wFetching) InvalidateRect(h, nullptr, FALSE);
            else KillTimer(h, kTimerSpin);
        } else if (s.id == kNote && wp == kTimerSave) {
            KillTimer(h, kTimerSave);
            SaveNoteNow(s);
        } else if (wp == kTimerSavePos) {
            KillTimer(h, kTimerSavePos);
            SavePos(s);
        } else if (wp == kTimerShotMsg) {
            KillTimer(h, kTimerShotMsg);
            InvalidateRect(h, nullptr, FALSE);
        } else if (s.id == kCalendar && wp == kTimerClock) {
            SYSTEMTIME lt;
            GetLocalTime(&lt);
            int key = lt.wYear * 10000 + lt.wMonth * 100 + lt.wDay;
            if (key != s.lastToday) {
                s.lastToday = key;
                if (!s.userNavigated) { s.calY = lt.wYear; s.calM = lt.wMonth; }
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        break;
    case WM_MOVE:
    case WM_WINDOWPOSCHANGED:
        if (s.id == kNote) SyncNoteEdit(s);
        if (msg == WM_MOVE) {
            if (s.hwnd) SetTimer(h, kTimerSavePos, 450, nullptr);   // 拖动中防抖保存：刷新/重启不丢贴边位置
            break;
        }
        return DefWindowProcW(h, msg, wp, lp);
    case WM_ENTERSIZEMOVE:
        // 系统移动/缩放循环开始（点住小组件本体或拖拽缩放角）：记下原始矩形
        s.mvActive = GetWindowRect(h, &s.mvStart) != 0;
        break;
    case WM_EXITSIZEMOVE: {
        KillTimer(h, kTimerSavePos);
        RECT rc = {};
        if (s.mvActive && GetWindowRect(h, &rc)) {
            s.mvActive = false;
            const int dx = abs(rc.left - s.mvStart.left), dy = abs(rc.top - s.mvStart.top);
            const int dw = abs((rc.right - rc.left) - (s.mvStart.right - s.mvStart.left));
            const int dh = abs((rc.bottom - rc.top) - (s.mvStart.bottom - s.mvStart.top));
            // 尺寸没变、位移 ≤ 10px：属于“点一下”时的手抖/远程鼠标漂移，弹回原位，不当作拖动
            if (dw == 0 && dh == 0 && dx <= 10 && dy <= 10 && (dx || dy)) {
                SetWindowPos(h, nullptr, s.mvStart.left, s.mvStart.top, 0, 0,
                             SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                KillTimer(h, kTimerSavePos);      // 弹回触发的 WM_MOVE 会重设保存定时器，立刻清掉
            }
        }
        SavePos(s);
        if (s.id == kNote) SyncNoteEdit(s);
        break;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps;
        BeginPaint(h, &ps);
        if (g_gdi) PaintToWindow(h, s);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        return 0;   // 只能从菜单或右键移除，避免误关
    default:
        if (msg == kMsgWeatherDone) {
            WeatherData* wd = (WeatherData*)lp;
            if (!wd || wd->gen != s.wGen) { delete wd; return 0; }   // 选了别的城市后旧结果作废
            s.wFetching = false;
            KillTimer(h, kTimerSpin);
            const bool hadData = s.wHave || s.wd.ok;
            if (wd && wd->ok) {
                s.wHave = true;
                s.wd = *wd;
                s.wErr.clear();
            } else if (hadData) {
                // 已经有上一次的数据：这次刷新失败（断网/城市查询失败）就保留旧数据继续显示，
                // 不把整张卡片切成“获取失败”占位版式再跳回来
                s.wHave = true;
            } else if (wd && !wd->err.empty()) {
                s.wHave = false;
                s.wd = *wd;
                s.wErr = wd->err;
            } else {
                s.wErr = L"天气获取失败，点击刷新重试";
            }
            delete wd;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

} // namespace

void Init(HINSTANCE inst, const std::wstring& cfgDir) {
    g_inst = inst;
    std::wstring dir = cfgDir;
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    g_cfgDir = dir;
    g_ini = dir + L"widgets.ini";
    if (!g_noteBrush) g_noteBrush = CreateSolidBrush(RGB(236, 240, 248));
    if (!g_noteFont) g_noteFont = CreateFontW(-20, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                             DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");

    GdiplusStartupInput si;
    if (GdiplusStartup(&g_gdiToken, &si, nullptr) == Ok) g_gdi = true;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_DBLCLKS;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    WNDCLASSEXW wc2 = {};
    wc2.cbSize = sizeof(wc2);
    wc2.lpfnWndProc = EditHostProc;
    wc2.hInstance = inst;
    wc2.hCursor = LoadCursorW(nullptr, IDC_IBEAM);
    wc2.hbrBackground = nullptr;
    wc2.lpszClassName = kEditHostClass;
    RegisterClassExW(&wc2);

    WNDCLASSEXW wc3 = {};
    wc3.cbSize = sizeof(wc3);
    wc3.lpfnWndProc = CityDlgProc;
    wc3.hInstance = inst;
    wc3.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc3.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc3.lpszClassName = L"WmCityDlg";
    RegisterClassExW(&wc3);

    WNDCLASSEXW wc4 = {};
    wc4.cbSize = sizeof(wc4);
    wc4.lpfnWndProc = ShotOverlayProc;
    wc4.hInstance = inst;
    wc4.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc4.hbrBackground = nullptr;
    wc4.lpszClassName = L"WmShotOverlay";
    RegisterClassExW(&wc4);

    g_w[kWeather].id = kWeather;
    g_w[kWeather].w = kBaseW;
    g_w[kWeather].h = BaseH(kWeather);
    g_w[kCalendar].id = kCalendar;
    g_w[kCalendar].w = kBaseW;
    g_w[kCalendar].h = BaseH(kCalendar);
    g_w[kCalculator].id = kCalculator;
    g_w[kCalculator].w = kBaseW;
    g_w[kCalculator].h = BaseH(kCalculator);
    g_w[kNote].id = kNote;
    g_w[kNote].w = kBaseW;
    g_w[kNote].h = BaseH(kNote);
    g_w[kShot].id = kShot;
    g_w[kShot].w = kBaseW;
    g_w[kShot].h = BaseH(kShot);

    for (int i = 0; i < 5; ++i) {
        DefaultPos(i, g_w[i].x, g_w[i].y);
        g_w[i].open = false;
    }
    LoadIni();
    if (!FindNote(1)) MakeNote(1);
    for (int i = 0; i < 5; ++i) {
        if (i == kNote) continue;
        if (g_w[i].open) {
            g_w[i].open = false;
            OpenWidget(g_w[i]);
        }
    }
    for (size_t i = 0; i < g_notes.size(); ++i) {
        St* n = g_notes[i];
        if (n->open) {
            n->open = false;
            OpenWidget(*n);
        }
    }
}

void Shutdown() {
    for (int i = 0; i < 5; ++i) {
        if (i == kNote) continue;
        if (g_w[i].hwnd) CloseWidget(g_w[i]);
    }
    for (size_t i = 0; i < g_notes.size(); ++i) {
        if (g_notes[i]->hwnd || g_notes[i]->editHost) CloseWidget(*g_notes[i]);
    }
    for (size_t i = 0; i < g_notes.size(); ++i) delete g_notes[i];
    g_notes.clear();
    if (g_noteBrush) { DeleteObject(g_noteBrush); g_noteBrush = nullptr; }
    if (g_noteFont) { DeleteObject(g_noteFont); g_noteFont = nullptr; }
    if (g_gdi) {
        GdiplusShutdown(g_gdiToken);
        g_gdi = false;
    }
    if (g_inst) {
        UnregisterClassW(kClass, g_inst);
        UnregisterClassW(kEditHostClass, g_inst);
        UnregisterClassW(L"WmCityDlg", g_inst);
        UnregisterClassW(L"WmShotOverlay", g_inst);
    }
    g_inst = nullptr;
}

void EnsureLayer() {
    // 桌面刷新 / Explorer 重建 / 点击激活后，把打开着的小组件拉回「桌面壳之上、普通窗口之下」
    for (int i = 0; i < 5; ++i)
        if (g_w[i].open && g_w[i].hwnd && IsWindowVisible(g_w[i].hwnd)) PlaceDesktopLayerWindow(g_w[i].hwnd);
    for (St* n : g_notes) {
        if (n->open && n->hwnd && IsWindowVisible(n->hwnd)) {
            PlaceDesktopLayerWindow(n->hwnd);
            SyncNoteEdit(*n);          // 便签窗口被抬回桌面层后，编辑框宿主保持贴在它正上方
        }
    }
}

bool IsEnabled(int id) {
    if (id < 0 || id > kShot) return false;
    if (id == kNote) {
        for (St* n : g_notes) if (n->open) return true;
        return false;
    }
    return g_w[id].open;
}

void SetEnabled(int id, bool on) {
    if (id < 0 || id > kShot) return;
    if (id == kNote) {
        if (on) {
            if (!g_gdi) return;
            if (g_notes.empty()) MakeNote(1);
            for (St* n : g_notes) if (!n->hwnd) OpenWidget(*n);
        } else {
            for (St* n : g_notes) CloseWidget(*n);
        }
    } else if (on) {
        if (!g_gdi) return;
        OpenWidget(g_w[id]);
    } else {
        CloseWidget(g_w[id]);
    }
    SaveIni();
}

void GetPreview(int id, Preview& out) {
    if (id == kWeather) {
        const St& s = g_w[kWeather];
        out.weatherOk = s.wHave || s.wd.ok;
        out.city = !s.wd.city.empty() ? s.wd.city : (s.wManual && !s.wCity.empty() ? s.wCity : L"当前位置");
        out.cond = out.weatherOk ? WeatherDesc(s.wd.code) : L"";
        out.temp = (int)(s.wd.temp >= 0 ? s.wd.temp + 0.5 : s.wd.temp - 0.5);
        out.code = s.wd.code;
        out.hum = s.wd.hum;
        out.wind = s.wd.wind;
    } else if (id == kCalculator) {
        const St& s = g_w[kCalculator];
        out.calcExpr = s.expr;
        out.calcResult = s.result;
    }
}

void AddNote() {
    DoAddNote();
}

// 全局快捷键（默认 Alt+A）触发微信风格区域截图：框选后可标注、保存、复制，与截图卡片是否开启无关
void TriggerScreenshot() {
    if (!g_gdi) return;
    DoScreenshot(g_w[kShot], false);
}

void SetShotHotkey(const std::wstring& label) {
    if (label.empty()) return;
    g_shotHotkeyLabel = label;
    if (g_w[kShot].hwnd) InvalidateRect(g_w[kShot].hwnd, nullptr, FALSE);
}

std::wstring ShotHotkey() {
    return g_shotHotkeyLabel;
}

void SetShotSaveDir(const std::wstring& dir) {
    g_shotSaveDir = dir;
    if (g_w[kShot].hwnd) InvalidateRect(g_w[kShot].hwnd, nullptr, FALSE);
}

void SetShotDirSaver(void (*cb)(const std::wstring&)) {
    g_shotDirSaver = cb;
}

} // namespace widgets