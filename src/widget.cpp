// widget.cpp —— 桌面小组件：天气 / 日历 / 计算器
// 独立的无边框圆角桌面弹窗（Win32 + GDI+ 双缓冲），由托盘菜单「小组件 ▸」开关。
// 位置/开关状态保存在配置目录 widgets.ini（weather=1|x|y 等）。

#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <wininet.h>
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
const int kNoteEditId = 101;
const float kRadius = 8.0f;  // 与 Win11 DWM 圆角一致，避免亚克力底在四角露出方角
const int kBaseW = 300;      // 所有小组件的基准宽度（缩放时按 w/300 等比缩放绘制）
const float kPi = 3.14159265f;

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

    // 缩放
    bool hotGrip = false;
    bool resizing = false;
    int rzStartW = 0, rzStartH = 0;
    POINT rzStartCursor = {0, 0};
};

St g_w[4];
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
                           Color(104, top.GetR(), top.GetG(), top.GetB()),
                           Color(60, bot.GetR(), bot.GetG(), bot.GetB()));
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

struct FetchArg { HWND hwnd; };

DWORD WINAPI WeatherThread(LPVOID lp) {
    HWND hwnd = ((FetchArg*)lp)->hwnd;
    delete (FetchArg*)lp;

    WeatherData* wd = new WeatherData();
    double lat = 31.8206, lon = 117.229;
    std::wstring city;
    bool gotGeo = false;

    // 1) 定位：ip-api 中文城市优先，失败退回 ipwho.is
    std::string geo;
    if (HttpGet(L"http://ip-api.com/json/?lang=zh-CN", geo)) {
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

    // 标题
    FillCircle(g, 22.0f, 27.0f, 3.0f, acc);
    TextIn(g, L"天气", RectF(31, 15, 90, 24), 13.0f, Color(225, 48, 96, 204), 0, 0, 0);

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

    std::wstring city = (s.wHave && !s.wd.city.empty()) ? s.wd.city : L"当前位置";
    if (!s.wHave) {
        TextIn(g, city, RectF(20, 46, 180, 24), 16.0f, Color(255, 26, 34, 54), 1, 0, 0);
        std::wstring msg = s.wFetching ? L"正在获取天气…"
                          : (s.wErr.empty() ? L"点击右上角按钮刷新天气" : s.wErr);
        TextIn(g, msg, RectF(20, 82, (float)w - 40.0f, 30.0f), 14.0f, Color(220, 66, 82, 116), 0, 0, 1);
        TextIn(g, L"自动定位 · 数据来自 Open-Meteo", RectF(20, (float)h - 30.0f, (float)w - 40.0f, 18.0f),
               11.5f, Color(190, 96, 110, 140), 0, 0, 0);
        return;
    }

    // 城市
    TextIn(g, city, RectF(20, 39, 180, 22), 15.0f, Color(255, 28, 36, 58), 1, 0, 0);

    // 大号温度 + 度符号
    wchar_t tb[32];
    swprintf(tb, 32, L"%.0f", s.wd.temp);
    std::wstring tempStr = tb;
    TextIn(g, tempStr, RectF(20, 54, 180, 62), 54.0f, Color(255, 22, 30, 52), 1, 0, 1);
    float tw = MeasureW(g, tempStr, 54.0f, 1);
    TextIn(g, L"°", RectF(20.0f + tw - 21.0f, 52, 40, 34), 26.0f, Color(220, 62, 78, 110), 0, 0, 0);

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
void PaintWidget(Graphics& g, St& s, int lw, int lh) {
    if (s.id == kWeather) PaintWeather(g, s, lw, lh);
    else if (s.id == kCalendar) PaintCalendar(g, s, lw, lh);
    else if (s.id == kNote) PaintNote(g, s);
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
        return InRect(fx, fy, w - 48.0f, 10.0f, 36.0f, 34.0f) ? 0 : -1;
    }
    if (s.id == kNote) {
        return InRect(fx, fy, w - 58.0f, 10.0f, 42.0f, 30.0f) ? 0 : -1;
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
void SyncNoteEdit(St& s) {
    if (s.id != kNote || !s.editHost || !s.hwnd) return;
    RECT rc = {};
    if (!GetWindowRect(s.hwnd, &rc)) return;
    int ex = 22, ey = 49, ew = s.w - 44, eh = s.h - 69;
    if (ew < 40 || eh < 30) return;
    SetWindowPos(s.editHost, s.hwnd, rc.left + ex, rc.top + ey, ew, eh, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    HRGN rgn = CreateRoundRectRgn(0, 0, ew + 1, eh + 1, 16, 16);
    if (rgn) SetWindowRgn(s.editHost, rgn, TRUE);
    if (s.edit) MoveWindow(s.edit, 0, 0, ew, eh, TRUE);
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
    } else                    { x = wa.right - 652; y = wa.bottom - 480; }
}

void ClampToWork(St& s) {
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
    line("calendar", g_w[kCalendar]);
    line("calculator", g_w[kCalculator]);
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
        int id = -1, nidx = 0;
        if (!strcmp(line, "weather")) id = kWeather;
        else if (!strcmp(line, "calendar")) id = kCalendar;
        else if (!strcmp(line, "calculator")) id = kCalculator;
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

void OnKey(St& s, int key) {
    if (s.id == kWeather) {
        if (key == 0) FetchWeather(s);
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
    } else lstrcpyW(title, L"桌面小组件 · 计算器");

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED, kClass, title, WS_POPUP | WS_CLIPCHILDREN,
                             s.x, s.y, s.w, s.h, nullptr, nullptr, g_inst, &s);
    if (!h) return;
    s.hwnd = h;
    s.open = true;
    ApplyWindowRegion(h, s.w, s.h);
    ApplyGlass(h);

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
    } else {
        s.expr.clear();
        s.result.clear();
        s.justEval = false;
        s.calcErr = false;
    }

    SetWindowPos(h, HWND_BOTTOM, s.x, s.y, s.w, s.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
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
        // 便签编辑框始终紧贴其小组件之上，不浮到其它普通窗口上面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && !(wpz->flags & SWP_NOZORDER) && s.hwnd) wpz->hwndInsertAfter = s.hwnd;
        break;
    }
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
        // 桌面小组件常驻最底层：被点击/激活时也不浮到已打开的文件窗口上面
        WINDOWPOS* wpz = (WINDOWPOS*)lp;
        if (wpz && !(wpz->flags & SWP_NOZORDER)) wpz->hwndInsertAfter = HWND_BOTTOM;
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
        if (s.id == kWeather && wp == kTimerWeather) {
            if (GetTickCount() - s.wLastTry >= 10u * 60u * 1000u) FetchWeather(s);
        } else if (s.id == kWeather && wp == kTimerSpin) {
            if (s.wFetching) InvalidateRect(h, nullptr, FALSE);
            else KillTimer(h, kTimerSpin);
        } else if (s.id == kNote && wp == kTimerSave) {
            KillTimer(h, kTimerSave);
            SaveNoteNow(s);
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
        if (msg == WM_MOVE) break;
        return DefWindowProcW(h, msg, wp, lp);
    case WM_EXITSIZEMOVE:
        SavePos(s);
        if (s.id == kNote) SyncNoteEdit(s);
        break;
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
            s.wFetching = false;
            KillTimer(h, kTimerSpin);
            if (wd && wd->ok) {
                s.wHave = true;
                s.wd = *wd;
                s.wErr.clear();
            } else if (!s.wHave) {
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

    for (int i = 0; i < 4; ++i) {
        DefaultPos(i, g_w[i].x, g_w[i].y);
        g_w[i].open = false;
    }
    LoadIni();
    if (!FindNote(1)) MakeNote(1);
    for (int i = 0; i < 3; ++i) {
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
    for (int i = 0; i < 3; ++i) {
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
    }
    g_inst = nullptr;
}

bool IsEnabled(int id) {
    if (id < 0 || id > kNote) return false;
    if (id == kNote) {
        for (St* n : g_notes) if (n->open) return true;
        return false;
    }
    return g_w[id].open;
}

void SetEnabled(int id, bool on) {
    if (id < 0 || id > kNote) return;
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

void AddNote() {
    DoAddNote();
}

} // namespace widgets