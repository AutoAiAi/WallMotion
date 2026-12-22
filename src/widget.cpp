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
#include "widget.h"

using namespace Gdiplus;
using std::min;
using std::max;

namespace widgets {
namespace {

const wchar_t* kClass = L"WmDesktopWidget";
const UINT kMsgWeatherDone = WM_APP + 58;
const UINT_PTR kTimerWeather = 1;
const UINT_PTR kTimerClock = 2;

struct WeatherData {
    bool ok = false;
    std::wstring city;
    double temp = 0.0;
    int hum = 0;
    double wind = 0.0;
    int code = 0;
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
    std::wstring expr;      // 当前输入（也是 = 之后的大号结果）
    std::wstring result;    // 实时预览
    bool justEval = false;
    bool calcErr = false;
};

St g_w[3];
std::wstring g_ini;
HINSTANCE g_inst = nullptr;
ULONG_PTR g_gdiToken = 0;
bool g_gdi = false;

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

// 深色毛玻璃风格卡片底：对角渐变 + 顶部高光 + 细白描边 + 顶部居中强调条
void DrawCardBase(Graphics& g, int w, int h, const Color& top, const Color& bot, const Color& accent) {
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w * 0.35f, (float)h), top, bot);
    g.FillRectangle(&lg, 0, 0, w, h);
    LinearGradientBrush gloss(PointF(0, 0), PointF(0, 88), Color(18, 255, 255, 255), Color(0, 255, 255, 255));
    g.FillRectangle(&gloss, 0, 0, w, 88);
    FillRound(g, (float)w * 0.5f - 22.0f, 0.0f, 44.0f, 2.6f, 1.3f, accent);
    GraphicsPath path;
    RoundPath(path, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, 16.0f);
    Pen pen(Color(58, 255, 255, 255), 1.0f);
    g.DrawPath(&pen, &path);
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

bool HasKey(const std::string& s, size_t from, const char* key) {
    size_t p = 0;
    return JsonKeyPos(s, from, key, p);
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
    wchar_t url[512];
    swprintf(url, 512,
             L"https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             L"&current=temperature_2m,relative_humidity_2m,weather_code,wind_speed_10m&timezone=auto",
             lat, lon);
    std::string wx;
    if (HttpGet(url, wx)) {
        size_t from = 0;
        size_t p = 0;
        if (JsonKeyPos(wx, 0, "current", p)) from = p;
        double t = 0, h = 0, code = 0, wind = 0;
        if (JsonNum(wx, from, "temperature_2m", t)) {
            wd->ok = true;
            wd->city = city;
            wd->temp = t;
            if (JsonNum(wx, from, "relative_humidity_2m", h)) wd->hum = (int)(h + 0.5);
            if (JsonNum(wx, from, "weather_code", code)) wd->code = (int)(code + 0.5);
            if (JsonNum(wx, from, "wind_speed_10m", wind)) wd->wind = wind;
            (void)HasKey;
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
    FetchArg* a = new FetchArg();
    a->hwnd = s.hwnd;
    HANDLE th = CreateThread(nullptr, 0, WeatherThread, a, 0, nullptr);
    if (th) {
        CloseHandle(th);
    } else {
        delete a;
        s.wFetching = false;
        s.wErr = L"网络线程创建失败";
    }
    InvalidateRect(s.hwnd, nullptr, FALSE);
}

void PaintWeather(Graphics& g, St& s) {
    const int w = s.w, h = s.h;
    const Color acc(230, 92, 168, 255);
    DrawCardBase(g, w, h, Color(255, 38, 66, 118), Color(255, 17, 24, 42), acc);

    FillCircle(g, 24.0f, 25.0f, 3.0f, acc);
    TextIn(g, L"天气", RectF(33, 14, 90, 22), 13.0f, Color(200, 190, 205, 228), 0, 0, 0);

    // 刷新按钮
    {
        const float bx = (float)w - 96.0f, by = 13.0f, bw = 80.0f, bh = 26.0f;
        bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        if (pr) FillRound(g, bx, by, bw, bh, 13.0f, Color(255, 34, 60, 118));
        else if (hot) FillRound(g, bx, by, bw, bh, 13.0f, Color(60, 255, 255, 255));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 12.5f, Color(66, 255, 255, 255));
        TextIn(g, s.wFetching ? L"更新中" : L"刷新", RectF(bx, by - 1.0f, bw, bh), 12.5f,
               Color(255, 232, 240, 255), 0, 1, 1);
    }

    std::wstring city = (s.wHave && !s.wd.city.empty()) ? s.wd.city : L"当前位置";
    TextIn(g, city, RectF(18, 40, 150, 24), 17.0f, Color(255, 238, 242, 250), 1, 0, 0);
    if (s.wHave) {
        TextIn(g, WeatherDesc(s.wd.code), RectF(w - 168, 40, 150, 24), 14.0f,
               Color(215, 200, 214, 240), 0, 2, 0);

        wchar_t tb[32];
        swprintf(tb, 32, L"%.0f°", s.wd.temp);
        TextIn(g, tb, RectF(16, 60, 170, 62), 52.0f, Color(255, 255, 255, 255), 1, 0, 0);

        wchar_t db[128];
        swprintf(db, 128, L"湿度 %d%%     风速 %.0f km/h", s.wd.hum, s.wd.wind);
        TextIn(g, db, RectF(18, (float)h - 32.0f, (float)w - 36.0f, 20.0f), 12.5f,
               Color(190, 190, 206, 232), 0, 0, 0);
    } else {
        std::wstring msg = s.wFetching ? L"正在获取天气…"
                          : (s.wErr.empty() ? L"点击「刷新」获取天气" : s.wErr);
        TextIn(g, msg, RectF(18, 72, (float)w - 36.0f, 34.0f), 15.0f, Color(205, 195, 210, 236), 0, 0, 1);
        TextIn(g, L"自动定位 · 数据来自 Open-Meteo", RectF(18, (float)h - 32.0f, (float)w - 36.0f, 20.0f),
               11.5f, Color(140, 160, 178, 208), 0, 0, 0);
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
    return ((int)out.wDayOfWeek + 6) % 7;   // 0 = 周一
}

void CalendarInitMonth(St& s) {
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    s.calY = lt.wYear;
    s.calM = lt.wMonth;
    s.userNavigated = false;
    s.lastToday = lt.wYear * 10000 + lt.wMonth * 100 + lt.wDay;
}

void PaintCalendar(Graphics& g, St& s) {
    const int w = s.w, h = s.h;
    const Color acc(235, 176, 138, 255);
    DrawCardBase(g, w, h, Color(255, 52, 42, 80), Color(255, 22, 18, 36), acc);

    wchar_t hb[32];
    swprintf(hb, 32, L"%d年%d月", s.calY, s.calM);
    TextIn(g, hb, RectF(18, 11, 160, 28), 17.0f, Color(255, 240, 240, 250), 1, 0, 1);

    // 「今天」按钮
    {
        float x = (float)w - 142.0f, y = 13.0f, bw = 46.0f, bh = 26.0f;
        bool hot = s.hotKey == 2, pr = s.pressKey == 2;
        if (pr) FillRound(g, x, y, bw, bh, 13.0f, Color(110, 255, 255, 255));
        else if (hot) FillRound(g, x, y, bw, bh, 13.0f, Color(55, 255, 255, 255));
        StrokeRound(g, x + 0.5f, y + 0.5f, bw - 1.0f, bh - 1.0f, 13.0f, Color(60, 255, 255, 255));
        TextIn(g, L"今天", RectF(x, y - 1.0f, bw, bh), 12.5f, Color(235, 240, 242, 252), 0, 1, 1);
    }

    auto navBtn = [&](float x, float y, int key, bool right) {
        bool hot = s.hotKey == key, pr = s.pressKey == key;
        if (pr) FillRound(g, x, y, 26.0f, 26.0f, 8.0f, Color(110, 255, 255, 255));
        else if (hot) FillRound(g, x, y, 26.0f, 26.0f, 8.0f, Color(52, 255, 255, 255));
        StrokeRound(g, x + 0.5f, y + 0.5f, 25.0f, 25.0f, 8.0f, Color(48, 255, 255, 255));
        Color ac = Color(235, 240, 240, 250);
        Pen pen(ac, 1.8f);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        float cx = x + 13.0f, cy = y + 13.0f;
        float dx = right ? 2.8f : -2.8f;
        g.DrawLine(&pen, cx - dx, cy - 5.0f, cx + dx, cy);
        g.DrawLine(&pen, cx + dx, cy, cx - dx, cy + 5.0f);
    };
    navBtn((float)w - 88.0f, 13.0f, 0, false);
    navBtn((float)w - 56.0f, 13.0f, 1, true);

    // 星期表头
    static const wchar_t* kWd[7] = {L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
    const float margin = 12.0f;
    const float cw = ((float)w - margin * 2.0f) / 7.0f;
    for (int col = 0; col < 7; ++col) {
        float cx = margin + col * cw + cw * 0.5f;
        TextIn(g, kWd[col], RectF(cx - cw * 0.5f, 49.0f, cw, 20.0f), 12.0f,
               col >= 5 ? Color(200, 235, 170, 160) : Color(160, 168, 180, 206), 0, 1, 1);
    }

    // 日期网格
    const float gy = 74.0f, rh = 36.0f;
    const int dim = DaysInMonth(s.calY, s.calM);
    const int first = FirstWeekdayMon(s.calY, s.calM);
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    const bool thisMonth = (lt.wYear == s.calY && lt.wMonth == s.calM);
    const Color accFill(255, 108, 144, 255);
    for (int d = 1; d <= dim; ++d) {
        int idx = first + d - 1;
        int col = idx % 7;
        int row = idx / 7;
        if (row > 5) break;
        float cx = margin + col * cw + cw * 0.5f;
        float cy = gy + row * rh + rh * 0.5f;
        bool today = thisMonth && lt.wDay == d;
        if (today) FillCircle(g, cx, cy, 14.5f, accFill);
        Color tc = today ? Color(255, 255, 255, 255)
                         : (col >= 5 ? Color(225, 236, 176, 148) : Color(255, 232, 235, 245));
        wchar_t db[8];
        swprintf(db, 8, L"%d", d);
        TextIn(g, db, RectF(cx - 20.0f, cy - 12.0f, 40.0f, 24.0f), 14.0f, tc, today ? 1 : 0, 1, 1);
    }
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

void PaintCalc(Graphics& g, St& s) {
    const int w = s.w, h = s.h;
    const Color acc(235, 104, 156, 255);
    DrawCardBase(g, w, h, Color(255, 38, 44, 62), Color(255, 16, 19, 28), acc);

    TextIn(g, L"计算器", RectF(18, 12, 100, 20), 12.5f, Color(170, 168, 180, 206), 0, 0, 0);
    if (s.calcErr) {
        TextIn(g, L"表达式错误", RectF((float)w - 180.0f, 12, 162, 20), 12.5f,
               Color(255, 240, 120, 120), 0, 2, 0);
    } else if (!s.result.empty()) {
        TextIn(g, L"= " + s.result, RectF((float)w - 236.0f, 12, 218, 20), 13.0f,
               Color(210, 150, 185, 255), 0, 2, 0);
    }

    // 大号输入/结果行
    std::wstring big = s.expr.empty() ? L"0" : s.expr;
    float px = 31.0f;
    while (px > 17.0f && MeasureW(g, big, px, 1) > (float)w - 36.0f) px -= 1.0f;
    if (MeasureW(g, big, px, 1) > (float)w - 36.0f) {
        while (big.size() > 1 && MeasureW(g, L"…" + big, px, 1) > (float)w - 36.0f) big.erase(big.begin());
        big = L"…" + big;
    }
    TextIn(g, big, RectF(16, 32, (float)w - 32.0f, 68.0f), px,
           s.expr.empty() ? Color(150, 230, 236, 248) : Color(255, 255, 255, 255), 1, 2, 1);

    // 4 x 5 键盘
    const float m = 14.0f, gap = 8.0f, top = 114.0f, kh = 54.0f;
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
            Color bg;
            Color txt(255, 240, 244, 252);
            if (isEq) {
                bg = pr ? Color(255, 52, 104, 220) : (hot ? Color(255, 116, 168, 255) : Color(255, 88, 140, 250));
            } else if (isOp) {
                bg = pr ? Color(255, 38, 70, 158) : (hot ? Color(255, 76, 118, 214) : Color(255, 56, 94, 190));
            } else if (isFunc) {
                if (idx == 0) {
                    bg = pr ? Color(255, 110, 48, 66) : (hot ? Color(255, 124, 64, 84) : Color(255, 92, 52, 70));
                } else {
                    bg = pr ? Color(255, 42, 44, 58) : (hot ? Color(255, 74, 78, 96) : Color(255, 58, 62, 80));
                }
            } else {
                bg = pr ? Color(255, 36, 42, 58) : (hot ? Color(255, 68, 76, 98) : Color(255, 47, 53, 70));
            }
            FillRound(g, x, y, kw, kh, 12.0f, bg);
            StrokeRound(g, x + 0.5f, y + 0.5f, kw - 1.0f, kh - 1.0f, 12.0f, Color(36, 255, 255, 255));
            float fpx = lbl.size() == 1 ? ((isOp || isEq) ? 24.0f : 20.0f) : 17.0f;
            TextIn(g, lbl, RectF(x, y - 1.0f, kw, kh), fpx, txt, (isOp || isEq) ? 1 : 0, 1, 1);
        }
    }
}

void PaintWidget(Graphics& g, St& s) {
    if (s.id == kWeather) PaintWeather(g, s);
    else if (s.id == kCalendar) PaintCalendar(g, s);
    else PaintCalc(g, s);
}

// ---------------------------------------------------------------- 命中 / 交互
bool InRect(float x, float y, float rx, float ry, float rw, float rh) {
    return x >= rx && x < rx + rw && y >= ry && y < ry + rh;
}

int HitKey(const St& s, int x, int y) {
    const float fx = (float)x, fy = (float)y;
    const float w = (float)s.w;
    if (s.id == kWeather) {
        return InRect(fx, fy, w - 96.0f, 13.0f, 80.0f, 26.0f) ? 0 : -1;
    }
    if (s.id == kCalendar) {
        if (InRect(fx, fy, w - 142.0f, 13.0f, 46.0f, 26.0f)) return 2;
        if (InRect(fx, fy, w - 88.0f, 13.0f, 26.0f, 26.0f)) return 0;
        if (InRect(fx, fy, w - 56.0f, 13.0f, 26.0f, 26.0f)) return 1;
        return -1;
    }
    const float m = 14.0f, gap = 8.0f, top = 114.0f, kh = 54.0f;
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

// ---------------------------------------------------------------- 配置
void DefaultPos(int id, int& x, int& y) {
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (id == kWeather)       { x = wa.right - 328; y = wa.bottom - 556; }
    else if (id == kCalendar) { x = wa.right - 328; y = wa.bottom - 370; }
    else                      { x = wa.right - 652; y = wa.bottom - 480; }
}

void ClampToWork(int id) {
    St& s = g_w[id];
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    s.x = max((int)wa.left, min(s.x, (int)wa.right - s.w));
    s.y = max((int)wa.top, min(s.y, (int)wa.bottom - s.h));
}

void SaveIni() {
    if (g_ini.empty()) return;
    FILE* f = _wfopen(g_ini.c_str(), L"w");
    if (!f) return;
    fprintf(f, "weather=%d|%d|%d\n", g_w[kWeather].open ? 1 : 0, g_w[kWeather].x, g_w[kWeather].y);
    fprintf(f, "calendar=%d|%d|%d\n", g_w[kCalendar].open ? 1 : 0, g_w[kCalendar].x, g_w[kCalendar].y);
    fprintf(f, "calculator=%d|%d|%d\n", g_w[kCalculator].open ? 1 : 0, g_w[kCalculator].x, g_w[kCalculator].y);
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
        int id = -1;
        if (!strcmp(line, "weather")) id = kWeather;
        else if (!strcmp(line, "calendar")) id = kCalendar;
        else if (!strcmp(line, "calculator")) id = kCalculator;
        if (id < 0) continue;
        int en = 0, x = 0, y = 0;
        int got = sscanf(eq + 1, "%d|%d|%d", &en, &x, &y);
        if (got >= 1) {
            g_w[id].open = (en != 0);
            if (got >= 3 && (x != 0 || y != 0)) { g_w[id].x = x; g_w[id].y = y; }
        }
    }
    fclose(f);
}

// ---------------------------------------------------------------- 窗口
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
    } else if (s.id == kCalculator) {
        if (key >= 0 && key < 20) CalcFeed(s, kCalcKeys[key]);
    }
}

void ShowWidgetMenu(St& s, POINT pt) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"移到默认位置");
    AppendMenuW(m, MF_STRING, 2, L"移除小组件");
    SetForegroundWindow(s.hwnd);
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_RIGHTBUTTON, pt.x, pt.y, 0, s.hwnd, nullptr);
    DestroyMenu(m);
    if (cmd == 1) {
        int nx = 0, ny = 0;
        DefaultPos(s.id, nx, ny);
        s.x = nx;
        s.y = ny;
        ClampToWork(s.id);
        SetWindowPos(s.hwnd, nullptr, s.x, s.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SaveIni();
    } else if (cmd == 2) {
        SetEnabled(s.id, false);
    }
}

void PaintToWindow(HWND h, St& s) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(h, &ps);
    if (!dc) return;
    const int w = s.w, hh = s.h;
    HDC mem = CreateCompatibleDC(dc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -hh;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Graphics g(mem);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.Clear(Color(255, 20, 24, 36));
            PaintWidget(g, s);
        }
        BitBlt(dc, 0, 0, w, hh, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    EndPaint(h, &ps);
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
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &pt);
        return HitKey(s, pt.x, pt.y) >= 0 ? HTCLIENT : HTCAPTION;
    }
    case WM_NCLBUTTONDBLCLK:
        return 0;
    case WM_NCMOUSEMOVE:
        if (s.hotKey != -1) { s.hotKey = -1; InvalidateRect(h, nullptr, FALSE); }
        break;
    case WM_MOUSEMOVE: {
        if (!s.tracking) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            s.tracking = true;
        }
        int k = HitKey(s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (k != s.hotKey) { s.hotKey = k; InvalidateRect(h, nullptr, FALSE); }
        break;
    }
    case WM_MOUSELEAVE:
        s.tracking = false;
        if (s.hotKey != -1 || s.pressKey != -1) {
            s.hotKey = -1;
            s.pressKey = -1;
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case WM_LBUTTONDOWN: {
        int k = HitKey(s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
        if (k >= 0) {
            s.pressKey = k;
            SetForegroundWindow(h);
            SetFocus(h);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
    case WM_LBUTTONUP: {
        if (s.pressKey >= 0) {
            int k = HitKey(s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            int pressed = s.pressKey;
            s.pressKey = -1;
            if (k == pressed) OnKey(s, k);
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    }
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
    case WM_EXITSIZEMOVE:
        SavePos(s);
        break;
    case WM_PAINT:
        PaintToWindow(h, s);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_CLOSE:
        return 0;   // 只能从菜单或右键移除，避免误关
    default:
        if (msg == kMsgWeatherDone) {
            WeatherData* wd = (WeatherData*)lp;
            s.wFetching = false;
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

void OpenWidget(int id) {
    St& s = g_w[id];
    if (s.hwnd) return;
    ClampToWork(id);
    wchar_t title[64] = {};
    if (id == kWeather) lstrcpyW(title, L"桌面小组件 · 天气");
    else if (id == kCalendar) lstrcpyW(title, L"桌面小组件 · 日历");
    else lstrcpyW(title, L"桌面小组件 · 计算器");

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, title, WS_POPUP,
                             s.x, s.y, s.w, s.h, nullptr, nullptr, g_inst, &s);
    if (!h) return;
    s.hwnd = h;
    s.open = true;
    HRGN rgn = CreateRoundRectRgn(0, 0, s.w + 1, s.h + 1, 32, 32);
    if (rgn) SetWindowRgn(h, rgn, TRUE);

    if (id == kWeather) {
        s.wFetching = false;
        s.wLastTry = 0;
        SetTimer(h, kTimerWeather, 60000, nullptr);
        FetchWeather(s);
    } else if (id == kCalendar) {
        CalendarInitMonth(s);
        SetTimer(h, kTimerClock, 60000, nullptr);
    } else {
        s.expr.clear();
        s.result.clear();
        s.justEval = false;
        s.calcErr = false;
    }

    SetWindowPos(h, HWND_TOP, s.x, s.y, s.w, s.h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(h, nullptr, TRUE);
}

void CloseWidget(int id) {
    St& s = g_w[id];
    s.open = false;
    if (s.hwnd) {
        HWND h = s.hwnd;
        s.hwnd = nullptr;
        DestroyWindow(h);
    }
}

} // namespace

void Init(HINSTANCE inst, const std::wstring& cfgDir) {
    g_inst = inst;
    g_ini = cfgDir;
    if (!g_ini.empty() && g_ini.back() != L'\\' && g_ini.back() != L'/') g_ini += L'\\';
    g_ini += L"widgets.ini";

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

    g_w[kWeather].id = kWeather;
    g_w[kWeather].w = 300;
    g_w[kWeather].h = 170;
    g_w[kCalendar].id = kCalendar;
    g_w[kCalendar].w = 300;
    g_w[kCalendar].h = 308;
    g_w[kCalculator].id = kCalculator;
    g_w[kCalculator].w = 300;
    g_w[kCalculator].h = 432;

    for (int i = 0; i < 3; ++i) {
        DefaultPos(i, g_w[i].x, g_w[i].y);
        g_w[i].open = false;
    }
    LoadIni();
    for (int i = 0; i < 3; ++i) {
        if (g_w[i].open) {
            g_w[i].open = false;
            OpenWidget(i);
        }
    }
}

void Shutdown() {
    for (int i = 0; i < 3; ++i) {
        if (g_w[i].hwnd) {
            HWND h = g_w[i].hwnd;
            g_w[i].hwnd = nullptr;
            DestroyWindow(h);
        }
    }
    if (g_gdi) {
        GdiplusShutdown(g_gdiToken);
        g_gdi = false;
    }
    if (g_inst) UnregisterClassW(kClass, g_inst);
    g_inst = nullptr;
}

bool IsEnabled(int id) {
    if (id < 0 || id >= 3) return false;
    return g_w[id].open;
}

void SetEnabled(int id, bool on) {
    if (id < 0 || id >= 3) return;
    if (on) {
        if (!g_gdi) return;
        OpenWidget(id);
    } else {
        CloseWidget(id);
    }
    SaveIni();
}

} // namespace widgets