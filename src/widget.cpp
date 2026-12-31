// widget.cpp —— 桌面小组件：天气 / 日历 / 计算器
// 独立的无边框圆角桌面弹窗（Win32 + GDI+ 双缓冲），由托盘菜单「小组件 ▸」开关。
// 位置/开关状态保存在配置目录 widgets.ini（weather=1|x|y 等）。

#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <wininet.h>
#include <pdh.h>
#include <wbemcli.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <mmsystem.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <ctime>
#include <memory>
#include <string>
#include <vector>
#include <algorithm>
#include "widget.h"
#include "config.h"
#include "lunar.h"
#include "deskzorder.h"
#include "nav.h"

using namespace Gdiplus;
using std::min;
using std::max;

namespace widgets {
namespace {

const wchar_t* kClass = L"WmDesktopWidget";
const wchar_t* kEditHostClass = L"WmNoteEditHost";
const UINT kMsgWeatherDone = WM_APP + 58;
const UINT_PTR kTimerWeather = 1;
const DWORD kWeatherRefreshMs = 2u * 60u * 60u * 1000u;   // 天气后台自动刷新间隔：每 2 小时一次
bool OtherDesktopWidgetAbove(HWND h);
const UINT_PTR kTimerClock = 2;
const UINT_PTR kTimerSpin = 3;
const UINT_PTR kTimerSave = 4;
const UINT_PTR kTimerSavePos = 5;
const UINT_PTR kTimerShotMsg = 6;
const UINT_PTR kTimerWatch = 7;     // 小组件看门狗（40ms）：防止被桌面壳/壁纸瞬盖或误隐藏时“跳一下/闪一下”
const UINT_PTR kTimerStatus = 8;    // 系统状态：每 1 秒刷新 CPU / 内存 / 电池
const UINT_PTR kTimerMuyu = 9;      // 赛博木鱼：敲击动效
const UINT_PTR kTimerPomo = 10;     // 番茄时钟：倒计时
const UINT_PTR kTimerStock = 11;    // 股票：定时刷新行情
const UINT_PTR kTimerForex = 12;    // 汇率：定时刷新
const UINT_PTR kTimerMusic = 13;    // 音乐播放：进度刷新 / 播完自动下一首
const UINT_PTR kTimerMusicSpin = 14;// 音乐播放：光盘旋转动画
const UINT_PTR kTimerTodo = 15;     // 待办：定时提醒检查（每秒）
const UINT kMsgQuoteDone = WM_APP + 60;   // 股票/汇率后台拉取完成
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
    if (g_shotSaveDir.empty()) return Tr(L"图片\\Screenshots", L"Pictures\\Screenshots");
    std::wstring d = g_shotSaveDir;
    while (d.size() > 3 && (d.back() == L'\\' || d.back() == L'/')) d.pop_back();
    const size_t sl = d.find_last_of(L"\\/");
    return (sl == std::wstring::npos) ? d : d.substr(sl + 1);
}
std::wstring ShotSavedHint() { return Tr(L"已保存到 ", L"Saved to ") + ShotDirLabel() + Tr(L" 并复制到剪贴板", L" and copied to clipboard"); }

struct HourW { int hour = 0; double temp = 0.0; int code = 0; };
struct DayW { int month = 0, day = 0, wd = 0; double tmax = 0.0, tmin = 0.0; int code = 0; };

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
    bool isDay = true;
    int windDir = 0;        // 风向（度）
    int pressure = 0;       // 海平面气压 hPa
    std::vector<HourW> hours;   // 未来 24 小时（从当前整点起）
    std::vector<DayW> days;     // 未来 7 天（含今天）
    std::wstring err;   // 手动选城市失败等错误提示
    int gen = 0;        // 抓取代次：忽略过期线程结果
};

struct TodoItem { std::wstring text; bool done = false; long long remindAt = 0; bool reminded = false; };
struct TodoList { std::wstring name; std::vector<TodoItem> items; };
struct AnniItem { std::wstring name; int year = 2026, month = 1, day = 1; bool annual = true; };
struct StockItem { std::wstring code, name; double price = 0.0, prevClose = 0.0, pct = 0.0; bool ok = false; };
struct ForexItem { std::wstring code, name; double cny = 0.0; };
struct HabitItem { std::wstring name; int streak = 0; int lastDay = 0; };
struct BookItem { bool income = false; double amount = 0.0; int cat = 0; int dayKey = 0; };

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
    int calSelY = 0, calSelM = 0, calSelD = 0;   // 中文展开面板当前选中的日期
    int calWeekStart = 0;                        // 0 = 周日起始（中文展开默认），1 = 周一起始

    // AI 翻译
    std::wstring trInput;
    std::wstring trResult;
    std::wstring trErr;
    int trDir = 0;              // 0 自动 / 1 中→英 / 2 英→中
    bool trFocus = false;
    bool trBusy = false;
    int trGen = 0;

    // 代办清单
    bool ckLoaded = false;
    std::vector<TodoItem> ckItems;
    std::wstring ckInput;
    bool ckInputFocus = false;

    // 系统状态（CPU / 内存 / GPU）
    bool sysInit = false;
    float sysCpu = 0.0f;
    float sysMemPct = 0.0f;
    double sysMemTotalGB = 0.0, sysMemAvailGB = 0.0;
    bool sysGpuOk = false;
    float sysGpu = 0.0f;
    bool sysCpuTempOk = false;
    float sysCpuTemp = 0.0f;
    bool sysGpuTempOk = false;
    float sysGpuTemp = 0.0f;
    ULONGLONG sysLastIdle = 0, sysLastKernel = 0, sysLastUser = 0;
    float sysHist[40] = {};
    int sysHistPos = 0, sysHistCount = 0;

    // 计算器
    std::wstring expr;
    std::wstring result;
    bool justEval = false;
    bool calcErr = false;
    std::vector<std::pair<std::wstring, std::wstring>> calcHist;   // 计算历史：表达式 / 结果（Error 也可记录）
    int calcHistScroll = 0;                                       // 历史记录向上翻页偏移（0 = 显示最新）

    // 便签
    int noteIndex = 0;          // 便签编号（1 起，可同时存在多个便签）
    std::wstring notePath;      // 该便签自己的文本文件
    HWND editHost = nullptr;    // 编辑框宿主弹窗（分层窗口上子控件不显示，所以用独立弹出窗口承载 EDIT）
    HWND edit = nullptr;
    bool noteDirty = false;

    // 截图
    std::wstring shotMsg;       // 状态提示（已保存/已复制）
    DWORD shotMsgUntil = 0;

    // 视图级别：0 小 / 1 中 / 2 大 / 3 展开详情（天气、日历、换算器、待办）
    int sizeLevel = 1;
    int preExpandLevel = 2;     // 进入展开前的级别（收起时回到它）
    int preExpandX = 0, preExpandY = 0;
    POINT pressPt = {0, 0};     // 按下位置（计算器括号键分左右半边等）

    // 待办
    std::vector<TodoList> todoLists;
    int todoList = 0;
    bool todoShowDone = true;
    bool todoInputFocus = false;
    bool todoSearchFocus = false;
    bool todoLoaded = false;
    std::wstring todoInput;
    std::wstring todoSearch;
    long long todoInputRemindAt = 0;   // 新待办的定时提醒（可选，0 = 不定时）

    // 换算器
    int convTool = 0;           // 选中的工具（0 基础 / 1 科学 / 2 函数 / 3 房贷 / 4 个税 / 5+ 单位）
    int convBase = 0;           // 单位换算中的基础单位下标
    int convValueFocus = -1;    // 当前输入框：-1 无 / 0 基础数值 / 10+ 贷款 / 20+ 个税
    bool convBufFresh = false;  // 输入框刚获得焦点：首个字符覆盖旧内容
    std::wstring convBuf;       // 数值输入缓冲
    double convBaseVal = 1.0;
    double loanAmount = 1000000.0, loanYears = 30.0, loanRate = 4.9;
    double loanAmount2 = 400000.0, loanRate2 = 3.1;
    int loanType = 0;           // 0 商业贷款 / 1 公积金贷款 / 2 组合贷款
    bool loanEqualPrincipal = false;   // false 等额本息 / true 等额本金
    bool loanShowResult = false;
    double taxSalary = 15000.0, taxInsure = 2000.0, taxExtra = 1000.0;
    int taxType = 0;            // 0 工资薪金 / 1 年终奖金 / 2 劳务报酬
    int taxMonth = 0;           // 1..12，0 = 当前月份
    int convRadixBase = 2;      // 0 二进制 / 1 八进制 / 2 十进制 / 3 十六进制
    std::wstring convRadixBuf;
    int convSideScroll = 0;     // 侧栏滚动像素
    int convScroll = 0;         // 单位卡片滚动像素
    // 科学计算器
    std::wstring sciExpr, sciResult;
    bool sciErr = false, sciDeg = true, sciJustEval = false;
    // 函数计算器
    std::wstring fnExpr = L"sin(x)", fnX = L"1", fnResult;
    bool fnErr = false;
    int fnFocus = 0;            // 0 无 / 1 f(x) / 2 x

    // 倒计时
    bool cdLoaded = false;
    std::wstring cdTitle = L"发工资";
    int cdYear = 2027, cdMonth = 1, cdDay = 10;
    int cdRepeat = 0;          // 0 不重复 / 1 每天 / 2 每周 / 3 每月 / 4 每年
    int cdColor = 0;
    int cdBg = 0;              // 预设背景 0..5
    std::wstring cdCustomBg;   // 自定义图片路径
    int cdMask = 20;           // 遮罩百分比
    bool cdColorTab = false;   // 背景设置页：false 图片 / true 颜色
    int cdPreview = 0;         // 预览级别 0 小 / 1 中 / 2 大
    int cdFocus = 0;           // 0 无 / 1 标题 / 2 日期
    std::wstring cdDateBuf;
    bool cdDraggingMask = false;

    // 纪念日
    bool anniLoaded = false;
    std::vector<AnniItem> annis;
    std::wstring anniName, anniDate;
    int anniFocus = 0;          // 0 无 / 1 名称 / 2 日期
    bool anniAnnual = true;

    // 股票
    bool stockLoaded = false;
    bool stockBusy = false;
    int stockGen = 0;
    DWORD stockLastTry = 0;
    bool stockFailed = false;
    std::vector<StockItem> stocks;
    std::wstring stockInput;

    // 汇率
    bool forexLoaded = false;
    bool forexBusy = false;
    int forexGen = 0;
    DWORD forexLastTry = 0;
    bool forexOffline = true;
    std::vector<ForexItem> forex;

    // 习惯养成
    bool habitLoaded = false;
    std::vector<HabitItem> habits;
    std::wstring habitInput;
    bool habitFocus = false;

    // 赛博木鱼
    bool muyuLoaded = false;
    long long muyuCount = 0;
    float muyuAnim = 0.0f;
    bool muyuSound = true;

    // 记账
    bool bookLoaded = false;
    std::vector<BookItem> books;
    int bookYM = 0;             // 展开面板当前查看的月份（YYYYMM，0 = 当月）
    std::wstring bookAmount;
    int bookCat = 0;
    bool bookIncome = false;
    bool bookFocus = false;

    // 番茄时钟
    bool pomoLoaded = false;
    int pomoMode = 0;           // 0 专注 / 1 短休息 / 2 长休息
    int pomoRemain = 25 * 60;
    bool pomoRunning = false;
    DWORD pomoEnd = 0;
    int pomoDone = 0;
    int pomoDate = 0;

    // 音乐播放
    bool musicLoaded = false;
    bool musicPlaying = false;
    int musicIdx = -1;
    int musicVol = 70;          // 0..100
    int musicLoop = 0;          // 0 顺序播放 / 1 单曲循环 / 2 列表循环
    float musicSpin = 0.0f;     // 光盘旋转角度
    bool musicSeeking = false;  // 正在拖动进度条
    int musicSeekMs = 0;
    bool musicVolDragging = false;  // 正在拖动音量滑块
    int musicPosMs = 0;
    int musicLenMs = 0;
    int musicListScroll = 0;    // 播放列表滚动到第几首（顶部）
    bool musicListScrolling = false; // 正在拖动播放列表滚动条
    std::wstring musicErr;
    std::vector<std::wstring> musicList;
    std::wstring musicLrcTrack;           // 已加载歌词对应的音频路径
    std::vector<int> musicLrcMs;          // 歌词时间轴（毫秒）
    std::vector<std::wstring> musicLrcText;
    std::wstring musicArtTrack;           // 专辑封面已加载的音频路径
    std::shared_ptr<Gdiplus::Bitmap> musicArt;   // 专辑封面（内嵌 APIC 或同目录封面图片）

    // 缩放
    bool hotGrip = false;
    bool resizing = false;
    int rzStartW = 0, rzStartH = 0;
    POINT rzStartCursor = {0, 0};

    // 系统拖动（HTCAPTION 自带的移动循环）：记录按下时窗口矩形，松手时若只挪了几像素
    // （点击时的手抖 / 远程鼠标漂移）就还原原位——点一下小组件不应让它“跳一下”
    bool mvActive = false;
    RECT mvStart = {0, 0, 0, 0};

    // 自管拖动（HasLevels 小组件整卡都是 HTCLIENT）：拖超阈值算移动，没拖算点击→切换级别
    bool dragPending = false;
    bool dragMoved = false;
    bool dragSnapped = false;       // 拖动中已吸附到网格/其它小组件/格子对齐线，松手保持对齐不再二次跳位
    POINT dragStartCursor = {0, 0};
    POINT dragStartPos = {0, 0};

    // 桌面整理格子吸附：attachSide 0=格子右侧 1=左侧 2=下方 3=上方；attachOff 为沿边偏移
    int attachFence = -1;
    int attachSide = -1;
    int attachOff = 0;
    std::wstring attachFenceName;
};

void SaveIni();
void SaveTodoData(St& s);
void LoadTodoData(St& s);
void SaveCountdown(St& s);
void LoadCountdown(St& s);
void LevelDims(int id, int lv, int& w, int& h);
void ApplyWindowRegion(HWND h, int w, int h2);
void SyncNoteEdit(St& s);

St g_w[kWidgetCount];
std::vector<St*> g_notes;       // 多个便签，St 指针保持稳定
bool g_panelHidden = false;     // 全屏面板（Launchpad/壁纸选择器）打开期间：小组件整体隐藏，看门狗不得再拉起
int g_nextNoteSeq = 1;          // 下一个便签编号
int g_mode = 0;                 // 0 = Windows 桌面配置，1 = macOS 桌面配置（两套小组件互不干扰）
int g_opacity = 100;            // 桌面小组件整体不透明度（0~100，100 = 完全不透明，0 = 完全透明）
std::wstring g_ini;
std::wstring g_cfgDir;
std::function<void(std::vector<FenceSnapRect>&)> g_fenceProvider;
HINSTANCE g_inst = nullptr;
ULONG_PTR g_gdiToken = 0;
bool g_gdi = false;
HBRUSH g_noteBrush = nullptr;
HFONT g_noteFont = nullptr;
bool g_noteLoading = false;

const wchar_t* kCalcKeys[20] = {
    L"()", L"⌫", L"C", L"=",
    L"7", L"8", L"9", L"÷",
    L"4", L"5", L"6", L"×",
    L"1", L"2", L"3", L"−",
    L"0", L".", L"%", L"+",
};

// 支持「小/中/大/展开」四级视图的小组件（截图保持原样；网址导航的「展开」= 弹出网址导航面板）
inline bool HasLevels(int id) { return id == kWeather || id == kCalendar || id == kCalculator || id == kNote || id == kCountdown || id == kNav || id == kTranslate || id == kChecklist || id == kStatus || id == kAnni || id == kFestival || id == kStock || id == kForex || id == kHabit || id == kMuyu || id == kBook || id == kPomo || id == kMusic; }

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

void FillRectF(Graphics& g, Brush* b, float x, float y, float w, float h) {
    g.FillRectangle(b, x, y, w, h);
}

void StrokeRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c, float width = 1.0f) {
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    Pen pen(c, width);
    g.DrawPath(&pen, &p);
}

// 渐变填充 + 可选描边（深色卡片 / 彩色胶囊常用）
void FillBox(Graphics& g, float x, float y, float w, float h, float r, const Color& top, const Color& bot, const Color& border) {
    FillRoundGrad(g, x, y, w, h, r, top, bot);
    if (border.GetA() > 0) StrokeRound(g, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, r, border);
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
    // 底色/反光用「抗锯齿填充圆角路径」来画，不用非抗锯齿的 SetClip（会在圆角切出锯齿）。
    // 窗口四角最终再由 ApplyRoundedAlphaMask 按覆盖率做抗锯齿收边，圆角外 alpha 精确为 0。
    GraphicsPath clip;
    RoundPath(clip, 0.0f, 0.0f, (float)w, (float)h, rad);
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w, (float)h),
                           Color(255, top.GetR(), top.GetG(), top.GetB()),
                           Color(255, bot.GetR(), bot.GetG(), bot.GetB()));
    g.FillPath(&lg, &clip);
    // 仅在完全遮挡桌面的实底上叠加玻璃高光；整体通透度统一由窗口级透明度滑杆控制
    LinearGradientBrush sheen(PointF(0, 0), PointF((float)w, (float)h),
                              Color(36, 255, 255, 255), Color(4, 255, 255, 255));
    g.FillPath(&sheen, &clip);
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
            // 圆角由逐像素 alpha 自己画（18px 大圆角），不让 DWM 再按系统 8px 圆角裁一刀，否则圆角四周会露杂边
            DWORD pref = 1; // DWMWCP_DONOTROUND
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
    // 柔和光晕 + 圆头短射线 + 径向渐变暖阳 + 高光，胖乎乎更可爱
    DrawGlow(g, cx, cy, r * 2.45f, Color(125, 255, 204, 86));
    Pen ray(Color(255, 255, 196, 64), max(2.2f, r * 0.16f));
    ray.SetStartCap(LineCapRound);
    ray.SetEndCap(LineCapRound);
    for (int i = 0; i < 8; ++i) {
        const float a = (float)i * kPi / 4.0f + kPi / 8.0f * 0.0f;
        const float r0 = r * (i % 2 == 0 ? 1.36f : 1.40f);
        const float r1 = r * (i % 2 == 0 ? 1.78f : 1.64f);
        g.DrawLine(&ray, cx + cosf(a) * r0, cy + sinf(a) * r0,
                   cx + cosf(a) * r1, cy + sinf(a) * r1);
    }
    GraphicsPath disc;
    disc.AddEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
    PathGradientBrush pb(&disc);
    pb.SetCenterPoint(PointF(cx - r * 0.22f, cy - r * 0.24f));
    pb.SetCenterColor(Color(255, 255, 240, 150));
    Color surround(255, 255, 166, 52);
    int cnt = 1;
    pb.SetSurroundColors(&surround, &cnt);
    g.FillPath(&pb, &disc);
    SolidBrush hl(Color(135, 255, 255, 238));
    g.FillEllipse(&hl, cx - r * 0.60f, cy - r * 0.62f, r * 0.62f, r * 0.44f);
    SolidBrush hl2(Color(95, 255, 255, 255));
    g.FillEllipse(&hl2, cx - r * 0.30f, cy - r * 0.70f, r * 0.22f, r * 0.20f);
}

void DrawCloud(Graphics& g, float cx, float cy, float w, float h, const Color& top, const Color& bot) {
    // 一整条贝塞尔云朵轮廓：蓬松圆顶 + 平底，带柔光、描边、底部淡蓝阴影与顶部高光
    DrawGlow(g, cx, cy + h * 0.02f, w * 0.88f, Color(88, 92, 138, 214));
    GraphicsPath p;
    p.AddBezier(cx - w * 0.46f, cy + h * 0.23f,
                cx - w * 0.64f, cy + h * 0.20f, cx - w * 0.64f, cy - h * 0.16f,
                cx - w * 0.38f, cy - h * 0.12f);
    p.AddBezier(cx - w * 0.38f, cy - h * 0.12f,
                cx - w * 0.40f, cy - h * 0.50f, cx - w * 0.04f, cy - h * 0.54f,
                cx + w * 0.09f, cy - h * 0.30f);
    p.AddBezier(cx + w * 0.09f, cy - h * 0.30f,
                cx + w * 0.19f, cy - h * 0.60f, cx + w * 0.50f, cy - h * 0.48f,
                cx + w * 0.43f, cy - h * 0.12f);
    p.AddBezier(cx + w * 0.43f, cy - h * 0.12f,
                cx + w * 0.64f, cy - h * 0.14f, cx + w * 0.64f, cy + h * 0.20f,
                cx + w * 0.45f, cy + h * 0.23f);
    p.CloseFigure();
    {
        LinearGradientBrush br(PointF(cx, cy - h * 0.52f), PointF(cx, cy + h * 0.26f), top, bot);
        g.FillPath(&br, &p);
    }
    {
        GraphicsState cs = g.Save();
        g.SetClip(&p);
        LinearGradientBrush shade(PointF(cx, cy - h * 0.06f), PointF(cx, cy + h * 0.28f),
                                  Color(0, 120, 160, 230), Color(72, 96, 148, 224));
        g.FillRectangle(&shade, cx - w * 0.7f, cy - h * 0.08f, w * 1.4f, h * 0.7f);
        SolidBrush hl(Color(135, 255, 255, 255));
        g.FillEllipse(&hl, cx - w * 0.28f, cy - h * 0.40f, w * 0.30f, h * 0.18f);
        g.Restore(cs);
    }
    Pen edge(Color(92, 126, 170, 230), max(1.0f, h * 0.035f));
    edge.SetLineJoin(LineJoinRound);
    g.DrawPath(&edge, &p);
}

void DrawWeatherGlyph(Graphics& g, float cx, float cy, float sz, int code, bool night);

void DrawWeatherIcon(Graphics& g, float cx, float cy, float sz, int code) {
    DrawWeatherGlyph(g, cx, cy, sz, code, false);
}

// ---------------------------------------------------------------- 天气
std::wstring WeatherDesc(int code) {
    switch (code) {
    case 0: return Tr(L"晴", L"Clear");
    case 1: return Tr(L"少云", L"Partly Cloudy");
    case 2: return Tr(L"多云", L"Cloudy");
    case 3: return Tr(L"阴", L"Overcast");
    case 45: case 48: return Tr(L"雾", L"Fog");
    case 51: case 53: case 55: return Tr(L"毛毛雨", L"Drizzle");
    case 56: case 57: return Tr(L"冻毛毛雨", L"Freezing Drizzle");
    case 61: return Tr(L"小雨", L"Light Rain");
    case 63: return Tr(L"中雨", L"Rain");
    case 65: return Tr(L"大雨", L"Heavy Rain");
    case 66: case 67: return Tr(L"冻雨", L"Freezing Rain");
    case 71: return Tr(L"小雪", L"Light Snow");
    case 73: return Tr(L"中雪", L"Snow");
    case 75: return Tr(L"大雪", L"Heavy Snow");
    case 77: return Tr(L"米雪", L"Snow Grains");
    case 80: return Tr(L"阵雨", L"Showers");
    case 81: return Tr(L"强阵雨", L"Heavy Showers");
    case 82: return Tr(L"暴雨", L"Rainstorm");
    case 85: case 86: return Tr(L"阵雪", L"Snow Showers");
    case 95: return Tr(L"雷阵雨", L"Thunderstorm");
    case 96: case 99: return Tr(L"雷暴冰雹", L"Thunderstorm & Hail");
    default: return Tr(L"多云", L"Cloudy");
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

std::wstring Utf8ToWide(const std::string& u);   // 定义在后面

bool JsonNumArray(const std::string& s, size_t from, const char* key, std::vector<double>& out) {
    out.clear();
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    if (p >= s.size() || s[p] != '[') return false;
    ++p;
    while (p < s.size()) {
        while (p < s.size() && (s[p] == ' ' || s[p] == ',' || s[p] == '\t' || s[p] == '\n' || s[p] == '\r')) ++p;
        if (p >= s.size() || s[p] == ']') break;
        const char* st = s.c_str() + p;
        char* end = nullptr;
        const double v = strtod(st, &end);
        if (end == st) break;
        out.push_back(v);
        p = (size_t)(end - s.c_str());
    }
    return !out.empty();
}

bool JsonStrArray(const std::string& s, size_t from, const char* key, std::vector<std::wstring>& out) {
    out.clear();
    size_t p = 0;
    if (!JsonKeyPos(s, from, key, p)) return false;
    if (p >= s.size() || s[p] != '[') return false;
    ++p;
    while (p < s.size()) {
        while (p < s.size() && s[p] != '"' && s[p] != ']') ++p;
        if (p >= s.size() || s[p] == ']') break;
        ++p;
        const size_t e = s.find('"', p);
        if (e == std::string::npos) break;
        out.push_back(Utf8ToWide(s.substr(p, e - p)));
        p = e + 1;
    }
    return !out.empty();
}

int IsoHour(const std::wstring& iso) {
    // "2026-12-27T00:15" → 0
    if (iso.size() >= 13 && iso[10] == L'T') {
        const int h = _wtoi(iso.substr(11, 2).c_str());
        if (h >= 0 && h < 24) return h;
    }
    return -1;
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
            wd->err = Tr(L"找不到城市「", L"City not found: \"") + mcity + Tr(L"」，点击右上角重试或重新选择", L"\". Tap retry at top-right or choose another city.");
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
    wchar_t url[900];
    swprintf(url, 900,
             L"https://api.open-meteo.com/v1/forecast?latitude=%.4f&longitude=%.4f"
             L"&current=temperature_2m,relative_humidity_2m,weather_code,apparent_temperature,wind_speed_10m,wind_direction_10m,pressure_msl,is_day"
             L"&hourly=temperature_2m,weather_code&daily=weather_code,temperature_2m_max,temperature_2m_min,sunrise,sunset"
             L"&timezone=auto&forecast_days=7&wind_speed_unit=kmh",
             lat, lon);
    std::string wx;
    if (HttpGet(url, wx)) {
        size_t from = 0, p = 0, curPos = 0;
        if (JsonKeyPos(wx, 0, "current", curPos)) from = curPos;
        double t = 0, h = 0, code = 0, wind = 0, feels = 0, wdir = 0, pres = 0, isday = 1;
        if (JsonNum(wx, from, "temperature_2m", t)) {
            wd->ok = true;
            wd->city = city;
            wd->temp = t;
            if (JsonNum(wx, from, "relative_humidity_2m", h)) wd->hum = (int)(h + 0.5);
            if (JsonNum(wx, from, "weather_code", code)) wd->code = (int)(code + 0.5);
            if (JsonNum(wx, from, "wind_speed_10m", wind)) wd->wind = wind;
            if (JsonNum(wx, from, "wind_direction_10m", wdir)) wd->windDir = (int)(wdir + 0.5);
            if (JsonNum(wx, from, "pressure_msl", pres)) wd->pressure = (int)(pres + 0.5);
            if (JsonNum(wx, from, "is_day", isday)) wd->isDay = (isday > 0.5);
            if (JsonNum(wx, from, "apparent_temperature", feels)) { wd->feels = feels; wd->hasFeels = true; }
        }
        std::wstring curIso;
        int curHour = -1;
        if (JsonStr(wx, from, "time", curIso)) curHour = IsoHour(curIso);
        size_t dp = 0;
        if (wd->ok && JsonKeyPos(wx, 0, "daily", dp)) {
            std::vector<double> mx, mn, dc;
            JsonNumArray(wx, dp, "temperature_2m_max", mx);
            JsonNumArray(wx, dp, "temperature_2m_min", mn);
            JsonNumArray(wx, dp, "weather_code", dc);
            std::vector<std::wstring> dates;
            JsonStrArray(wx, dp, "time", dates);
            if (!mx.empty() && !mn.empty()) { wd->tmax = mx[0]; wd->tmin = mn[0]; wd->hasRange = true; }
            for (size_t i = 0; i < dates.size() && i < 7; ++i) {
                const std::wstring& ds = dates[i];
                if (ds.size() < 10) continue;
                DayW dw;
                const int y = _wtoi(ds.substr(0, 4).c_str());
                dw.month = _wtoi(ds.substr(5, 2).c_str());
                dw.day = _wtoi(ds.substr(8, 2).c_str());
                dw.wd = lunar::WeekdayMon(y, dw.month, dw.day);
                dw.tmax = i < mx.size() ? mx[i] : 0.0;
                dw.tmin = i < mn.size() ? mn[i] : 0.0;
                dw.code = i < dc.size() ? (int)(dc[i] + 0.5) : 0;
                wd->days.push_back(dw);
            }
        }
        // 未来 24 小时
        size_t hp = 0;
        if (wd->ok && JsonKeyPos(wx, 0, "hourly", hp)) {
            std::vector<double> ht, hc;
            std::vector<std::wstring> htimes;
            JsonNumArray(wx, hp, "temperature_2m", ht);
            JsonNumArray(wx, hp, "weather_code", hc);
            JsonStrArray(wx, hp, "time", htimes);
            int startHour = 0;
            if (!htimes.empty()) {
                const int h0 = IsoHour(htimes[0]);
                if (h0 >= 0) startHour = h0;
            }
            const int nowH = (curHour >= 0) ? curHour : 0;
            size_t idx = (size_t)((nowH - startHour + 24) % 24);
            for (size_t i = 0; i < 24 && idx + i < ht.size(); ++i) {
                HourW hw;
                hw.hour = (nowH + (int)i) % 24;
                hw.temp = ht[idx + i];
                hw.code = (idx + i < hc.size()) ? (int)(hc[idx + i] + 0.5) : 0;
                wd->hours.push_back(hw);
            }
        }
    }
    if (!PostMessageW(hwnd, kMsgWeatherDone, 0, (LPARAM)wd)) delete wd;
    return 0;
}

void FetchWeather(St& s) {
    if (s.wFetching || !s.hwnd) return;
    const bool hadData = s.wHave || s.wd.ok;
    s.wFetching = true;
    s.wLastTry = GetTickCount();
    // 已有天气数据时的后台刷新保持完全静默：不切占位文案、不启动旋转动画、不重绘，
    // 等新数据回来且确实有变化才更新画面，避免每次刷新卡片闪一下/跳一下。
    if (!hadData) {
        s.wErr.clear();
        SetTimer(s.hwnd, kTimerSpin, 32, nullptr);
    }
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
        s.wErr = Tr(L"网络线程创建失败", L"Could not start network thread");
        KillTimer(s.hwnd, kTimerSpin);
    }
    if (!hadData) InvalidateRect(s.hwnd, nullptr, FALSE);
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

void PaintWeatherOld(Graphics& g, St& s, int w, int h) {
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
        TextIn(g, s.wManual ? Tr(L"手动选择城市 · 点击城市名可修改", L"Manual city · click city to change") : Tr(L"自动定位 · 点击城市名可手动选择", L"Auto located · click city to select"),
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
        if (UiIsEN()) swprintf(fb, 48, L"Feels %.0f°", s.wd.feels); else swprintf(fb, 48, L"体感 %.0f°", s.wd.feels);
        TextIn(g, L"  ·  " + std::wstring(fb), RectF(20.0f + cw - 6.0f, 118, 160, 22), 13.0f,
               Color(215, 72, 88, 122), 0, 0, 0);
    }

    // 天气图标
    DrawWeatherGlyph(g, (float)w - 64.0f, 84.0f, 72.0f, s.wd.code, !s.wd.isDay);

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

// ================================================================ 天气（小 / 中 / 大 / 展开）
void DrawPanelBase(Graphics& g, int w, int h, const Color& top, const Color& bot, const Color& accent, float rad,
                   BYTE aTop = 244, BYTE aBot = 236) {
    // 与 DrawCardBase 一致：圆角底用抗锯齿 FillPath，窗口四角最终由 ApplyRoundedAlphaMask 收边，
    // 避免非抗锯齿 SetClip 造成锯齿，同时保证圆角外没有直角底色残留
    GraphicsPath clip;
    RoundPath(clip, 0.0f, 0.0f, (float)w, (float)h, rad);
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w, (float)h),
                           Color(255, top.GetR(), top.GetG(), top.GetB()),
                           Color(255, bot.GetR(), bot.GetG(), bot.GetB()));
    g.FillPath(&lg, &clip);
    LinearGradientBrush sheen(PointF(0, 0), PointF((float)w, (float)h),
                              Color(36, 255, 255, 255), Color(4, 255, 255, 255));
    g.FillPath(&sheen, &clip);
    DrawGlow(g, (float)w - 20.0f, -16.0f, (float)w * 0.55f, Color(30, accent.GetR(), accent.GetG(), accent.GetB()));
    DrawGlow(g, -16.0f, (float)h + 14.0f, (float)w * 0.45f, Color(20, accent.GetR(), accent.GetG(), accent.GetB()));
    GraphicsPath path;
    RoundPath(path, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, rad);
    Pen pen(Color(92, 48, 62, 96), 1.0f);
    g.DrawPath(&pen, &path);
    GraphicsPath inner;
    RoundPath(inner, 1.5f, 1.5f, (float)w - 3.0f, (float)h - 3.0f, max(1.0f, rad - 1.0f));
    Pen pen2(Color(190, 255, 255, 255), 1.0f);
    g.DrawPath(&pen2, &inner);
}

void DrawMoonIcon(Graphics& g, float cx, float cy, float r) {
    DrawGlow(g, cx, cy, r * 2.1f, Color(70, 96, 170, 255));
    GraphicsPath p;
    p.AddEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
    p.AddEllipse(cx - r * 0.42f, cy - r * 1.18f, r * 1.92f, r * 1.92f);
    p.SetFillMode(FillModeAlternate);
    LinearGradientBrush br(PointF(cx - r, cy - r), PointF(cx + r, cy + r),
                           Color(255, 152, 214, 255), Color(255, 50, 140, 248));
    g.FillPath(&br, &p);
}

void DrawWeatherGlyph(Graphics& g, float cx, float cy, float sz, int code, bool night) {
    const Color cTop(255, 245, 251, 255);
    const Color cBot(255, 150, 194, 250);
    const bool partly = (code == 2);
    const bool overcast = (code == 3);
    const bool fog = (code == 45 || code == 48);
    const bool snow = (code == 71 || code == 73 || code == 75 || code == 77 || code == 85 || code == 86);
    const bool thunder = (code >= 95);
    const bool rain = ((code >= 51 && code <= 67) || (code >= 80 && code <= 82));
    if (code == 0) {
        if (night) DrawMoonIcon(g, cx, cy, sz * 0.42f);
        else DrawSun(g, cx, cy, sz * 0.30f);
        return;
    }
    if (code == 1 || code == 2) {
        if (night) DrawMoonIcon(g, cx + sz * 0.17f, cy - sz * 0.16f, sz * 0.26f);
        else DrawSun(g, cx + sz * 0.21f, cy - sz * 0.19f, sz * 0.21f);
        DrawCloud(g, cx - sz * 0.10f, cy + sz * 0.08f, sz * 0.68f, sz * 0.48f, cTop, cBot);
        return;
    }
    float ccy = cy - sz * 0.04f;
    if (overcast) {
        DrawCloud(g, cx + sz * 0.12f, cy - sz * 0.15f, sz * 0.58f, sz * 0.42f,
                  Color(252, 253, 255, 255), Color(178, 202, 240, 250));
        DrawCloud(g, cx - sz * 0.04f, ccy + sz * 0.05f, sz * 0.74f, sz * 0.50f, cTop, cBot);
    } else {
        DrawCloud(g, cx, ccy, sz * 0.76f, sz * 0.52f, cTop, cBot);
    }
    if (rain) {
        // 蓝色小水滴（斜向圆头泪滴 + 高光）
        const float rw = max(1.5f, sz * 0.050f), rh = max(2.8f, sz * 0.105f);
        for (int i = -1; i <= 1; ++i) {
            const float dx = cx + i * sz * 0.19f;
            const float dy = cy + sz * 0.30f + (i == 0 ? sz * 0.025f : 0.0f);
            GraphicsState rs = g.Save();
            g.TranslateTransform(dx, dy);
            g.RotateTransform(16.0f);
            GraphicsPath d;
            d.AddBezier(PointF(0, -rh), PointF(rw * 1.25f, -rh * 0.15f), PointF(rw, rh * 0.72f), PointF(0, rh));
            d.AddBezier(PointF(0, rh), PointF(-rw, rh * 0.72f), PointF(-rw * 1.25f, -rh * 0.15f), PointF(0, -rh));
            d.CloseFigure();
            LinearGradientBrush rb(PointF(0, -rh), PointF(0, rh), Color(255, 126, 202, 255), Color(255, 36, 118, 238));
            g.FillPath(&rb, &d);
            SolidBrush hl(Color(190, 255, 255, 255));
            g.FillEllipse(&hl, -rw * 0.55f, -rh * 0.38f, rw * 0.62f, rh * 0.34f);
            g.Restore(rs);
        }
    }
    if (snow) {
        // 小雪花（三轴六瓣）
        const float fr = max(2.4f, sz * 0.070f);
        Pen sp(Color(245, 238, 248, 255), max(1.2f, sz * 0.040f));
        sp.SetStartCap(LineCapRound);
        sp.SetEndCap(LineCapRound);
        Pen spEdge(Color(120, 100, 160, 235), max(1.0f, sz * 0.018f));
        for (int i = -1; i <= 1; ++i) {
            const float dx = cx + i * sz * 0.19f;
            const float dy = cy + sz * 0.31f + (i == 0 ? sz * 0.03f : 0.0f);
            for (int k = 0; k < 3; ++k) {
                const float a = (float)k * kPi / 3.0f + 0.26f;
                const float ex = cosf(a) * fr, ey = sinf(a) * fr;
                g.DrawLine(&spEdge, dx - ex, dy - ey, dx + ex, dy + ey);
                g.DrawLine(&sp, dx - ex, dy - ey, dx + ex, dy + ey);
            }
        }
    }
    if (fog) {
        Pen fp(Color(170, 96, 122, 176), max(1.6f, sz * 0.065f));
        fp.SetStartCap(LineCapRound);
        fp.SetEndCap(LineCapRound);
        for (int i = 0; i < 3; ++i) {
            const float y = cy + sz * 0.30f + i * sz * 0.10f;
            const float ins = (i == 1) ? sz * 0.10f : 0.0f;
            g.DrawBezier(&fp, PointF(cx - sz * 0.32f + ins, y),
                         PointF(cx - sz * 0.18f + ins, y - sz * 0.05f),
                         PointF(cx - sz * 0.04f + ins, y + sz * 0.05f),
                         PointF(cx + sz * 0.10f + ins, y));
            g.DrawBezier(&fp, PointF(cx + sz * 0.10f + ins, y),
                         PointF(cx + sz * 0.20f + ins, y - sz * 0.03f),
                         PointF(cx + sz * 0.26f + ins, y + sz * 0.03f),
                         PointF(cx + sz * 0.32f - ins, y));
        }
    }
    if (thunder) {
        DrawGlow(g, cx + sz * 0.03f, cy + sz * 0.36f, sz * 0.34f, Color(80, 255, 198, 70));
        PointF pts[6];
        const float px[6] = {0.11f, -0.10f, 0.02f, -0.06f, 0.15f, 0.03f};
        const float py[6] = {0.12f, 0.34f, 0.34f, 0.58f, 0.30f, 0.30f};
        for (int i = 0; i < 6; ++i) pts[i] = PointF(cx + px[i] * sz, cy + py[i] * sz);
        LinearGradientBrush bolt(PointF(cx, cy + sz * 0.10f), PointF(cx, cy + sz * 0.60f),
                                 Color(255, 255, 232, 104), Color(255, 255, 162, 26));
        g.FillPolygon(&bolt, pts, 6);
        Pen bp(Color(235, 214, 132, 20), max(1.0f, sz * 0.028f));
        bp.SetLineJoin(LineJoinRound);
        g.DrawPolygon(&bp, pts, 6);
    }
}

std::wstring TempNum(double t) {
    wchar_t b[32];
    swprintf(b, 32, L"%.0f", t);
    return b;
}

std::wstring WeatherRangeStr(const WeatherData& wd, const wchar_t* sep = L" ~ ") {
    std::wstring r = WeatherDesc(wd.code);
    if (wd.hasRange) {
        r += L" " + TempNum(wd.tmax) + L"°" + sep + TempNum(wd.tmin) + L"°";
    }
    return r;
}

int BeaufortKmh(double kmh);

// 两次抓取的「可见展示内容」是否完全一致（用于静默刷新：无变化就不重绘卡片）
bool WeatherSameDisplay(const WeatherData& a, const WeatherData& b) {
    if (a.city != b.city || TempNum(a.temp) != TempNum(b.temp) || a.hum != b.hum ||
        a.code != b.code || a.isDay != b.isDay || a.windDir != b.windDir || a.pressure != b.pressure ||
        (int)(a.wind + 0.5) != (int)(b.wind + 0.5) || BeaufortKmh(a.wind) != BeaufortKmh(b.wind) ||
        a.hasRange != b.hasRange || TempNum(a.tmax) != TempNum(b.tmax) || TempNum(a.tmin) != TempNum(b.tmin))
        return false;
    if (a.hours.size() != b.hours.size() || a.days.size() != b.days.size()) return false;
    for (size_t i = 0; i < a.hours.size(); ++i) {
        const HourW& x = a.hours[i];
        const HourW& y = b.hours[i];
        if (x.hour != y.hour || x.code != y.code || TempNum(x.temp) != TempNum(y.temp)) return false;
    }
    for (size_t i = 0; i < a.days.size(); ++i) {
        const DayW& x = a.days[i];
        const DayW& y = b.days[i];
        if (x.month != y.month || x.day != y.day || x.wd != y.wd || x.code != y.code ||
            TempNum(x.tmax) != TempNum(y.tmax) || TempNum(x.tmin) != TempNum(y.tmin))
            return false;
    }
    return true;
}

std::wstring WindDirName(int deg) {
    static const wchar_t* kN[8] = {L"北风", L"东北风", L"东风", L"东南风", L"南风", L"西南风", L"西风", L"西北风"};
    static const wchar_t* kE[8] = {L"N Wind", L"NE Wind", L"E Wind", L"SE Wind", L"S Wind", L"SW Wind", L"W Wind", L"NW Wind"};
    const int d = ((deg % 360) + 360) % 360;
    const int k = ((d + 22) / 45) % 8;
    return Tr(kN[k], kE[k]);
}

int BeaufortKmh(double kmh) {
    static const double kLim[12] = {1, 6, 12, 20, 29, 39, 50, 62, 75, 89, 103, 118};
    for (int i = 0; i < 12; ++i) if (kmh < kLim[i]) return i;
    return 12;
}

std::wstring WindLevelStr(const WeatherData& wd) {
    if (UiIsEN()) return L"F" + std::to_wstring(BeaufortKmh(wd.wind));
    return std::to_wstring(BeaufortKmh(wd.wind)) + L"级";
}

// 在 (x,y) 处画「数字 + 右上角度符号」，返回总宽度；fs 为数字字号
float DrawTempWithDeg(Graphics& g, const std::wstring& num, float x, float y, float fs, const Color& numCol, const Color& degCol) {
    float tw = 0.0f;
    {
        Font f(L"Microsoft YaHei UI", fs, FontStyleRegular, UnitPixel);
        StringFormat sf;
        sf.SetFormatFlags(StringFormatFlagsNoWrap);
        RectF in(0, 0, 4000, 1000), out;
        g.MeasureString(num.c_str(), (int)num.size(), &f, in, &sf, &out);
        tw = out.Width;
    }
    TextIn(g, num, RectF(x - 2.0f, y, 220, fs * 1.3f), fs, numCol, 0, 0, 0);
    const float dfs = fs * 0.46f;
    TextIn(g, L"°", RectF(x + tw - fs * 0.16f, y + fs * 0.04f, dfs * 1.6f, dfs * 1.4f), dfs, degCol, 0, 0, 0);
    return tw + dfs * 0.55f;
}

void PaintWeather(Graphics& g, St& s, int w, int h) {
    const int lv = s.sizeLevel;
    const bool has = s.wHave;
    const WeatherData& wd = s.wd;
    const Color ink(255, 22, 30, 50);
    const Color sub(255, 78, 88, 106);
    const Color dimc(255, 104, 114, 132);
    const Color accGlow(255, 96, 160, 250);
    std::wstring city = !wd.city.empty() ? wd.city : (s.wManual && !s.wCity.empty() ? s.wCity : L"当前位置");
    const std::wstring cond = has ? WeatherRangeStr(wd) : (s.wFetching ? L"正在获取天气…" : (s.wErr.empty() ? L"点击刷新天气" : s.wErr));

    if (lv == 3) {
        // ---------------- 展开详情
        DrawPanelBase(g, w, h, Color(255, 208, 231, 255), Color(255, 244, 249, 255), Color(255, 150, 196, 252), 18.0f, 246, 240);
        // 右上角关闭按钮（橙色圆底白 ×）
        {
            const float cx = (float)w - 26.0f, cy = 24.0f, r = 10.0f;
            const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
            LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                                  pr ? Color(255, 236, 120, 60) : (hot ? Color(255, 255, 158, 84) : Color(255, 255, 142, 62)),
                                  pr ? Color(255, 214, 86, 36) : Color(255, 248, 106, 34));
            g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
            Pen xp(Color(255, 255, 255, 255), 2.2f);
            xp.SetStartCap(LineCapRound);
            xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, cx - 3.8f, cy - 3.8f, cx + 3.8f, cy + 3.8f);
            g.DrawLine(&xp, cx + 3.8f, cy - 3.8f, cx - 3.8f, cy + 3.8f);
        }
        // 顶部时间
        {
            SYSTEMTIME lt;
            GetLocalTime(&lt);
            wchar_t tb[64];
            swprintf(tb, 64, L"%04d-%02d-%02d %02d:%02d:%02d", lt.wYear, lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, lt.wSecond);
            TextIn(g, tb, RectF(0, 14, (float)w, 24), 15.0f, Color(220, 88, 98, 114), 0, 1, 1);
        }
        if (!has) {
            TextIn(g, city, RectF(60, 150, 400, 40), 34.0f, ink, 1, 0, 0);
            TextIn(g, cond, RectF(60, 205, (float)w - 120, 30), 16.0f, sub, 0, 0, 0);
            TextIn(g, Tr(L"右键小组件可切换城市、刷新天气 · 点击右上角 × 收起", L"Right-click the widget to change city or refresh · Click × at top-right to collapse"), RectF(60, 245, (float)w - 120, 24), 13.0f, dimc, 0, 0, 0);
            return;
        }
        // 大号温度
        const std::wstring ts = TempNum(wd.temp);
        const float tw = DrawTempWithDeg(g, ts, 58.0f, 72.0f, 94.0f, ink, Color(255, 96, 108, 128));
        (void)tw;
        // 状况 + 图标 + 指标
        const float ix = 58.0f + max(140.0f, tw) + 30.0f;
        TextIn(g, WeatherRangeStr(wd), RectF(ix + 20.0f, 92.0f, 360.0f, 26.0f), 16.0f, ink, 0, 0, 0);
        DrawWeatherGlyph(g, ix + 20.0f + MeasureW(g, WeatherRangeStr(wd), 16.0f, 0) + 24.0f, 106.0f, 30.0f, wd.code, !wd.isDay);
        wchar_t mb[256];
        if (UiIsEN()) swprintf(mb, 256, L"Wind: %.0fkm/h      Humidity: %d%%      Pressure: %dhPa", wd.wind, wd.hum, wd.pressure);
        else swprintf(mb, 256, L"风速: %.0fkm/h      相对湿度: %d%%      大气压强: %dhPa", wd.wind, wd.hum, wd.pressure);
        const std::wstring mline = WindDirName(wd.windDir) + L": " + WindLevelStr(wd) + L"      " + mb;
        TextIn(g, mline, RectF(ix + 20.0f, 128.0f, 700.0f, 24.0f), 14.0f, Color(255, 98, 108, 126), 0, 0, 0);
        // 右上角仅静态显示当前城市（切换城市统一在右键菜单里，界面上不提供修改入口）
        TextIn(g, city, RectF(800.0f, 94.0f, 176.0f, 24.0f), 16.0f, ink, 0, 2, 0);
        // 24 小时预报
        TextIn(g, Tr(L"24小时预报", L"24-Hour Forecast"), RectF(58.0f, 218.0f, 300.0f, 24.0f), 16.0f, ink, 0, 0, 0);
        if (!wd.hours.empty()) {
            const float x0 = 52.0f, cw = ((float)w - 104.0f) / 24.0f;
            for (int i = 0; i < 24 && i < (int)wd.hours.size(); ++i) {
                const HourW& hw = wd.hours[i];
                const float cx = x0 + cw * ((float)i + 0.5f);
                const bool night = (hw.hour < 6 || hw.hour >= 19);
                DrawWeatherGlyph(g, cx, 282.0f, 26.0f, hw.code, night);
                const std::wstring tt = TempNum(hw.temp) + L"°";
                TextIn(g, tt, RectF(cx - cw * 0.5f, 312.0f, cw, 20.0f), 13.0f, Color(255, 88, 98, 116), 0, 1, 0);
                wchar_t hb[16];
                swprintf(hb, 16, L"%02d:00", hw.hour);
                TextIn(g, hb, RectF(cx - cw * 0.5f, 336.0f, cw, 20.0f), 12.5f, Color(235, 104, 114, 132), 0, 1, 0);
            }
        } else {
            TextIn(g, Tr(L"暂无逐小时数据", L"No hourly data"), RectF(58.0f, 276.0f, 400.0f, 22.0f), 14.0f, dimc, 0, 0, 0);
        }
        // 未来 7 天预报
        TextIn(g, Tr(L"未来7天预报", L"7-Day Forecast"), RectF(58.0f, 428.0f, 300.0f, 24.0f), 16.0f, ink, 0, 0, 0);
        if (!wd.days.empty()) {
            static const wchar_t* kWd[7] = {L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日"};
        static const wchar_t* kWdEn[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
            const float x0 = 58.0f, cw = ((float)w - 116.0f) / 7.0f;
            for (int i = 0; i < 7 && i < (int)wd.days.size(); ++i) {
                const DayW& dw = wd.days[i];
                const float cx = x0 + cw * ((float)i + 0.5f);
                DrawWeatherGlyph(g, cx, 494.0f, 34.0f, dw.code, false);
                const std::wstring rg = TempNum(dw.tmax) + L"° ~ " + TempNum(dw.tmin) + L"°";
                TextIn(g, rg, RectF(cx - cw * 0.5f, 520.0f, cw, 22.0f), 13.5f, Color(255, 86, 96, 114), 0, 1, 0);
                wchar_t db[48];
                swprintf(db, 48, L"%d月%d日 ", dw.month, dw.day);
                const std::wstring dline = UiIsEN() ? (std::to_wstring(dw.month) + L"/" + std::to_wstring(dw.day) + L" " + kWdEn[((dw.wd % 7) + 7) % 7]) : (std::wstring(db) + kWd[((dw.wd % 7) + 7) % 7]);
                TextIn(g, dline, RectF(cx - cw * 0.5f, 544.0f, cw, 22.0f), 12.5f, Color(235, 104, 114, 132), 0, 1, 0);
            }
        } else {
            TextIn(g, Tr(L"暂无未来天气预报", L"No forecast data"), RectF(58.0f, 488.0f, 400.0f, 22.0f), 14.0f, dimc, 0, 0, 0);
        }
        return;
    }

    // ---------------- 小 / 中 / 大 卡片
    const float rad = (lv == 0) ? 16.0f : 16.0f;
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 226, 238, 255), accGlow, rad);

    if (!has) {
        if (lv == 0) {
            TextIn(g, city, RectF(29, 23, 140, 22), 15.0f, ink, 1, 0, 0);
            TextIn(g, cond, RectF(29, 46, (float)w - 58.0f, 20.0f), 11.5f, sub, 0, 0, 0);
        } else if (lv == 1) {
            TextIn(g, city, RectF(16, 24, 140, 24), 16.0f, ink, 1, 0, 0);
            TextIn(g, cond, RectF(16, 70, (float)w - 32.0f, 44.0f), 13.0f, sub, 0, 0, 0);
        } else {
            TextIn(g, city, RectF(18, 24, 240, 30), 20.0f, ink, 1, 0, 0);
            TextIn(g, cond, RectF(18, 66, (float)w - 36.0f, 44.0f), 14.0f, sub, 0, 0, 0);
        }
        return;
    }

    if (lv == 0) {
        // 小：210×90 胶囊（内容在 180×60 设计尺寸基础上居中偏移 15,15）
        const std::wstring ts = TempNum(wd.temp);
        DrawTempWithDeg(g, ts, 28.0f, 21.0f, 32.0f, ink, Color(255, 96, 108, 128));
        // 温度槽按「-88°」预留固定宽度：刷新后温度从一位变两位（如 9°→10°、-9°→-10°）时，
        // 右侧的城市 / 天气文字和图标位置保持不动，卡片不再左右跳动。
        const float tempSlot = MeasureW(g, L"-88", 32.0f, 0) + 32.0f * 0.46f * 0.55f;
        const float x0 = 15.0f + max(66.0f, 13.0f + tempSlot + 8.0f);
        TextIn(g, city, RectF(x0, 22.0f, 94.0f, 22.0f), 15.0f, ink, 1, 0, 0);
        const float cw = MeasureW(g, city, 15.0f, 1);
        DrawWeatherGlyph(g, min((float)w - 14.0f, x0 + min(cw, 90.0f) + 12.0f), 33.5f, 18.0f, wd.code, !wd.isDay);
        TextIn(g, WeatherRangeStr(wd), RectF(x0, 44.0f, (float)w - x0 - 6.0f, 20.0f), 12.5f, Color(255, 62, 72, 92), 0, 0, 0);
        return;
    }

    if (lv == 1) {
        // 中：210×180 方形
        const std::wstring ts = TempNum(wd.temp);
        DrawTempWithDeg(g, ts, 14.0f, 18.0f, 56.0f, ink, Color(255, 96, 108, 128));
        DrawWeatherGlyph(g, (float)w - 56.0f, 42.0f, 42.0f, wd.code, !wd.isDay);
        // 城市 + 天气
        TextIn(g, city, RectF(14.0f, 84.0f, (float)w - 60.0f, 22.0f), 15.0f, ink, 1, 0, 0);
        TextIn(g, WeatherRangeStr(wd), RectF(14.0f, 107.0f, (float)w - 26.0f, 20.0f), 13.0f, Color(255, 62, 72, 92), 0, 0, 0);
        // 底部白色信息条（3 列）
        FillRound(g, 8.0f, 138.0f, (float)w - 16.0f, 36.0f, 12.0f, Color(150, 255, 255, 255));
        StrokeRound(g, 8.5f, 138.5f, (float)w - 17.0f, 35.0f, 12.0f, Color(52, 70, 90, 120));
        struct Info { std::wstring val; std::wstring label; };
        Info inf[3] = { {std::to_wstring(wd.hum) + L"%", L"湿度"}, {WindLevelStr(wd), WindDirName(wd.windDir)},
                        {std::to_wstring(wd.pressure), L"百帕"} };
        for (int i = 0; i < 3; ++i) {
            const float cx = 8.0f + ((float)w - 16.0f) * ((float)i + 0.5f) / 3.0f;
            TextIn(g, inf[i].val, RectF(cx - 30.0f, 139.0f, 60.0f, 18.0f), 12.5f, Color(255, 34, 42, 62), 0, 1, 1);
            TextIn(g, inf[i].label, RectF(cx - 30.0f, 156.0f, 60.0f, 16.0f), 11.5f, Color(230, 106, 116, 134), 0, 1, 1);
        }
        return;
    }

    // 大：420×180 横版
    {
        // 左侧白色面板
        GraphicsPath clipP;
        RoundPath(clipP, 0, 0, (float)w, (float)h, rad);
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(&clipP);
        SolidBrush lb(Color(120, 255, 255, 255));
        FillRectF(g, &lb, 0, 0, 150.0f, (float)h);
        g.SetClip(&oldRgn);
        Pen vsep(Color(46, 70, 88, 118), 1.0f);
        g.DrawLine(&vsep, 150.5f, 14.0f, 150.5f, (float)h - 14.0f);

        const std::wstring ts = TempNum(wd.temp);
        DrawTempWithDeg(g, ts, 16.0f, 10.0f, 56.0f, ink, Color(255, 96, 108, 128));
        TextIn(g, city, RectF(16.0f, 108.0f, 110.0f, 22.0f), 15.0f, ink, 1, 0, 0);
        const float cw = MeasureW(g, city, 15.0f, 1);
        DrawWeatherGlyph(g, min(138.0f, 16.0f + min(cw, 96.0f) + 13.0f), 118.5f, 18.0f, wd.code, !wd.isDay);
        TextIn(g, WeatherRangeStr(wd), RectF(16.0f, 132.0f, 130.0f, 20.0f), 12.5f, Color(255, 62, 72, 92), 0, 0, 0);

        // 右上白色信息条（4 列）
        const float tx = 166.0f, ty = 8.0f, tw2 = (float)w - tx - 12.0f, th = 46.0f;
        FillRound(g, tx, ty, tw2, th, 11.0f, Color(128, 255, 255, 255));
        StrokeRound(g, tx + 0.5f, ty + 0.5f, tw2 - 1.0f, th - 1.0f, 11.0f, Color(52, 70, 90, 120));
        wchar_t wb[32];
        swprintf(wb, 32, L"%.0fkm/h", wd.wind);
        const std::wstring vals[4] = { std::to_wstring(wd.hum) + L"%", WindLevelStr(wd), wb, std::to_wstring(wd.pressure) };
        const wchar_t* labs[4] = { L"湿度", nullptr, L"风速", L"百帕" };
        const std::wstring wl = WindDirName(wd.windDir);
        for (int i = 0; i < 4; ++i) {
            const float cx = tx + tw2 * ((float)i + 0.5f) / 4.0f;
            TextIn(g, vals[i], RectF(cx - 30.0f, ty + 4.0f, 60.0f, 20.0f), 13.0f, Color(255, 34, 42, 62), 0, 1, 1);
            TextIn(g, labs[i] ? labs[i] : wl.c_str(), RectF(cx - 30.0f, ty + 24.0f, 60.0f, 18.0f), 11.5f, Color(232, 100, 110, 128), 0, 1, 1);
        }
        // 右下 5 天预报
        static const wchar_t* kWd[7] = {L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日"};
        static const wchar_t* kWdEn[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
        const float fx0 = 158.0f, fcw = ((float)w - fx0 - 8.0f) / 5.0f;
        if (!wd.days.empty()) {
            for (int i = 0; i < 5 && i < (int)wd.days.size(); ++i) {
                const DayW& dw = wd.days[i];
                const float cx = fx0 + fcw * ((float)i + 0.5f);
                DrawWeatherGlyph(g, cx, 112.0f, 28.0f, dw.code, false);
                wchar_t db[16];
                swprintf(db, 16, L"%d日", dw.day);
                TextIn(g, db, RectF(cx - fcw * 0.5f, 128.0f, fcw, 18.0f), 12.5f, Color(255, 40, 48, 68), 0, 1, 0);
                TextIn(g, UiIsEN() ? kWdEn[dw.wd % 7] : kWd[dw.wd % 7], RectF(cx - fcw * 0.5f, 148.0f, fcw, 18.0f), 12.0f, Color(235, 106, 116, 134), 0, 1, 0);
            }
        }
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
    s.calSelY = lt.wYear;
    s.calSelM = lt.wMonth;
    s.calSelD = lt.wDay;
    s.userNavigated = false;
    s.lastToday = lt.wYear * 10000 + lt.wMonth * 100 + lt.wDay;
}

void PaintCalendarOld(Graphics& g, St& s, int w, int h) {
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
        TextIn(g, Tr(L"今天", L"Today"), RectF(x, y - 1.0f, bw, bh), 12.5f, Color(255, 34, 40, 66), 0, 1, 1);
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
        static const wchar_t* kWdEn[7] = {L"M", L"T", L"W", L"T", L"F", L"S", L"S"};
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

// ================================================================ 日历（小 / 中 / 大 / 全年展开）
const Color kCalRed(255, 244, 78, 66);
const Color kCalInk(255, 38, 42, 50);
const Color kCalGray(255, 138, 140, 148);

std::wstring WeekdayCN(int wdMon, bool shortForm) {
    static const wchar_t* kLong[7] = {L"星期一", L"星期二", L"星期三", L"星期四", L"星期五", L"星期六", L"星期天"};
    static const wchar_t* kShort[7] = {L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日"};
    static const wchar_t* kE[7] = {L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday", L"Sunday"};
    static const wchar_t* kES[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
    if (UiIsEN()) return shortForm ? kES[wdMon % 7] : kE[wdMon % 7];
    return shortForm ? kShort[wdMon % 7] : kLong[wdMon % 7];
}

std::wstring CalendarSubText(int y, int m, int d) {
    if (UiIsEN()) return L"";
    if (const wchar_t* t = lunar::SolarTerm(y, m, d)) return t;
    const lunar::Date ld = lunar::FromSolar(y, m, d);
    std::wstring f = lunar::Festival(y, m, d, ld);
    if (!f.empty()) return f;
    if (!ld.valid) return L"";
    return lunar::MonthDay(ld.month, ld.day);
}

void MonthCellDate(int y, int m, int idx, int& oy, int& om, int& od) {
    const long long base = lunar::DaysFromCivil(y, m, 1) - lunar::WeekdayMon(y, m, 1) + idx;
    lunar::CivilFromDays(base, oy, om, od);
}

// ---- 中文老黄历数据（按公历日期确定性推算，用于中文展开日历的左栏与节气/节日标注）
int DayGanZhiIdx(int y, int m, int d) {
    const long long base = lunar::DaysFromCivil(2000, 1, 1);   // 2000-01-01 为戊午日（index 54）
    long long v = (lunar::DaysFromCivil(y, m, d) - base + 54) % 60;
    if (v < 0) v += 60;
    return (int)v;
}
std::wstring DayGanZhiName(int y, int m, int d) {
    static const wchar_t* kStem[10] = { L"甲", L"乙", L"丙", L"丁", L"戊", L"己", L"庚", L"辛", L"壬", L"癸" };
    static const wchar_t* kBranch[12] = { L"子", L"丑", L"寅", L"卯", L"辰", L"巳", L"午", L"未", L"申", L"酉", L"戌", L"亥" };
    const int idx = DayGanZhiIdx(y, m, d);
    return std::wstring(kStem[idx % 10]) + kBranch[idx % 12];
}
std::wstring ZodiacName(int ly) {
    static const wchar_t* kZ[12] = { L"鼠", L"牛", L"虎", L"兔", L"龙", L"蛇", L"马", L"羊", L"猴", L"鸡", L"狗", L"猪" };
    int b = ((ly - 4) % 12 + 12) % 12;
    return kZ[b];
}
const wchar_t* AlmanacOfficerName(int officer) {
    static const wchar_t* kO[12] = { L"建日", L"除日", L"满日", L"平日", L"定日", L"执日",
                                     L"破日", L"危日", L"成日", L"收日", L"开日", L"闭日" };
    return kO[((officer % 12) + 12) % 12];
}
const wchar_t* AlmanacLuck(int officer) {
    static const wchar_t* kL[12] = { L"平", L"吉", L"吉", L"平", L"吉", L"平",
                                     L"凶", L"平", L"吉", L"平", L"吉", L"凶" };
    return kL[((officer % 12) + 12) % 12];
}
const wchar_t* AlmanacYi(int officer) {
    static const wchar_t* k[12] = { L"出行 · 求财", L"除服 · 疗病", L"祭祀 · 祈福", L"修造 · 涂泥",
                                    L"嫁娶 · 订盟", L"捕捉 · 纳畜", L"破屋 · 求医", L"祭祀 · 安床",
                                    L"开业 · 签约", L"纳财 · 收账", L"开业 · 出行", L"安葬 · 修坟" };
    return k[((officer % 12) + 12) % 12];
}
const wchar_t* AlmanacJi(int officer) {
    static const wchar_t* k[12] = { L"动土 · 安葬", L"求财 · 交割", L"动土 · 开门", L"出行 · 求财",
                                    L"诉讼 · 出行", L"搬家 · 开业", L"嫁娶 · 签约", L"登高 · 远行",
                                    L"诉讼 · 争吵", L"出行 · 安葬", L"安葬 · 动土", L"开业 · 出行" };
    return k[((officer % 12) + 12) % 12];
}
int AlmanacOfficer(int y, int m, int d, const lunar::Date& ld) {
    const int dayBranch = DayGanZhiIdx(y, m, d) % 12;
    const int monthBranch = ((ld.valid ? ld.month : 11) + 1) % 12;   // 正月建寅
    return (dayBranch - monthBranch + 12) % 12;
}
bool HasFestivalOrTerm(int y, int m, int d) {
    if (lunar::SolarTerm(y, m, d)) return true;
    const lunar::Date ld = lunar::FromSolar(y, m, d);
    return !lunar::Festival(y, m, d, ld).empty();
}
// 中文展开日历布局常量（绘制与点击命中共用）
const float kCalExpLeftX = 24.0f, kCalExpLeftY = 104.0f, kCalExpLeftW = 300.0f, kCalExpLeftH = 476.0f;
const float kCalExpGridX = 356.0f, kCalExpGridY = 134.0f, kCalExpColW = 90.0f, kCalExpRowH = 69.0f;

void PaintCalendarCN(Graphics& g, St& s, int w, int h) {
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    const int viewY = s.calY ? s.calY : lt.wYear;
    const int viewM = s.calM ? s.calM : lt.wMonth;
    int selY = s.calSelY ? s.calSelY : lt.wYear;
    int selM = s.calSelM ? s.calSelM : lt.wMonth;
    int selD = s.calSelD ? s.calSelD : lt.wDay;
    DrawPanelBase(g, w, h, Color(255, 250, 250, 252), Color(255, 242, 243, 246), Color(255, 214, 218, 228), 18.0f, 248, 244);

    // 顶部标题：小日历图标 + 「日历」
    {
        FillRound(g, 22.0f, 14.0f, 18.0f, 18.0f, 4.0f, Color(255, 56, 110, 238));
        FillRound(g, 22.0f, 14.0f, 18.0f, 6.0f, 3.0f, Color(255, 86, 138, 248));
        FillRound(g, 26.0f, 10.5f, 3.0f, 7.0f, 1.5f, Color(255, 44, 86, 210));
        FillRound(g, 33.0f, 10.5f, 3.0f, 7.0f, 1.5f, Color(255, 44, 86, 210));
        Pen dp(Color(255, 255, 255, 255), 1.4f);
        g.DrawLine(&dp, 26.5f, 22.0f, 35.5f, 22.0f);
        TextIn(g, Tr(L"日历", L"Calendar"), RectF(48.0f, 10.0f, 120.0f, 26.0f), 16.0f, kCalInk, 1, 0, 0);
        // 右上角关闭 ×
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        if (hot || pr) FillCircle(g, (float)w - 26.0f, 22.0f, 13.0f, pr ? Color(255, 226, 226, 232) : Color(255, 236, 236, 240));
        Pen xp(Color(255, 120, 124, 134), 1.8f);
        xp.SetStartCap(LineCapRound);
        xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, (float)w - 30.0f, 18.0f, (float)w - 22.0f, 26.0f);
        g.DrawLine(&xp, (float)w - 22.0f, 18.0f, (float)w - 30.0f, 26.0f);
    }

    // 左上：农历全称胶囊（关闭仅保留右上角 ×）
    {
        const lunar::Date sld = lunar::FromSolar(selY, selM, selD);
        FillRound(g, 24.0f, 61.0f, 274.0f, 30.0f, 15.0f, Color(255, 232, 240, 255));
        TextIn(g, sld.valid ? lunar::Full(sld) : L"", RectF(24.0f, 61.0f, 274.0f, 29.0f), 13.5f, Color(255, 34, 44, 72), 1, 1, 1);
    }

    // 右上：« ‹ 2026年12月 › » 今天
    {
        auto pillBtn = [&](float x, float y, float bw, float bh, int key, const wchar_t* txt) {
            const bool hot = s.hotKey == key, pr = s.pressKey == key;
            FillRound(g, x, y, bw, bh, 9.0f, pr ? Color(255, 226, 226, 232) : (hot ? Color(255, 238, 238, 242) : Color(255, 255, 255, 255)));
            StrokeRound(g, x + 0.5f, y + 0.5f, bw - 1.0f, bh - 1.0f, 9.0f, Color(255, 224, 226, 232));
            TextIn(g, txt, RectF(x, y - 1.0f, bw, bh), 18.0f, Color(255, 44, 48, 56), 0, 1, 1);
        };
        pillBtn(520.0f, 60.0f, 34.0f, 32.0f, 3, L"«");
        pillBtn(558.0f, 60.0f, 34.0f, 32.0f, 1, L"‹");
        pillBtn(750.0f, 60.0f, 34.0f, 32.0f, 2, L"›");
        pillBtn(788.0f, 60.0f, 34.0f, 32.0f, 4, L"»");
        {
            wchar_t mb[32];
            swprintf(mb, 32, L"%d年%d月", viewY, viewM);
            TextIn(g, mb, RectF(594.0f, 57.0f, 154.0f, 36.0f), 24.0f, Color(255, 226, 56, 58), 1, 1, 1);
        }
        const bool hot = s.hotKey == 5, pr = s.pressKey == 5;
        FillRound(g, 832.0f, 60.0f, 66.0f, 32.0f, 9.0f, pr ? Color(255, 226, 226, 232) : (hot ? Color(255, 238, 238, 242) : Color(255, 255, 255, 255)));
        StrokeRound(g, 832.5f, 60.5f, 65.0f, 31.0f, 9.0f, Color(255, 224, 226, 232));
        TextIn(g, Tr(L"今天", L"Today"), RectF(832.0f, 59.0f, 66.0f, 32.0f), 13.5f, Color(255, 44, 48, 56), 0, 1, 1);
    }

    // 星期表头
    {
        static const wchar_t* kSun[7] = { L"日", L"一", L"二", L"三", L"四", L"五", L"六" };
        static const wchar_t* kMon[7] = { L"一", L"二", L"三", L"四", L"五", L"六", L"日" };
        const wchar_t** wd = s.calWeekStart == 0 ? kSun : kMon;
        for (int c = 0; c < 7; ++c) {
            const float x = kCalExpGridX + kCalExpColW * (float)c;
            TextIn(g, wd[c], RectF(x + 2.0f, 104.0f, kCalExpColW - 4.0f, 24.0f), 13.5f, Color(255, 126, 130, 140), 0, 1, 1);
        }
    }

    // 右侧 6×7 月历网格
    {
        const int firstMon = lunar::WeekdayMon(viewY, viewM, 1);   // 0=周一 .. 6=周日
        const int firstCol = (s.calWeekStart == 0) ? ((firstMon + 1) % 7) : firstMon;
        const long long base = lunar::DaysFromCivil(viewY, viewM, 1) - firstCol;
        for (int idx = 0; idx < 42; ++idx) {
            int cyy = 0, cmm = 0, cdd = 0;
            lunar::CivilFromDays(base + idx, cyy, cmm, cdd);
            const int r = idx / 7, c = idx % 7;
            const float x = kCalExpGridX + kCalExpColW * (float)c + 2.5f;
            const float y = kCalExpGridY + kCalExpRowH * (float)r + 2.5f;
            const float cw = kCalExpColW - 5.0f, ch = kCalExpRowH - 5.0f;
            const bool inMonth = (cmm == viewM && cyy == viewY);
            const bool isToday = (cyy == lt.wYear && cmm == lt.wMonth && cdd == lt.wDay);
            const bool isSel = (cyy == selY && cmm == selM && cdd == selD);
            const int wdMon = lunar::WeekdayMon(cyy, cmm, cdd);
            const bool weekend = (wdMon == 5 || wdMon == 6);
            const lunar::Date ld = lunar::FromSolar(cyy, cmm, cdd);
            const bool holiday = lunar::IsHoliday(cyy, cmm, cdd, ld);
            const bool rest = (weekend || holiday);
            const bool hot = s.hotKey == 20 + idx;
            Color bg = inMonth ? (rest ? Color(255, 253, 243, 243) : Color(255, 253, 253, 255)) : Color(255, 248, 248, 250);
            Color bd(255, 221, 224, 230);
            if (isSel) { bg = Color(255, 237, 244, 255); bd = Color(255, 88, 148, 246); }
            else if (hot) bg = Color(255, 244, 246, 252);
            FillRound(g, x, y, cw, ch, 6.0f, bg);
            StrokeRound(g, x + 0.5f, y + 0.5f, cw - 1.0f, ch - 1.0f, 6.0f, bd, isSel ? 1.8f : 1.0f);
            Color numCol = inMonth ? (rest ? kCalRed : Color(255, 40, 44, 54)) : (holiday ? kCalRed : Color(255, 176, 178, 186));
            if (isSel) numCol = Color(255, 52, 112, 240);
            wchar_t db[8];
            swprintf(db, 8, L"%d", cdd);
            TextIn(g, db, RectF(x + 10.0f, y + 5.0f, cw - 34.0f, 24.0f), 18.5f, numCol, isSel ? 1 : 0, 0, 0);
            std::wstring sub = CalendarSubText(cyy, cmm, cdd);
            const bool ftr = HasFestivalOrTerm(cyy, cmm, cdd);
            Color subCol = ftr ? kCalRed : (inMonth ? Color(255, 132, 136, 146) : Color(255, 196, 198, 204));
            TextIn(g, sub, RectF(x + 10.0f, y + 31.0f, cw - 14.0f, 20.0f), 12.5f, subCol, 0, 0, 0);
            if ((inMonth && rest) || holiday) {
                const float bx = x + cw - 25.0f, by = y + 5.0f;
                FillRound(g, bx, by, 18.0f, 18.0f, 4.0f, kCalRed);
                TextIn(g, L"休", RectF(bx, by - 1.5f, 18.0f, 18.0f), 10.5f, Color(255, 255, 255, 255), 1, 1, 1);
            }
            if (isToday && !isSel) FillCircle(g, x + cw - 12.0f, y + ch - 12.0f, 3.2f, Color(255, 56, 110, 238));
        }
    }

    // 左侧详情卡
    {
        FillRound(g, kCalExpLeftX, kCalExpLeftY, kCalExpLeftW, kCalExpLeftH, 14.0f, Color(255, 255, 255, 255));
        StrokeRound(g, kCalExpLeftX + 0.5f, kCalExpLeftY + 0.5f, kCalExpLeftW - 1.0f, kCalExpLeftH - 1.0f, 14.0f, Color(255, 224, 226, 232));
        const int wdMon = lunar::WeekdayMon(selY, selM, selD);
        const bool isToday = (selY == lt.wYear && selM == lt.wMonth && selD == lt.wDay);
        wchar_t db[8];
        swprintf(db, 8, L"%d", selD);
        TextIn(g, db, RectF(40.0f, 112.0f, 200.0f, 112.0f), 88.0f, Color(255, 24, 30, 48), 1, 0, 0);
        const std::wstring wdstr = WeekdayCN(wdMon, false);
        const float wdw = MeasureW(g, wdstr, 21.0f, 1);
        TextIn(g, wdstr, RectF(40.0f, 228.0f, 120.0f, 30.0f), 21.0f, Color(255, 28, 34, 52), 1, 0, 0);
        if (isToday) {
            const float bx = 40.0f + wdw + 8.0f;
            FillRound(g, bx, 229.0f, 46.0f, 22.0f, 11.0f, kCalRed);
            TextIn(g, L"今天", RectF(bx, 228.0f, 46.0f, 22.0f), 11.5f, Color(255, 255, 255, 255), 1, 1, 1);
        }
        const lunar::Date ld = lunar::FromSolar(selY, selM, selD);
        const std::wstring lmd = ld.valid ? lunar::MonthDay(ld.month, ld.day, true) : L"";
        TextIn(g, lmd, RectF(40.0f, 266.0f, 250.0f, 24.0f), 16.5f, Color(255, 74, 78, 90), 0, 0, 0);
        if (ld.valid) {
            const std::wstring gz = lunar::GanZhi(ld.year) + L"年 · " + ZodiacName(ld.year) + L"年";
            TextIn(g, gz, RectF(40.0f, 297.0f, 250.0f, 22.0f), 13.5f, Color(255, 138, 142, 152), 0, 0, 0);
        }
        // 类型 / 建除
        const bool weekend = (wdMon == 5 || wdMon == 6);
        const std::wstring type = (weekend || lunar::IsHoliday(selY, selM, selD, ld)) ? L"休息日" : L"工作日";
        const int officer = AlmanacOfficer(selY, selM, selD, ld);
        auto labelPair = [&](float y, const wchar_t* label, const std::wstring& val, const std::wstring& tail) {
            TextIn(g, label, RectF(40.0f, y, 54.0f, 22.0f), 12.5f, Color(255, 140, 144, 154), 0, 0, 0);
            TextIn(g, val, RectF(96.0f, y, 180.0f, 22.0f), 13.5f, Color(255, 46, 50, 62), 0, 0, 0);
            if (!tail.empty()) TextIn(g, tail, RectF(96.0f + MeasureW(g, val, 13.5f, 0) + 8.0f, y, 60.0f, 22.0f), 12.0f, Color(255, 138, 142, 152), 0, 0, 0);
        };
        labelPair(340.0f, L"类型", type, L"");
        labelPair(374.0f, L"建除", AlmanacOfficerName(officer), AlmanacLuck(officer));
        // 虚线分隔
        {
            Pen dp(Color(255, 214, 216, 224), 1.0f);
            dp.SetDashStyle(DashStyleDot);
            g.DrawLine(&dp, 40.0f, 412.0f, 308.0f, 412.0f);
        }
        auto yiJi = [&](float y, const wchar_t* badge, const wchar_t* txt, bool good) {
            FillRound(g, 40.0f, y, 24.0f, 22.0f, 5.0f, good ? Color(255, 66, 186, 128) : Color(255, 240, 82, 72));
            TextIn(g, badge, RectF(40.0f, y - 1.5f, 24.0f, 22.0f), 12.5f, Color(255, 255, 255, 255), 1, 1, 1);
            TextIn(g, txt, RectF(74.0f, y - 1.0f, 230.0f, 24.0f), 13.5f, Color(255, 46, 50, 62), 0, 0, 0);
        };
        yiJi(432.0f, L"宜", AlmanacYi(officer), true);
        yiJi(478.0f, L"忌", AlmanacJi(officer), false);
    }

    // 底部图例 + 周日起始切换 + 今日节日
    {
        FillRound(g, kCalExpGridX, 592.0f, 12.0f, 12.0f, 3.0f, kCalRed);
        TextIn(g, L"休", RectF(kCalExpGridX + 18.0f, 588.0f, 24.0f, 20.0f), 12.5f, Color(255, 110, 114, 124), 0, 0, 0);
        FillRound(g, kCalExpGridX + 50.0f, 592.0f, 12.0f, 12.0f, 3.0f, Color(255, 72, 126, 232));
        TextIn(g, L"班", RectF(kCalExpGridX + 68.0f, 588.0f, 24.0f, 20.0f), 12.5f, Color(255, 110, 114, 124), 0, 0, 0);
        const bool whot = s.hotKey == 6, wpr = s.pressKey == 6;
        FillRound(g, kCalExpGridX + 104.0f, 582.0f, 116.0f, 30.0f, 15.0f, wpr ? Color(255, 224, 226, 232) : (whot ? Color(255, 236, 238, 244) : Color(255, 243, 244, 248)));
        TextIn(g, s.calWeekStart == 0 ? L"↻ 周日起始" : L"↻ 周一起始", RectF(kCalExpGridX + 104.0f, 581.0f, 116.0f, 30.0f), 12.0f, Color(255, 96, 100, 110), 0, 1, 1);
        // 右下角：选中/今日节日提示
        const std::wstring f = CalendarSubText(selY, selM, selD);
        std::wstring tail;
        const wchar_t* st = lunar::SolarTerm(selY, selM, selD);
        if (st) tail = st;
        else if (HasFestivalOrTerm(selY, selM, selD) && !f.empty()) tail = f;
        if (tail.empty()) tail = (selY == lt.wYear && selM == lt.wMonth && selD == lt.wDay) ? L"今日无节日" : L"当日无节日";
        TextIn(g, tail, RectF((float)w - 260.0f, 586.0f, 228.0f, 22.0f), 12.0f, Color(255, 146, 150, 160), 0, 2, 0);
    }
}

void PaintCalendar(Graphics& g, St& s, int w, int h) {
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    const lunar::Date todayL = lunar::FromSolar(lt.wYear, lt.wMonth, lt.wDay);
    const std::wstring todayLunar = (todayL.valid && !UiIsEN()) ? lunar::MonthDay(todayL.month, todayL.day, true) : L"";
    const int lv = s.sizeLevel;
    const Color warm(255, 190, 150, 250);
    const int viewY = s.calY ? s.calY : lt.wYear;
    const int viewM = s.calM ? s.calM : lt.wMonth;

    if (lv == 3) {
        if (!UiIsEN()) { PaintCalendarCN(g, s, w, h); return; }
        // ---------------- 全年展开
        DrawPanelBase(g, w, h, Color(255, 250, 250, 252), Color(255, 242, 243, 246), Color(255, 214, 218, 228), 18.0f, 248, 244);
        // 右上角关闭 + 农历全称
        {
            const float cx = (float)w - 26.0f, cy = 24.0f, r = 10.0f;
            const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
            LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                                  pr ? Color(255, 236, 120, 60) : (hot ? Color(255, 255, 158, 84) : Color(255, 255, 142, 62)),
                                  pr ? Color(255, 214, 86, 36) : Color(255, 248, 106, 34));
            g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
            Pen xp(Color(255, 255, 255, 255), 2.2f);
            xp.SetStartCap(LineCapRound);
            xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, cx - 3.8f, cy - 3.8f, cx + 3.8f, cy + 3.8f);
            g.DrawLine(&xp, cx + 3.8f, cy - 3.8f, cx - 3.8f, cy + 3.8f);
        }
        if (todayL.valid && !UiIsEN()) TextIn(g, lunar::Full(todayL), RectF(46, 15, 300, 22), 13.5f, kCalGray, 0, 0, 0);
        // 年份切换
        {
            const float cx = (float)w * 0.5f;
            wchar_t yb[16];
            swprintf(yb, 16, L"%d", viewY);
            TextIn(g, yb, RectF(cx - 60.0f, 9.0f, 120.0f, 30.0f), 22.0f, kCalInk, 1, 1, 1);
            auto arrow = [&](float ax, bool left, int key) {
                const bool hot = s.hotKey == key, pr = s.pressKey == key;
                if (hot || pr) FillCircle(g, ax, 24.0f, 12.0f, pr ? Color(255, 226, 226, 232) : Color(255, 236, 236, 240));
                SolidBrush br(pr ? kCalRed : Color(255, 46, 48, 56));
                const float d = left ? -1.0f : 1.0f;
                PointF pts[3] = { PointF(ax + d * 4.6f, 24.0f), PointF(ax - d * 3.4f, 24.0f - 5.2f), PointF(ax - d * 3.4f, 24.0f + 5.2f) };
                g.FillPolygon(&br, pts, 3);
            };
            arrow(cx - 78.0f, true, 1);
            arrow(cx + 78.0f, false, 2);
        }
        Separator(g, 0.0f, (float)w, 46.5f);
        // 左侧月份列表
        for (int i = 0; i < 12; ++i) {
            const float cy = 76.0f + 44.0f * (float)i;
            const bool cur = (i + 1 == viewM);
            const bool hot = s.hotKey == 10 + i;
            if (cur) FillRound(g, 26.0f, cy - 13.0f, 46.0f, 26.0f, 6.0f, kCalRed);
            else if (hot) FillRound(g, 26.0f, cy - 13.0f, 46.0f, 26.0f, 6.0f, Color(255, 232, 232, 236));
            wchar_t mb[16];
            if (UiIsEN()) { static const wchar_t* kM[12] = {L"Jan",L"Feb",L"Mar",L"Apr",L"May",L"Jun",L"Jul",L"Aug",L"Sep",L"Oct",L"Nov",L"Dec"}; wcscpy(mb, kM[i]); } else swprintf(mb, 16, L"%d月", i + 1);
            TextIn(g, mb, RectF(26.0f, cy - 14.0f, 46.0f, 26.0f), 14.5f, cur ? Color(255, 255, 255, 255) : Color(255, 58, 60, 68), cur ? 1 : 0, 1, 1);
        }
        // 星期表头 + 6×7 网格
        const float gx = 184.0f, gy = 133.0f, cw = 112.0f, ch = 78.0f;
        static const wchar_t* kWd[7] = {L"周一", L"周二", L"周三", L"周四", L"周五", L"周六", L"周日"};
        static const wchar_t* kWdEn[7] = {L"Mon", L"Tue", L"Wed", L"Thu", L"Fri", L"Sat", L"Sun"};
        for (int c = 0; c < 7; ++c)
            TextIn(g, UiIsEN() ? kWdEn[c] : kWd[c], RectF(gx + cw * c, 88.0f, cw, 24.0f), 14.0f, kCalGray, 0, 1, 1);
        const int first = lunar::WeekdayMon(viewY, viewM, 1);
        for (int idx = 0; idx < 42; ++idx) {
            int cyy = 0, cmm = 0, cdd = 0;
            MonthCellDate(viewY, viewM, idx, cyy, cmm, cdd);
            const int r = idx / 7, c = idx % 7;
            const float x = gx + cw * c, y = gy + ch * r;
            const bool inMonth = (cmm == viewM && cyy == viewY);
            const bool isToday = (cyy == lt.wYear && cmm == lt.wMonth && cdd == lt.wDay);
            const lunar::Date ld = lunar::FromSolar(cyy, cmm, cdd);
            const bool holiday = lunar::IsHoliday(cyy, cmm, cdd, ld);
            Color bg = inMonth ? Color(238, 255, 255, 255) : Color(210, 248, 248, 251);
            Color bd(255, 226, 227, 233);
            if (isToday) { bg = Color(250, 255, 242, 238); bd = Color(255, 240, 92, 82); }
            else if (holiday) { bg = Color(240, 255, 245, 242); }
            FillRound(g, x + 0.5f, y + 0.5f, cw - 1.0f, ch - 1.0f, 2.0f, bg);
            StrokeRound(g, x + 1.0f, y + 1.0f, cw - 2.0f, ch - 2.0f, 2.0f, bd, isToday ? 1.6f : 1.0f);
            wchar_t db[8];
            swprintf(db, 8, L"%02d", cdd);
            Color numCol = inMonth ? Color(255, 44, 46, 54) : Color(255, 192, 194, 200);
            if (holiday && !isToday) numCol = kCalRed;
            if (isToday) numCol = Color(255, 190, 44, 38);
            TextIn(g, db, RectF(x + 10.0f, y + 7.0f, 60.0f, 24.0f), 17.0f, numCol, 0, 0, 0);
            const std::wstring sub = CalendarSubText(cyy, cmm, cdd);
            Color subCol = inMonth ? Color(255, 132, 136, 146) : Color(255, 198, 200, 206);
            TextIn(g, sub, RectF(x + 10.0f, y + 33.0f, cw - 14.0f, 20.0f), 13.5f, subCol, 0, 0, 0);
            if (holiday) {
                const float bx = x + cw - 30.0f, by = y + 10.0f;
                FillRound(g, bx, by, 19.0f, 19.0f, 4.0f, Color(255, 244, 78, 66));
                TextIn(g, Tr(L"休", L"H"), RectF(bx, by - 1.0f, 19.0f, 19.0f), 11.5f, Color(255, 255, 255, 255), 1, 1, 1);
            }
        }
        return;
    }

    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 250, 244, 240), warm, lv == 0 ? 16.0f : 16.0f);

    if (lv == 0) {
        // 小：210×90 今天胶囊（内容居中偏移 15,15）
        wchar_t db[8];
        swprintf(db, 8, L"%d", (int)lt.wDay);
        TextIn(g, db, RectF(26.0f, 16.0f, 80.0f, 38.0f), 31.0f, kCalRed, 1, 0, 0);
        TextIn(g, WeekdayCN((lt.wDayOfWeek + 6) % 7, false), RectF(26.0f, 51.0f, 72.0f, 18.0f), 12.5f, kCalRed, 0, 0, 0);
        Pen sep(Color(60, 120, 128, 140), 1.0f);
        g.DrawLine(&sep, 85.5f, 27.0f, 85.5f, (float)h - 27.0f);
        wchar_t ymb[32];
        if (UiIsEN()) swprintf(ymb, 32, L"%s %d", (const wchar_t*[]){L"Jan",L"Feb",L"Mar",L"Apr",L"May",L"Jun",L"Jul",L"Aug",L"Sep",L"Oct",L"Nov",L"Dec"}[(int)lt.wMonth-1], (int)lt.wYear); else swprintf(ymb, 32, L"%d年%d月", (int)lt.wYear, (int)lt.wMonth);
        TextIn(g, ymb, RectF(95.0f, 25.0f, (float)w - 103.0f, 22.0f), 14.5f, kCalInk, 0, 0, 0);
        TextIn(g, todayLunar, RectF(95.0f, 46.0f, (float)w - 103.0f, 20.0f), 13.0f, kCalGray, 0, 0, 0);
        return;
    }

    if (lv == 1) {
        // 中：迷你月历 180×180
        wchar_t mb[16];
        if (UiIsEN()) { static const wchar_t* kM[12] = {L"Jan",L"Feb",L"Mar",L"Apr",L"May",L"Jun",L"Jul",L"Aug",L"Sep",L"Oct",L"Nov",L"Dec"}; wcscpy(mb, kM[viewM-1]); } else swprintf(mb, 16, L"%d月", viewM);
        TextIn(g, mb, RectF(13.0f, 7.0f, 80.0f, 24.0f), 17.0f, kCalRed, 1, 0, 0);
        TextIn(g, todayLunar, RectF((float)w - 100.0f, 10.0f, 88.0f, 20.0f), 12.5f, kCalGray, 0, 2, 0);
        Separator(g, 10.0f, (float)w - 10.0f, 33.5f);
        static const wchar_t* kWd[7] = {L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
        static const wchar_t* kWdEn[7] = {L"M", L"T", L"W", L"T", L"F", L"S", L"S"};
        const float x0 = 8.0f, cw = ((float)w - 16.0f) / 7.0f, y0 = 54.0f, rh = 21.0f;
        for (int c = 0; c < 7; ++c) {
            const float cx = x0 + cw * ((float)c + 0.5f);
            TextIn(g, UiIsEN() ? kWdEn[c] : kWd[c], RectF(cx - cw * 0.5f, 38.0f, cw, 18.0f), 13.0f, c >= 5 ? kCalRed : kCalInk, 1, 1, 1);
        }
        const int first = lunar::WeekdayMon(viewY, viewM, 1);
        const int dim = lunar::DaysInMonth(viewY, viewM);
        const bool thisMonth = (viewY == lt.wYear && viewM == lt.wMonth);
        for (int d = 1; d <= dim; ++d) {
            const int idx = first + d - 1;
            const int r = idx / 7, c = idx % 7;
            if (r > 5) break;
            const float cx = x0 + cw * ((float)c + 0.5f);
            const float cy = y0 + rh * (float)r + rh * 0.5f;
            const bool today = thisMonth && d == (int)lt.wDay;
            if (today) FillCircle(g, cx, cy, 9.6f, kCalRed);
            wchar_t db[8];
            swprintf(db, 8, L"%d", d);
            const Color tc = today ? Color(255, 255, 255, 255) : (c >= 5 ? kCalRed : kCalInk);
            TextIn(g, db, RectF(cx - 20.0f, cy - 9.0f, 40.0f, 18.0f), 12.5f, tc, today ? 1 : 0, 1, 1);
        }
        return;
    }

    // 大：420×180 左信息 + 右月历
    {
        GraphicsPath clipP;
        RoundPath(clipP, 0, 0, (float)w, (float)h, kRadius);
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(&clipP);
        SolidBrush lb(Color(150, 255, 255, 255));
        FillRectF(g, &lb, 0, 0, 152.0f, (float)h);
        SolidBrush rb(Color(46, 232, 234, 240));
        FillRectF(g, &rb, 152.0f, 0, (float)w - 152.0f, (float)h);
        g.SetClip(&oldRgn);

        wchar_t db[8];
        swprintf(db, 8, L"%d", (int)lt.wDay);
        TextIn(g, db, RectF(16.0f, 8.0f, 100.0f, 54.0f), 44.0f, kCalRed, 1, 0, 0);
        TextIn(g, WeekdayCN((lt.wDayOfWeek + 6) % 7, false), RectF(16.0f, 60.0f, 110.0f, 20.0f), 13.5f, kCalRed, 0, 0, 0);
        wchar_t ymb[64];
        if (UiIsEN()) swprintf(ymb, 64, L"%s %d ", (const wchar_t*[]){L"Jan",L"Feb",L"Mar",L"Apr",L"May",L"Jun",L"Jul",L"Aug",L"Sep",L"Oct",L"Nov",L"Dec"}[(int)lt.wMonth-1], (int)lt.wYear); else swprintf(ymb, 64, L"%d年%d月 ", (int)lt.wYear, (int)lt.wMonth);
        const std::wstring yline = std::wstring(ymb) + todayLunar;
        TextIn(g, yline, RectF(14.0f, 84.0f, 136.0f, 20.0f), 12.0f, kCalGray, 0, 0, 0);
        TextIn(g, L"0", RectF(15.0f, 110.0f, 60.0f, 30.0f), 23.0f, kCalInk, 1, 0, 0);
        TextIn(g, Tr(L"今日事件 »", L"Today's Events »"), RectF(16.0f, 144.0f, 120.0f, 20.0f), 13.0f, Color(255, 70, 74, 84), 0, 0, 0);

        static const wchar_t* kWd[7] = {L"一", L"二", L"三", L"四", L"五", L"六", L"日"};
        static const wchar_t* kWdEn[7] = {L"M", L"T", L"W", L"T", L"F", L"S", L"S"};
        const float x0 = 168.0f, cw = ((float)w - x0 - 12.0f) / 7.0f, y0 = 44.0f, rh = 22.0f;
        for (int c = 0; c < 7; ++c) {
            const float cx = x0 + cw * ((float)c + 0.5f);
            TextIn(g, UiIsEN() ? kWdEn[c] : kWd[c], RectF(cx - cw * 0.5f, 16.0f, cw, 20.0f), 12.5f, (c >= 5 || c == 6) ? kCalRed : kCalInk, 0, 1, 1);
        }
        const int first = lunar::WeekdayMon(viewY, viewM, 1);
        const int dim = lunar::DaysInMonth(viewY, viewM);
        const bool thisMonth = (viewY == lt.wYear && viewM == lt.wMonth);
        for (int d = 1; d <= dim; ++d) {
            const int idx = first + d - 1;
            const int r = idx / 7, c = idx % 7;
            if (r > 5) break;
            const float cx = x0 + cw * ((float)c + 0.5f);
            const float cy = y0 + rh * (float)r + rh * 0.5f;
            const bool today = thisMonth && d == (int)lt.wDay;
            if (today) FillCircle(g, cx, cy, 9.8f, kCalRed);
            wchar_t dd[8];
            swprintf(dd, 8, L"%d", d);
            const Color tc = today ? Color(255, 255, 255, 255) : (c >= 5 ? kCalRed : kCalInk);
            TextIn(g, dd, RectF(cx - 20.0f, cy - 9.0f, 40.0f, 18.0f), 12.5f, tc, today ? 1 : 0, 1, 1);
        }
    }
}

// ---------------------------------------------------------------- 计算器
// 通用表达式解析：四则运算、括号、幂、阶乘、百分号、常用数学函数，可选角度制与变量 x
struct CalcParser {
    const std::wstring& s;
    size_t p = 0;
    bool ok = true;
    bool deg = true;
    bool hasVar = false;
    double xval = 0;
    CalcParser(const std::wstring& x, bool d, bool hv, double xv)
        : s(x), deg(d), hasVar(hv), xval(xv) {}
    void Skip() {
        while (p < s.size() && (s[p] == L' ' || s[p] == L'\t')) ++p;
    }
    double ParseExpr() { return ParseAdd(); }
    double ParseAdd() {
        double v = ParseMul();
        while (ok) {
            Skip();
            if (p < s.size() && (s[p] == L'+' || s[p] == L'-' || s[p] == L'−')) {
                wchar_t c = s[p++];
                double r = ParseMul();
                v = (c == L'+') ? v + r : v - r;
            } else break;
        }
        return v;
    }
    double ParseMul() {
        double v = ParseUnary();
        while (ok) {
            Skip();
            if (p < s.size() && (s[p] == L'×' || s[p] == L'*' || s[p] == L'÷' || s[p] == L'/')) {
                wchar_t c = s[p++];
                double r = ParseUnary();
                if (c == L'×' || c == L'*') v *= r;
                else {
                    if (r == 0.0) { ok = false; return 0; }
                    v /= r;
                }
                continue;
            }
            // 隐式乘法：2π、2x、2(3)、2sin(x)、2√9
            if (p < s.size()) {
                const wchar_t c = s[p];
                const bool implicit = (c == L'(' || c == L'π' || c == L'√' || c == L'x' || c == L'X' ||
                                       (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z'));
                if (implicit) {
                    double r = ParseUnary();
                    v *= r;
                    continue;
                }
            }
            break;
        }
        return v;
    }
    double ParseUnary() {
        Skip();
        if (p < s.size() && s[p] == L'+') { ++p; return ParseUnary(); }
        if (p < s.size() && (s[p] == L'-' || s[p] == L'−')) { ++p; return -ParseUnary(); }
        return ParsePower();
    }
    double ParsePower() {
        double v = ParsePostfix();
        Skip();
        if (ok && p < s.size() && s[p] == L'^') {
            ++p;
            double e = ParseUnary();
            v = std::pow(v, e);
            if (!std::isfinite(v)) ok = false;
        }
        return v;
    }
    double Factorial(double x) {
        if (x < 0.0 || x > 170.0 || std::fabs(x - std::floor(x + 0.5)) > 1e-9) { ok = false; return 0; }
        int n = (int)std::floor(x + 0.5);
        double r = 1.0;
        for (int i = 2; i <= n; ++i) r *= i;
        return r;
    }
    double ParsePostfix() {
        double v = ParsePrimary();
        while (ok) {
            Skip();
            if (p < s.size() && s[p] == L'!') {
                ++p;
                v = Factorial(v);
            } else if (p < s.size() && s[p] == L'%') {
                ++p;
                v /= 100.0;
            } else break;
        }
        return v;
    }
    double ApplyFunc(const std::wstring& fn, double a) {
        const double kPi = 3.14159265358979323846;
        auto toRad = [&](double x) { return deg ? x * kPi / 180.0 : x; };
        auto fromRad = [&](double x) { return deg ? x * 180.0 / kPi : x; };
        if (fn == L"sin") return std::sin(toRad(a));
        if (fn == L"cos") return std::cos(toRad(a));
        if (fn == L"tan") return std::tan(toRad(a));
        if (fn == L"asin" || fn == L"arcsin") { if (a < -1.0 || a > 1.0) { ok = false; return 0; } return fromRad(std::asin(a)); }
        if (fn == L"acos" || fn == L"arccos") { if (a < -1.0 || a > 1.0) { ok = false; return 0; } return fromRad(std::acos(a)); }
        if (fn == L"atan" || fn == L"arctan") return fromRad(std::atan(a));
        if (fn == L"sinh") return std::sinh(a);
        if (fn == L"cosh") return std::cosh(a);
        if (fn == L"tanh") return std::tanh(a);
        if (fn == L"ln") { if (a <= 0) { ok = false; return 0; } return std::log(a); }
        if (fn == L"log" || fn == L"log10" || fn == L"lg") { if (a <= 0) { ok = false; return 0; } return std::log10(a); }
        if (fn == L"sqrt") { if (a < 0) { ok = false; return 0; } return std::sqrt(a); }
        if (fn == L"abs") return std::fabs(a);
        if (fn == L"exp") return std::exp(a);
        if (fn == L"cbrt") return std::cbrt(a);
        if (fn == L"floor") return std::floor(a);
        if (fn == L"ceil") return std::ceil(a);
        if (fn == L"round") return std::floor(a + 0.5);
        ok = false;
        return 0;
    }
    double ParsePrimary() {
        Skip();
        if (!ok) return 0;
        const double kPi = 3.14159265358979323846;
        if (p < s.size() && s[p] == L'(') {
            ++p;
            double v = ParseExpr();
            Skip();
            if (p < s.size() && s[p] == L')') ++p;
            else ok = false;
            return v;
        }
        if (p < s.size() && s[p] == L'√') {
            ++p;
            double a = ParseUnary();
            if (a < 0) { ok = false; return 0; }
            return std::sqrt(a);
        }
        if (p < s.size() && s[p] == L'π') { ++p; return kPi; }
        // 数字
        if (p < s.size() && ((s[p] >= L'0' && s[p] <= L'9') || s[p] == L'.')) {
            const wchar_t* st = s.c_str() + p;
            wchar_t* end = nullptr;
            double v = wcstod(st, &end);
            if (end == st) { ok = false; return 0; }
            p += (size_t)(end - st);
            return v;
        }
        // 函数名 / 常量 / 变量 x
        if (p < s.size() && (((s[p] >= L'a' && s[p] <= L'z') || (s[p] >= L'A' && s[p] <= L'Z')))) {
            std::wstring word;
            while (p < s.size() && (((s[p] >= L'a' && s[p] <= L'z') || (s[p] >= L'A' && s[p] <= L'Z')))) {
                wchar_t ch = s[p++];
                if (ch >= L'A' && ch <= L'Z') ch = (wchar_t)(ch - L'A' + L'a');
                word.push_back(ch);
            }
            if (word == L"pi") return kPi;
            if (word == L"e") return 2.71828182845904523536;
            if (word == L"x") {
                if (!hasVar) { ok = false; return 0; }
                return xval;
            }
            Skip();
            if (p >= s.size() || s[p] != L'(') { ok = false; return 0; }
            ++p;
            double a = ParseExpr();
            Skip();
            if (p < s.size() && s[p] == L')') ++p;
            else { ok = false; return 0; }
            if (!ok) return 0;
            double r = ApplyFunc(word, a);
            if (!std::isfinite(r)) ok = false;
            return r;
        }
        ok = false;
        return 0;
    }
};

bool CalcEvalEx(const std::wstring& in, bool deg, bool hasVar, double xval, double& out) {
    if (in.empty() || in.size() > 200) return false;
    CalcParser ps(in, deg, hasVar, xval);
    double v = ps.ParseExpr();
    ps.Skip();
    if (!ps.ok || ps.p != in.size() || !std::isfinite(v)) return false;
    out = v;
    return true;
}

bool CalcEval(const std::wstring& in, double& out) {
    return CalcEvalEx(in, false, false, 0.0, out);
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
    if (tok == L"←" || tok == L"⌫") {
        if (s.justEval) s.justEval = false;
        if (!s.expr.empty()) s.expr.pop_back();
        CalcPreview(s);
        return;
    }
    if (tok == L"=") {
        double v = 0;
        if (s.expr.empty() || s.justEval) return;
        const std::wstring histExpr = s.expr;
        if (CalcEval(s.expr, v)) {
            const std::wstring histRes = FmtNum(v);
            s.expr = histRes;
            s.result.clear();
            s.justEval = true;
            s.calcErr = false;
            s.calcHist.push_back({histExpr, histRes});
        } else {
            s.calcErr = true;
            s.calcHist.push_back({histExpr, L"Error"});
        }
        if (s.calcHist.size() > 60) s.calcHist.erase(s.calcHist.begin(), s.calcHist.begin() + (s.calcHist.size() - 60));
        s.calcHistScroll = 0;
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

void PaintCalcOld(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color accGlow(255, 140, 170, 250);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 236, 242, 255), accGlow, kRadius / k);

    // 标题
    TextIn(g, Tr(L"计算器", L"Calculator"), RectF(19, 12, 100, 20), 12.5f, Color(215, 70, 84, 126), 0, 0, 0);

    // 显示屏内嵌面板（浅色玻璃）
    {
        const float px = 13.0f, py = 36.0f, pw = (float)w - 26.0f, ph = 66.0f;
        FillRoundGrad(g, px, py, pw, ph, 14.0f, Color(175, 246, 250, 255), Color(125, 228, 236, 250));
        StrokeRound(g, px + 0.5f, py + 0.5f, pw - 1.0f, ph - 1.0f, 14.0f, Color(80, 64, 82, 120));

        // 小号预览 / 错误
        if (s.calcErr) {
            TextIn(g, Tr(L"表达式错误", L"Invalid expression"), RectF(px + 12.0f, py + 7.0f, pw - 24.0f, 18.0f), 12.0f,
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

// ================================================================ 换算器（原计算器：深色主题 + 计算器/房贷/个税/单位换算）
const Color kDarkTxt(255, 240, 241, 244);
const Color kDarkDim(255, 148, 152, 162);
const Color kDarkCard(255, 58, 59, 64);
const Color kDarkPanel(255, 46, 47, 52);
const Color kOrange(255, 245, 166, 35);

struct ConvUnit { const wchar_t* name; const wchar_t* sym; double factor; };
struct ConvToolDef { const wchar_t* name; const ConvUnit* units; int n; int kind; };  // kind: 0 普通 / 1 温度 / 2 进制

// 每组第 0 项为该类的基础单位（默认显示「基础单位」）
const ConvUnit kULen[]  = {{L"米",L"m",1.0},{L"分米",L"dm",0.1},{L"厘米",L"cm",0.01},{L"毫米",L"mm",0.001},
    {L"微米",L"μm",1e-6},{L"纳米",L"nm",1e-9},{L"皮米",L"pm",1e-12},{L"英寸",L"in",0.0254},
    {L"密耳",L"mil",0.0000254},{L"英尺",L"ft",0.3048},{L"码",L"yd",0.9144},{L"英里",L"mi",1609.344},
    {L"海里",L"nmi",1852},{L"千米",L"km",1000}};
const ConvUnit kUMass[] = {{L"千克",L"kg",1.0},{L"吨",L"t",1000},{L"克",L"g",0.001},{L"毫克",L"mg",1e-6},
    {L"微克",L"μg",1e-9},{L"公担",L"q",100},{L"克拉",L"ct",0.0002},{L"磅",L"lb",0.45359237},
    {L"盎司",L"oz",0.028349523125},{L"格令",L"gr",0.00006479891},{L"长吨",L"lt",1016.0469088},
    {L"短吨",L"st",907.18474},{L"打兰",L"dr",0.001771845195},{L"斤",L"斤",0.5},{L"两",L"两",0.05}};
const ConvUnit kUArea[] = {{L"平方米",L"m²",1.0},{L"平方千米",L"km²",1e6},{L"公顷",L"ha",1e4},{L"公亩",L"are",100},
    {L"平方分米",L"dm²",0.01},{L"平方厘米",L"cm²",0.0001},{L"平方毫米",L"mm²",1e-6},{L"平方微米",L"μm²",1e-12},
    {L"平方英寸",L"in²",0.00064516},{L"平方英尺",L"ft²",0.09290304},{L"平方竿",L"rd²",25.29285264},
    {L"英亩",L"acre",4046.8564224},{L"平方英里",L"mile²",2589988.110336}};
const ConvUnit kUVol[]  = {{L"立方米",L"m³",1.0},{L"立方分米",L"dm³",0.001},{L"立方厘米",L"cm³",1e-6},
    {L"立方毫米",L"mm³",1e-9},{L"百升",L"hl",0.1},{L"升",L"L",0.001},{L"分升",L"dl",0.0001},
    {L"厘升",L"cl",1e-5},{L"毫升",L"mL",1e-6},{L"立方英尺",L"ft³",0.028316846592},
    {L"立方英寸",L"in³",1.6387064e-5},{L"立方码",L"yd³",0.764554857984},{L"英制加仑",L"uk gal",0.00454609}};
const ConvUnit kUTemp[] = {{L"摄氏度",L"°C",1},{L"华氏度",L"°F",1},{L"开尔文",L"K",1},{L"兰氏度",L"°R",1},{L"列氏度",L"°Re",1}};
const ConvUnit kUSpeed[] = {{L"米/秒",L"m/s",1},{L"千米/时",L"km/h",0.2777777778},{L"千米/秒",L"km/s",1000},
    {L"光速",L"c",299792458.0},{L"马赫",L"mach",340.3},{L"英里/时",L"mph",0.44704},{L"英寸/秒",L"in/s",0.0254}};
const ConvUnit kURadix[] = {{L"十进制",L"DEC",10},{L"二进制",L"BIN",2},{L"八进制",L"OCT",8},{L"十六进制",L"HEX",16}};
const ConvUnit kUHeat[] = {{L"焦耳",L"J",1},{L"千焦",L"kJ",1000},{L"千瓦时",L"kW·h",3600000},
    {L"千克米",L"kg·m",9.80665},{L"米制马力时",L"PS·h",2647795.5},{L"英制马力时",L"hp·h",2684519.5377},
    {L"卡",L"cal",4.184},{L"千卡",L"kcal",4184},{L"英热单位",L"BTU",1055.05585},{L"英尺磅",L"ft·lb",1.35581795}};
const ConvUnit kUPress[] = {{L"帕斯卡",L"Pa",1},{L"巴",L"bar",100000},{L"兆帕",L"MPa",1000000},
    {L"千帕",L"kPa",1000},{L"百帕",L"hPa",100},{L"毫巴",L"mbar",100},{L"英寸汞柱",L"inHg",3386.389},
    {L"标准大气压",L"atm",101325},{L"毫米汞柱",L"mmHg",133.322387415},{L"毫米水柱",L"mmH2O",9.80665}};
const ConvUnit kUPower[] = {{L"瓦特",L"W",1},{L"千瓦",L"kW",1000},{L"英制马力",L"hp",745.6998716},
    {L"米制马力",L"PS",735.49875},{L"焦耳/秒",L"J/s",1},{L"公斤米/秒",L"kgf·m/s",9.80665},
    {L"千卡/秒",L"kcal/s",4184},{L"英热单位/秒",L"Btu/s",1055.05585},{L"英尺磅/秒",L"ft·lb/s",1.35581795}};
const ConvUnit kUForce[] = {{L"牛顿",L"N",1},{L"千牛",L"kN",1000},{L"千克力",L"kgf",9.80665},
    {L"克力",L"gf",0.00980665},{L"公吨力",L"tf",9806.65},{L"磅力",L"lbf",4.448221615},
    {L"达因",L"dyn",1e-5},{L"千磅力",L"kip",4448.221615}};

enum {
    kToolBasic = 0, kToolSci = 1, kToolFunc = 2, kToolLoan = 3, kToolTax = 4,
    kToolLen = 5, kToolWeight = 6, kToolArea = 7, kToolVolume = 8, kToolTemp = 9,
    kToolSpeed = 10, kToolRadix = 11, kToolHeat = 12, kToolPressure = 13,
    kToolPower = 14, kToolForce = 15
};
const ConvToolDef kConvTools[16] = {
    { L"计算器",     nullptr, 0, 0 },
    { L"科学计算器", nullptr, 0, 0 },
    { L"函数计算器", nullptr, 0, 0 },
    { L"住房贷款",   nullptr, 0, 0 },
    { L"个人所得税", nullptr, 0, 0 },
    { L"长度单位",   kULen,   (int)(sizeof(kULen) / sizeof(kULen[0])), 0 },
    { L"重量单位",   kUMass,  (int)(sizeof(kUMass) / sizeof(kUMass[0])), 0 },
    { L"面积单位",   kUArea,  (int)(sizeof(kUArea) / sizeof(kUArea[0])), 0 },
    { L"体积单位",   kUVol,   (int)(sizeof(kUVol) / sizeof(kUVol[0])), 0 },
    { L"温度单位",   kUTemp,  (int)(sizeof(kUTemp) / sizeof(kUTemp[0])), 1 },
    { L"速度单位",   kUSpeed, (int)(sizeof(kUSpeed) / sizeof(kUSpeed[0])), 0 },
    { L"进制转换",   kURadix, (int)(sizeof(kURadix) / sizeof(kURadix[0])), 2 },
    { L"热能",       kUHeat,  (int)(sizeof(kUHeat) / sizeof(kUHeat[0])), 0 },
    { L"压强",       kUPress, (int)(sizeof(kUPress) / sizeof(kUPress[0])), 0 },
    { L"功率",       kUPower, (int)(sizeof(kUPower) / sizeof(kUPower[0])), 0 },
    { L"力转换",     kUForce, (int)(sizeof(kUForce) / sizeof(kUForce[0])), 0 },
};
const int kConvToolCount = 16;
const int kConvGridTools[8] = { 0, 1, 2, 3, 4, 5, 6, 7 };   // 中/大卡片上的快捷入口

static const wchar_t* ConvToolName(int i) {
    static const wchar_t* en[] = {L"Calculator", L"Scientific", L"Function", L"Mortgage", L"Income Tax", L"Length", L"Weight", L"Area", L"Volume",
        L"Temperature", L"Speed", L"Base Convert", L"Heat", L"Pressure", L"Power", L"Force"};
    if (i < 0 || i >= kConvToolCount) return L"";
    return UiIsEN() ? en[i] : kConvTools[i].name;
}
static const wchar_t* UnitName(const wchar_t* zh) {
    if (!UiIsEN()) return zh;
    static const struct { const wchar_t* zh; const wchar_t* en; } kM[] = {
        {L"米",L"Meter"},{L"分米",L"Decimeter"},{L"厘米",L"Centimeter"},{L"毫米",L"Millimeter"},{L"千米",L"Kilometer"},
        {L"微米",L"Micrometer"},{L"纳米",L"Nanometer"},{L"皮米",L"Picometer"},{L"英寸",L"Inch"},{L"密耳",L"Mil"},
        {L"英尺",L"Foot"},{L"码",L"Yard"},{L"英里",L"Mile"},{L"海里",L"Nautical Mile"},
        {L"千克",L"Kilogram"},{L"吨",L"Tonne"},{L"克",L"Gram"},{L"毫克",L"Milligram"},{L"微克",L"Microgram"},
        {L"公担",L"Quintal"},{L"克拉",L"Carat"},{L"磅",L"Pound"},{L"盎司",L"Ounce"},{L"格令",L"Grain"},
        {L"长吨",L"Long Ton"},{L"短吨",L"Short Ton"},{L"打兰",L"Dram"},{L"斤",L"Jin"},{L"两",L"Liang"},
        {L"平方米",L"Square Meter"},{L"平方千米",L"Sq Kilometer"},{L"公顷",L"Hectare"},{L"公亩",L"Are"},
        {L"平方分米",L"Sq Decimeter"},{L"平方厘米",L"Sq Centimeter"},{L"平方毫米",L"Sq Millimeter"},
        {L"平方微米",L"Sq Micrometer"},{L"平方英寸",L"Sq Inch"},{L"平方英尺",L"Sq Foot"},{L"平方竿",L"Sq Rod"},
        {L"英亩",L"Acre"},{L"平方英里",L"Sq Mile"},
        {L"立方米",L"Cubic Meter"},{L"立方分米",L"Cubic Decimeter"},{L"立方厘米",L"Cubic Centimeter"},
        {L"立方毫米",L"Cubic Millimeter"},{L"百升",L"Hectoliter"},{L"升",L"Liter"},{L"分升",L"Deciliter"},
        {L"厘升",L"Centiliter"},{L"毫升",L"Milliliter"},{L"立方英尺",L"Cubic Foot"},{L"立方英寸",L"Cubic Inch"},
        {L"立方码",L"Cubic Yard"},{L"英制加仑",L"UK Gallon"},
        {L"摄氏度",L"Celsius"},{L"华氏度",L"Fahrenheit"},{L"开尔文",L"Kelvin"},{L"兰氏度",L"Rankine"},{L"列氏度",L"Réaumur"},
        {L"米/秒",L"Meter/sec"},{L"千米/时",L"km/hour"},{L"千米/秒",L"km/sec"},{L"光速",L"Speed of Light"},
        {L"马赫",L"Mach"},{L"英里/时",L"Mile/hour"},{L"英寸/秒",L"Inch/sec"},
        {L"焦耳",L"Joule"},{L"千焦",L"Kilojoule"},{L"千瓦时",L"Kilowatt-hour"},{L"千克米",L"kgf·m"},
        {L"米制马力时",L"Metric hp·h"},{L"英制马力时",L"hp·h"},{L"卡",L"Calorie"},{L"千卡",L"Kilocalorie"},
        {L"英热单位",L"BTU"},{L"英尺磅",L"Foot-pound"},
        {L"帕斯卡",L"Pascal"},{L"巴",L"Bar"},{L"兆帕",L"Megapascal"},{L"千帕",L"Kilopascal"},
        {L"百帕",L"Hectopascal"},{L"毫巴",L"Millibar"},{L"英寸汞柱",L"inHg"},{L"标准大气压",L"Atmosphere"},
        {L"毫米汞柱",L"mmHg"},{L"毫米水柱",L"mmH2O"},
        {L"瓦特",L"Watt"},{L"千瓦",L"Kilowatt"},{L"英制马力",L"Horsepower"},{L"米制马力",L"Metric hp"},
        {L"焦耳/秒",L"J/sec"},{L"公斤米/秒",L"kgf·m/sec"},{L"千卡/秒",L"kcal/sec"},
        {L"英热单位/秒",L"Btu/sec"},{L"英尺磅/秒",L"ft·lb/sec"},
        {L"牛顿",L"Newton"},{L"千牛",L"Kilonewton"},{L"千克力",L"kgf"},{L"克力",L"gf"},{L"公吨力",L"tonne-force"},
        {L"磅力",L"lbf"},{L"达因",L"Dyne"},{L"千磅力",L"kip"},
    };
    for (auto& m : kM) if (wcscmp(zh, m.zh) == 0) return m.en;
    return zh;
}

double ConvConvert(int tool, int from, int to, double v) {
    const ConvToolDef& td = kConvTools[tool];
    if (!td.units) return v;
    if (td.kind == 1) {
        // 温度：先统一到摄氏度
        double c = v;
        if (from == 1) c = (v - 32.0) * 5.0 / 9.0;
        else if (from == 2) c = v - 273.15;
        else if (from == 3) c = (v - 491.67) * 5.0 / 9.0;
        else if (from == 4) c = v * 1.25;
        if (to == 1) return c * 9.0 / 5.0 + 32.0;
        if (to == 2) return c + 273.15;
        if (to == 3) return (c + 273.15) * 9.0 / 5.0;
        if (to == 4) return c * 0.8;
        return c;
    }
    if (td.kind == 2) return v;
    if (from < 0 || to < 0 || from >= td.n || to >= td.n) return v;
    return v * td.units[from].factor / td.units[to].factor;
}

std::wstring TrimFixedZeros(std::wstring s) {
    if (s.find(L'.') != std::wstring::npos) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    if (s == L"-0") s = L"0";
    if (s.empty()) s = L"0";
    return s;
}

// 单位换算数值：普通范围固定 5 位小数并去掉尾零（与参考图一致），过大/过小用科学计数法
std::wstring FmtConvNum(double v) {
    if (!std::isfinite(v)) return L"—";
    const double av = std::fabs(v);
    if (av > 0.0 && (av >= 1e6 || av < 1e-4)) {
        wchar_t buf[64] = {};
        swprintf(buf, 64, L"%.5e", v);
        std::wstring s = buf;
        const size_t ep = s.find(L'e');
        if (ep == std::wstring::npos) return TrimFixedZeros(s);
        std::wstring mant = TrimFixedZeros(s.substr(0, ep));
        std::wstring ex = s.substr(ep + 1);
        wchar_t sign = L'+';
        size_t pos = 0;
        if (!ex.empty() && (ex[0] == L'+' || ex[0] == L'-')) { sign = ex[0]; pos = 1; }
        std::wstring digits = ex.substr(pos);
        while (digits.size() > 1 && digits[0] == L'0') digits.erase(digits.begin());
        if (digits.empty()) digits = L"0";
        return mant + L"e" + std::wstring(1, sign) + digits;
    }
    wchar_t buf[96] = {};
    swprintf(buf, 96, L"%.5f", v);
    return TrimFixedZeros(buf);
}

std::wstring FmtMoney(double v) {
    if (!std::isfinite(v)) return L"—";
    const bool neg = v < 0;
    wchar_t buf[80] = {};
    swprintf(buf, 80, L"%.2f", std::fabs(v));
    std::wstring s = buf;
    const size_t dot = s.find(L'.');
    std::wstring ip = (dot == std::wstring::npos) ? s : s.substr(0, dot);
    std::wstring fp = (dot == std::wstring::npos) ? L"" : s.substr(dot);
    std::wstring out;
    for (size_t i = 0; i < ip.size(); ++i) {
        if (i > 0 && (ip.size() - i) % 3 == 0) out.push_back(L',');
        out.push_back(ip[i]);
    }
    out += fp;
    if (neg) out = L"-" + out;
    return out;
}

std::wstring ConvValueStr(int tool, int idx, double baseVal, int baseIdx) {
    const ConvToolDef& td = kConvTools[tool];
    if (td.kind == 2) {
        long long n = (long long)(baseVal + (baseVal >= 0 ? 0.5 : -0.5));
        if (n < 0) n = 0;
        const int base = (int)td.units[idx].factor;
        wchar_t buf[80] = {};
        if (base == 10) swprintf(buf, 80, L"%lld", n);
        else if (base == 2) { int pp = 0; if (n == 0) buf[pp++] = L'0'; unsigned long long u = (unsigned long long)n; wchar_t t[70]; int k = 0; while (u > 0 && k < 68) { t[k++] = L'0' + (int)(u % 2); u /= 2; } while (k > 0) buf[pp++] = t[--k]; buf[pp] = 0; }
        else if (base == 8) swprintf(buf, 80, L"%llo", (unsigned long long)n);
        else swprintf(buf, 80, L"%llX", (unsigned long long)n);
        return buf;
    }
    const double v = ConvConvert(tool, baseIdx, idx, baseVal);
    return FmtConvNum(v);
}

void DrawConvIcon(Graphics& g, int tool, float cx, float cy, float sz, const Color& col) {
    Pen pen(col, max(1.2f, sz * 0.085f));
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    SolidBrush br(col);
    const float h = sz * 0.5f;
    switch (tool) {
    case 0: {   // 基础计算器：± × ÷ =
        TextIn(g, L"±", RectF(cx - h, cy - h * 0.9f, h, h), sz * 0.46f, col, 1, 1, 1);
        TextIn(g, L"×", RectF(cx, cy - h * 0.9f, h, h), sz * 0.46f, col, 1, 1, 1);
        TextIn(g, L"÷", RectF(cx - h, cy, h, h), sz * 0.46f, col, 1, 1, 1);
        TextIn(g, L"=", RectF(cx, cy, h, h), sz * 0.46f, col, 1, 1, 1);
        break;
    }
    case 1: {   // 科学计算器：π + √
        TextIn(g, L"π", RectF(cx - h, cy - h, h * 1.3f, h * 1.3f), sz * 0.52f, col, 1, 1, 1);
        TextIn(g, L"√", RectF(cx - h * 0.2f, cy - h * 0.05f, h * 1.2f, h * 1.2f), sz * 0.44f, col, 1, 1, 1);
        g.DrawLine(&pen, cx + h * 0.15f, cy + h * 0.1f, cx + h * 0.2f, cy + h * 0.78f);
        g.DrawLine(&pen, cx + h * 0.2f, cy + h * 0.78f, cx + h, cy - h * 0.75f);
        break;
    }
    case 2: {   // 函数计算器：坐标轴 + 函数曲线
        g.DrawLine(&pen, cx - h, cy + h * 0.65f, cx + h, cy + h * 0.65f);
        g.DrawLine(&pen, cx - h * 0.65f, cy - h, cx - h * 0.65f, cy + h);
        PointF pts[9];
        for (int i = 0; i < 9; ++i) {
            const float t = (float)i / 8.0f;
            pts[i] = PointF(cx - h * 0.65f + t * h * 1.55f, cy + h * 0.3f - sinf(t * 3.14159f * 1.35f) * h * 0.85f);
        }
        g.DrawLines(&pen, pts, 9);
        break;
    }
    case 3: {   // 住房：房子 + %
        PointF pts[5] = { PointF(cx, cy - h), PointF(cx + h, cy - h * 0.15f), PointF(cx + h * 0.72f, cy - h * 0.15f),
                          PointF(cx + h * 0.72f, cy + h * 0.9f), PointF(cx - h * 0.72f, cy + h * 0.9f) };
        g.DrawPolygon(&pen, pts, 5);
        g.DrawLine(&pen, cx - h, cy - h * 0.15f, cx - h * 0.72f, cy - h * 0.15f);
        g.DrawLine(&pen, cx + h, cy - h * 0.15f, cx + h * 0.72f, cy - h * 0.15f);
        TextIn(g, L"%", RectF(cx - h * 0.5f, cy - h * 0.15f, h, h * 0.9f), sz * 0.32f, col, 1, 1, 1);
        break;
    }
    case 4:     // 个人：人形 + ¥
        g.DrawEllipse(&pen, cx - h * 0.38f, cy - h * 0.95f, h * 0.76f, h * 0.76f);
        g.DrawArc(&pen, cx - h * 0.8f, cy + h * 0.05f, h * 1.6f, h * 1.5f, 190.0f, 160.0f);
        TextIn(g, L"¥", RectF(cx + h * 0.15f, cy + h * 0.1f, h, h), sz * 0.34f, col, 1, 0, 0);
        break;
    case 5: {   // 长度：直尺
        g.DrawRectangle(&pen, cx - h, cy - h * 0.35f, h * 2.0f, h * 0.7f);
        for (int i = 0; i <= 4; ++i) g.DrawLine(&pen, cx - h + h * 0.4f * i, cy - h * 0.35f, cx - h + h * 0.4f * i, cy - h * 0.35f + (i % 2 ? h * 0.22f : h * 0.42f));
        break;
    }
    case 6: {    // 重量：砝码
        g.DrawArc(&pen, cx - h * 0.32f, cy - h, h * 0.64f, h * 0.64f, 180.0f, 180.0f);
        PointF w[4] = { PointF(cx - h * 0.55f, cy - h * 0.45f), PointF(cx + h * 0.55f, cy - h * 0.45f), PointF(cx + h * 0.9f, cy + h * 0.8f), PointF(cx - h * 0.9f, cy + h * 0.8f) };
        g.DrawPolygon(&pen, w, 4);
        break;
    }
    case 7:     // 面积：斜线填充方块
        g.DrawRectangle(&pen, cx - h * 0.85f, cy - h * 0.85f, h * 1.7f, h * 1.7f);
        for (int i = 0; i < 4; ++i) g.DrawLine(&pen, cx - h * 0.85f + h * 0.35f * i, cy + h * 0.85f, cx - h * 0.85f, cy + h * 0.85f - h * 0.35f * i);
        break;
    case 8: {   // 体积：立方体
        const float r = h * 0.85f;
        PointF top[4] = { PointF(cx, cy - r), PointF(cx + r * 0.9f, cy - r * 0.45f), PointF(cx, cy + r * 0.1f), PointF(cx - r * 0.9f, cy - r * 0.45f) };
        g.DrawPolygon(&pen, top, 4);
        g.DrawLine(&pen, cx - r * 0.9f, cy - r * 0.45f, cx - r * 0.9f, cy + r * 0.55f);
        g.DrawLine(&pen, cx + r * 0.9f, cy - r * 0.45f, cx + r * 0.9f, cy + r * 0.55f);
        g.DrawLine(&pen, cx, cy + r * 0.1f, cx, cy + r * 1.08f);
        g.DrawLine(&pen, cx - r * 0.9f, cy + r * 0.55f, cx, cy + r * 1.08f);
        g.DrawLine(&pen, cx + r * 0.9f, cy + r * 0.55f, cx, cy + r * 1.08f);
        break;
    }
    case 9:     // 温度：温度计
        g.DrawLine(&pen, cx, cy - h, cx, cy + h * 0.35f);
        g.DrawEllipse(&pen, cx - h * 0.28f, cy + h * 0.25f, h * 0.56f, h * 0.56f);
        for (int i = -1; i <= 1; ++i) g.DrawLine(&pen, cx + h * 0.22f, cy - h * 0.55f + i * h * 0.32f, cx + h * 0.5f, cy - h * 0.55f + i * h * 0.32f);
        break;
    case 10:    // 速度：仪表盘
        g.DrawArc(&pen, cx - h, cy - h * 0.55f, h * 2.0f, h * 2.0f, 160.0f, 220.0f);
        g.DrawLine(&pen, cx, cy + h * 0.25f, cx + h * 0.55f, cy - h * 0.5f);
        g.FillEllipse(&br, cx - h * 0.14f, cy + h * 0.11f, h * 0.28f, h * 0.28f);
        break;
    case 11:    // 进制：10 / 01
        TextIn(g, L"10", RectF(cx - h * 0.9f, cy - h, h * 1.8f, h), sz * 0.42f, col, 1, 1, 1);
        TextIn(g, L"01", RectF(cx - h * 0.9f, cy - h * 0.1f, h * 1.8f, h), sz * 0.42f, col, 1, 1, 1);
        break;
    case 12: {  // 热能：火苗
        Pen p2(col, max(1.3f, sz * 0.10f));
        p2.SetStartCap(LineCapRound);
        p2.SetEndCap(LineCapRound);
        for (int i = -1; i <= 1; ++i) {
            const float x = cx + i * h * 0.5f;
            g.DrawLine(&p2, x, cy + h * 0.7f, x, cy - h * 0.1f);
            g.DrawLine(&p2, x, cy - h * 0.1f, x + h * 0.22f, cy - h * 0.5f);
            g.DrawLine(&p2, x, cy - h * 0.1f, x - h * 0.22f, cy - h * 0.5f);
        }
        g.DrawLine(&pen, cx - h, cy + h * 0.9f, cx + h, cy + h * 0.9f);
        break;
    }
    case 13:    // 压强：圆盘指针
        g.DrawEllipse(&pen, cx - h * 0.9f, cy - h * 0.9f, h * 1.8f, h * 1.8f);
        g.DrawLine(&pen, cx, cy, cx + h * 0.5f, cy - h * 0.45f);
        g.FillEllipse(&br, cx - h * 0.15f, cy - h * 0.15f, h * 0.3f, h * 0.3f);
        break;
    case 14: {  // 功率：闪电
        PointF pts[6] = { PointF(cx + h * 0.25f, cy - h), PointF(cx - h * 0.45f, cy + h * 0.1f), PointF(cx + h * 0.02f, cy + h * 0.1f),
                          PointF(cx - h * 0.25f, cy + h), PointF(cx + h * 0.5f, cy - h * 0.15f), PointF(cx + h * 0.05f, cy - h * 0.15f) };
        g.DrawPolygon(&pen, pts, 6);
        break;
    }
    default: {  // 力：箭头 + 横杠
        g.DrawLine(&pen, cx - h, cy, cx + h * 0.9f, cy);
        g.DrawLine(&pen, cx + h * 0.35f, cy - h * 0.45f, cx + h * 0.9f, cy);
        g.DrawLine(&pen, cx + h * 0.35f, cy + h * 0.45f, cx + h * 0.9f, cy);
        g.DrawLine(&pen, cx - h, cy - h * 0.55f, cx - h, cy + h * 0.55f);
        break;
    }
    }
}

void DarkRoundRect(Graphics& g, float x, float y, float w, float h, float r, const Color& top, const Color& bot, const Color& border) {
    FillRoundGrad(g, x, y, w, h, r, top, bot);
    if (border.GetA() > 0) StrokeRound(g, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, r, border);
}

void PaintConvCards(Graphics& g, St& s, int w, int h) {
    const int lv = s.sizeLevel;
    if (lv == 0) {
        // 小：210×90 换算器胶囊（内容居中偏移 15,15）
        FillBox(g, 0, 0, (float)w, (float)h, 16.0f, Color(255, 80, 82, 88), Color(255, 58, 60, 66), Color(110, 130, 132, 140));
        // 彩色四宫格图标
        FillBox(g, 25.0f, 25.0f, 40.0f, 40.0f, 10.0f, Color(255, 236, 224, 200), Color(255, 208, 192, 160), Color(90, 255, 255, 255));
        const Color tileA(255, 226, 214, 188), tileB(255, 240, 166, 46), tileC(255, 240, 150, 56);
        FillRound(g, 29.5f, 29.5f, 14.5f, 14.5f, 4.0f, tileA);
        FillRound(g, 46.0f, 29.5f, 14.5f, 14.5f, 4.0f, tileB);
        FillRound(g, 29.5f, 46.0f, 14.5f, 14.5f, 4.0f, tileA);
        FillRound(g, 46.0f, 46.0f, 14.5f, 14.5f, 4.0f, tileC);
        TextIn(g, L"÷", RectF(29.5f, 28.0f, 14.5f, 16.5f), 12.0f, Color(255, 150, 130, 100), 1, 1, 1);
        TextIn(g, L"+", RectF(46.0f, 28.0f, 14.5f, 16.5f), 12.0f, Color(255, 255, 255, 255), 1, 1, 1);
        TextIn(g, L"±", RectF(29.5f, 44.5f, 14.5f, 16.5f), 11.0f, Color(255, 150, 130, 100), 1, 1, 1);
        TextIn(g, L"−", RectF(46.0f, 44.5f, 14.5f, 16.5f), 13.0f, Color(255, 255, 255, 255), 1, 1, 1);
        TextIn(g, Tr(L"换算器", L"Converter"), RectF(73.0f, 23.0f, (float)w - 83.0f, 24.0f), 16.0f, kDarkTxt, 1, 0, 0);
        TextIn(g, Tr(L"便捷换算工具", L"Handy conversion tools"), RectF(73.0f, 46.0f, (float)w - 83.0f, 20.0f), 11.5f, kDarkDim, 0, 0, 0);
        return;
    }
    if (lv == 1) {
        // 中：180×180 标题条 + 2×2 入口
        FillBox(g, 0, 0, (float)w, (float)h, 16.0f, Color(255, 82, 84, 90), Color(255, 50, 52, 58), Color(110, 130, 132, 140));
        // 顶栏
        GraphicsPath clipP;
        RoundPath(clipP, 0, 0, (float)w, (float)h, 16.0f);
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(&clipP);
        SolidBrush hb(Color(255, 72, 74, 80));
        FillRectF(g, &hb, 0, 0, (float)w, 34.0f);
        g.SetClip(&oldRgn);
        Pen sep(Color(70, 255, 255, 255), 1.0f);
        g.DrawLine(&sep, 0.0f, 34.0f, (float)w, 34.0f);
        TextIn(g, Tr(L"换算器", L"Converter"), RectF(0, 6.0f, (float)w, 22.0f), 14.5f, kDarkTxt, 1, 1, 1);
        TextIn(g, L"‹", RectF(14.0f, 5.0f, 18.0f, 22.0f), 16.0f, kDarkDim, 0, 1, 1);
        TextIn(g, L"›", RectF((float)w - 32.0f, 5.0f, 18.0f, 22.0f), 16.0f, kDarkDim, 0, 1, 1);
        const float gx = 0.0f, gy = 34.0f, cw = (float)w * 0.5f, chh = ((float)h - 34.0f) * 0.5f;
        for (int i = 0; i < 4; ++i) {
            const float x = gx + cw * (i % 2), y = gy + chh * (i / 2);
            const int tool = kConvGridTools[i];
            const bool sel = (s.convTool == tool) || (s.hotKey == 100 + i);
            FillRound(g, x + 0.5f, y + 0.5f, cw - 1.0f, chh - 1.0f, 0.0f,
                      sel ? Color(255, 38, 39, 44) : Color(255, 50, 52, 58));
            Pen line(Color(40, 255, 255, 255), 1.0f);
            if (i % 2 == 0) g.DrawLine(&line, x + cw, y, x + cw, y + chh);
            if (i / 2 == 0) g.DrawLine(&line, x, y + chh, x + cw, y + chh);
            const Color col = sel ? kDarkTxt : kDarkDim;
            DrawConvIcon(g, tool, x + cw * 0.5f, y + chh * 0.40f, 26.0f, col);
            TextIn(g, ConvToolName(tool), RectF(x, y + chh * 0.66f, cw, 22.0f), 14.0f, col, sel ? 1 : 0, 1, 1);
        }
        // 圆角遮罩：四角补回
        StrokeRound(g, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, 16.0f, Color(110, 130, 132, 140));
        return;
    }
    if (lv == 2) {
        // 大：420×180 标题条 + 4×2 入口
        FillBox(g, 0, 0, (float)w, (float)h, 16.0f, Color(255, 82, 84, 90), Color(255, 48, 50, 56), Color(110, 130, 132, 140));
        GraphicsPath clipP;
        RoundPath(clipP, 0, 0, (float)w, (float)h, 16.0f);
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(&clipP);
        SolidBrush hb(Color(255, 72, 74, 80));
        FillRectF(g, &hb, 0, 0, (float)w, 32.0f);
        g.SetClip(&oldRgn);
        Pen sep(Color(70, 255, 255, 255), 1.0f);
        g.DrawLine(&sep, 0.0f, 32.0f, (float)w, 32.0f);
        TextIn(g, Tr(L"换算器", L"Converter"), RectF(0, 5.0f, (float)w, 22.0f), 14.5f, kDarkTxt, 1, 1, 1);
        TextIn(g, L"‹", RectF(14.0f, 4.0f, 18.0f, 22.0f), 16.0f, kDarkDim, 0, 1, 1);
        TextIn(g, L"›", RectF((float)w - 32.0f, 4.0f, 18.0f, 22.0f), 16.0f, kDarkDim, 0, 1, 1);
        const float cw = (float)w / 4.0f, chh = ((float)h - 32.0f) / 2.0f;
        for (int i = 0; i < 8; ++i) {
            const float x = cw * (i % 4), y = 32.0f + chh * (i / 4);
            const int tool = kConvGridTools[i];
            const bool sel = (s.convTool == tool) || (s.hotKey == 100 + i);
            FillRound(g, x + 0.5f, y + 0.5f, cw - 1.0f, chh - 1.0f, 0.0f, sel ? Color(255, 38, 39, 44) : Color(255, 50, 52, 58));
            Pen line(Color(38, 255, 255, 255), 1.0f);
            if (i % 4 != 0) g.DrawLine(&line, x, y, x, y + chh);
            if (i / 4 == 0) g.DrawLine(&line, x, y + chh, x + cw, y + chh);
            const Color col = sel ? kDarkTxt : kDarkDim;
            DrawConvIcon(g, tool, x + cw * 0.5f, y + chh * 0.40f, 22.0f, col);
            TextIn(g, ConvToolName(tool), RectF(x, y + chh * 0.67f, cw, 20.0f), 13.0f, col, sel ? 1 : 0, 1, 1);
        }
        StrokeRound(g, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, 16.0f, Color(110, 130, 132, 140));
        return;
    }
}

void PaintCalcExpanded(Graphics& g, St& s, int w, int h, float cx0, float cy0) {
    // 计算器面板
    const float px = cx0 - 250.0f, py = 82.0f, pw = 500.0f, ph = 512.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 60, 61, 66), Color(255, 56, 57, 62), Color(255, 76, 78, 84));
    // 显示区
    DarkRoundRect(g, px + 22.0f, py + 16.0f, pw - 44.0f, 204.0f, 8.0f, Color(255, 44, 45, 50), Color(255, 42, 43, 48), Color(255, 68, 70, 76));
    // 大号输入 / 结果
    std::wstring big = s.expr.empty() ? L"" : s.expr;
    if (!s.result.empty()) big = s.result;
    if (big.empty()) big = L"0";
    float fs = 40.0f;
    while (fs > 18.0f && MeasureW(g, big, fs, 1) > pw - 90.0f) fs -= 2.0f;
    if (big.size() > 22) big = big.substr(big.size() - 22);
    TextIn(g, big, RectF(px + 30.0f, py + 24.0f, pw - 60.0f, 120.0f), fs, s.expr.empty() && s.result.empty() ? Color(170, 240, 241, 244) : kDarkTxt, 0, 2, 2);
    // 底部表达式条
    DarkRoundRect(g, px + 22.0f, py + 164.0f, pw - 44.0f, 46.0f, 8.0f, Color(255, 49, 50, 56), Color(255, 46, 47, 52), Color(255, 72, 74, 80));
    std::wstring small = s.expr.empty() ? L"" : s.expr;
    if (small.size() > 40) small = small.substr(small.size() - 40);
    TextIn(g, small, RectF(px + 34.0f, py + 164.0f, pw - 68.0f, 46.0f), 17.0f, kDarkTxt, 0, 2, 1);
    if (s.calcErr) TextIn(g, Tr(L"表达式错误", L"Invalid expression"), RectF(px + 34.0f, py + 164.0f, 160.0f, 46.0f), 14.0f, Color(255, 244, 100, 90), 0, 0, 1);
    // 键盘 4×5
    const float kx = px + 20.0f, ky = py + 230.0f, kw = (pw - 40.0f - 3.0f * 10.0f) / 4.0f, kh = 44.0f, gap = 10.0f;
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int idx = r * 4 + c;
            const float x = kx + c * (kw + gap), y = ky + r * (kh + gap);
            const std::wstring lbl = kCalcKeys[idx];
            const bool hot = s.hotKey == idx, pr = s.pressKey == idx;
            const bool isEnter = (lbl == L"=");
            const bool isTop = (r == 0);
            if (isEnter) {
                DarkRoundRect(g, x, y, kw, kh, 8.0f, pr ? Color(255, 224, 140, 24) : (hot ? Color(255, 255, 184, 58) : Color(255, 245, 166, 35)),
                              pr ? Color(255, 196, 116, 14) : Color(255, 236, 148, 22), Color(120, 255, 230, 190));
                TextIn(g, L"Enter", RectF(x + 8.0f, y, kw - 16.0f, kh), 14.0f, Color(255, 255, 255, 255), 1, 0, 1);
                TextIn(g, L"↵", RectF(x + 8.0f, y, kw - 22.0f, kh), 15.0f, Color(255, 255, 255, 255), 1, 2, 1);
            } else {
                DarkRoundRect(g, x, y, kw, kh, 8.0f, pr ? Color(255, 88, 90, 96) : (hot ? Color(255, 86, 88, 94) : Color(255, 76, 78, 84)),
                              pr ? Color(255, 82, 84, 90) : Color(255, 70, 72, 78), Color(255, 96, 98, 104));
                const Color tc = (lbl == L"C") ? kOrange : kDarkTxt;
                if (idx == 0) {
                    // 括号键左右分区：左半 "("、右半 ")"
                    Pen dv(Color(50, 255, 255, 255), 1.0f);
                    g.DrawLine(&dv, x + kw * 0.5f, y + 10.0f, x + kw * 0.5f, y + kh - 10.0f);
                    TextIn(g, L"(", RectF(x, y - 1.0f, kw * 0.5f, kh), 18.0f, tc, 1, 1, 1);
                    TextIn(g, L")", RectF(x + kw * 0.5f, y - 1.0f, kw * 0.5f, kh), 18.0f, tc, 1, 1, 1);
                } else {
                    float fpx = 18.0f;
                    if (lbl.size() > 1) fpx = 17.0f;
                    TextIn(g, lbl, RectF(x, y - 1.0f, kw, kh), fpx, tc, 1, 1, 1);
                }
            }
        }
    }
}

void PaintUnitExpanded(Graphics& g, St& s, int w, int h, float cx0, int tool) {
    const ConvToolDef& td = kConvTools[tool];
    const int base = max(0, min(s.convBase, td.n - 1));
    const float px = cx0 - 180.0f, py = 82.0f, pw = 360.0f;
    const int rows = (td.n - 1 + 1) / 2;   // 其余单位两列
    const float ph = 88.0f + 14.0f + (float)rows * 58.0f + 6.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 58, 59, 64), Color(255, 54, 55, 60), Color(255, 78, 80, 86));
    // 基础单位卡片
    DarkRoundRect(g, px + 10.0f, py + 10.0f, pw - 20.0f, 74.0f, 10.0f, Color(255, 48, 49, 54), Color(255, 46, 47, 52), Color(255, 64, 66, 72));
    TextIn(g, Tr(L"基础单位", L"Base Unit"), RectF(px + 24.0f, py + 18.0f, 120.0f, 18.0f), 12.5f, kOrange, 1, 0, 0);
    TextIn(g, UnitName(td.units[base].name), RectF(px + 24.0f, py + 40.0f, 140.0f, 28.0f), 19.0f, kDarkTxt, 0, 0, 0);
    const std::wstring baseStr = (s.convValueFocus == 0 && !s.convBuf.empty()) ? s.convBuf : ConvValueStr(tool, base, s.convBaseVal, base);
    float bfs = 26.0f;
    while (bfs > 14.0f && MeasureW(g, baseStr, bfs, 1) > 190.0f) bfs -= 1.5f;
    TextIn(g, baseStr, RectF(px + pw - 200.0f, py + 18.0f, 184.0f, 36.0f), bfs, kDarkTxt, 1, 2, 1);
    if (s.convValueFocus == 0) TextIn(g, Tr(L"输入中…", L"Typing…"), RectF(px + pw - 150.0f, py + 52.0f, 140.0f, 16.0f), 10.5f, kOrange, 0, 2, 0);
    TextIn(g, td.units[base].sym, RectF(px + pw - 110.0f, py + 54.0f, 94.0f, 20.0f), 12.5f, kDarkDim, 0, 2, 0);
    // 其余单位卡片
    int idx = 0;
    for (int i = 0; i < td.n; ++i) {
        if (i == base) continue;
        const int col = idx % 2, row = idx / 2;
        ++idx;
        const float cw = (pw - 20.0f - 10.0f) / 2.0f, chh = 52.0f;
        const float x = px + 10.0f + col * (cw + 10.0f), y = py + 92.0f + row * 58.0f;
        const bool hot = s.hotKey == 300 + i, pr = s.pressKey == 300 + i;
        DarkRoundRect(g, x, y, cw, chh, 8.0f, pr ? Color(255, 68, 70, 76) : (hot ? Color(255, 62, 64, 70) : Color(255, 50, 51, 56)),
                      pr ? Color(255, 62, 64, 70) : Color(255, 48, 49, 54), hot ? kOrange : Color(255, 68, 70, 76));
        const std::wstring vs = ConvValueStr(tool, i, s.convBaseVal, base);
        float vfs = 15.0f;
        while (vfs > 11.0f && MeasureW(g, vs, vfs, 1) > cw - 24.0f) vfs -= 0.5f;
        TextIn(g, vs, RectF(x + 10.0f, y + 5.0f, cw - 20.0f, 22.0f), vfs, kDarkTxt, 1, 2, 0);
        TextIn(g, UnitName(td.units[i].name), RectF(x + 12.0f, y + 29.0f, cw - 60.0f, 18.0f), 12.5f, kDarkDim, 0, 0, 0);
        TextIn(g, td.units[i].sym, RectF(x + cw - 64.0f, y + 31.0f, 52.0f, 16.0f), 11.0f, Color(255, 120, 124, 132), 0, 2, 0);
    }
    TextIn(g, Tr(L"点击基础数值可直接输入，点其它卡片可把它设为基础单位", L"Click the base value to type; click another card to make it the base unit"), RectF(px, py + ph + 8.0f, pw, 20.0f), 11.5f, Color(255, 130, 134, 142), 0, 1, 0);
}

void PaintLoanExpanded(Graphics& g, St& s, float cx0, int w, int h) {
    const float pw = 520.0f, ph = 520.0f, px = cx0 - pw * 0.5f, py = 82.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 58, 59, 64), Color(255, 54, 55, 60), Color(255, 78, 80, 86));
    TextIn(g, Tr(L"住房贷款计算", L"Mortgage Calculator"), RectF(px, py + 22.0f, pw, 28.0f), 19.0f, kDarkTxt, 1, 1, 1);
    struct Field { const wchar_t* label; std::wstring val; int key; };
    wchar_t b1[48], b2[48], b3[48];
    swprintf(b1, 48, L"%.1f 万元", s.loanAmount / 10000.0);
    swprintf(b2, 48, L"%.0f 年", s.loanYears);
    swprintf(b3, 48, L"%.2f %%", s.loanRate);
    Field fields[3] = { {L"贷款金额", b1, 400}, {L"贷款年限", b2, 402}, {L"年利率", b3, 404} };
    for (int i = 0; i < 3; ++i) {
        const float y = py + 76.0f + i * 56.0f;
        TextIn(g, fields[i].label, RectF(px + 34.0f, y, 140.0f, 40.0f), 14.5f, kDarkDim, 0, 0, 1);
        auto btn = [&](float bx, const wchar_t* txt, int key) {
            const bool hot = s.hotKey == key, pr = s.pressKey == key;
            DarkRoundRect(g, bx, y + 2.0f, 36.0f, 36.0f, 8.0f, pr ? Color(255, 82, 84, 90) : (hot ? Color(255, 84, 86, 92) : Color(255, 74, 76, 82)),
                          Color(255, 66, 68, 74), Color(255, 96, 98, 104));
            TextIn(g, txt, RectF(bx, y + 1.0f, 36.0f, 36.0f), 20.0f, kDarkTxt, 1, 1, 1);
        };
        btn(px + pw - 252.0f, L"−", fields[i].key);
        TextIn(g, fields[i].val, RectF(px + pw - 214.0f, y, 152.0f, 40.0f), 17.0f, kDarkTxt, 1, 1, 1);
        btn(px + pw - 60.0f, L"+", fields[i].key + 1);
    }
    // 还款方式
    {
        const float y = py + 252.0f;
        const float bw = 218.0f, bh = 38.0f;
        const bool h1 = s.loanEqualPrincipal ? false : true;
        auto seg = [&](float bx, const wchar_t* txt, bool on, int key) {
            const bool hot = s.hotKey == key, pr = s.pressKey == key;
            if (on) DarkRoundRect(g, bx, y, bw, bh, 9.0f, pr ? Color(255, 224, 140, 24) : Color(255, 245, 166, 35), Color(255, 232, 140, 20), Color(120, 255, 230, 190));
            else DarkRoundRect(g, bx, y, bw, bh, 9.0f, hot ? Color(255, 70, 72, 78) : Color(255, 62, 64, 70), Color(255, 56, 58, 64), Color(255, 84, 86, 92));
            TextIn(g, txt, RectF(bx, y - 1.0f, bw, bh), 14.5f, on ? Color(255, 40, 32, 20) : kDarkDim, on ? 1 : 0, 1, 1);
        };
        seg(px + 32.0f, L"等额本息", h1, 410);
        seg(px + pw - 32.0f - bw, L"等额本金", !h1, 411);
    }
    // 结果
    {
        const double P = s.loanAmount, n = s.loanYears * 12.0, r = s.loanRate / 100.0 / 12.0;
        double monthly = 0, totalInterest = 0, totalPay = 0, firstMonth = 0, lastMonth = 0;
        if (n > 0 && P > 0) {
            if (!s.loanEqualPrincipal) {
                monthly = (r <= 0) ? P / n : P * r * pow(1.0 + r, n) / (pow(1.0 + r, n) - 1.0);
                totalPay = monthly * n;
                totalInterest = totalPay - P;
                firstMonth = lastMonth = monthly;
            } else {
                const double principal = P / n;
                totalInterest = (n + 1.0) * P * r / 2.0;
                totalPay = P + totalInterest;
                firstMonth = principal + P * r;
                lastMonth = principal + principal * r;
                monthly = firstMonth;
            }
        }
        const float ry = py + 320.0f;
        DarkRoundRect(g, px + 28.0f, ry, pw - 56.0f, 170.0f, 12.0f, Color(255, 48, 49, 54), Color(255, 45, 46, 51), Color(255, 70, 72, 78));
        wchar_t rb[96];
        TextIn(g, s.loanEqualPrincipal ? Tr(L"首月月供", L"First Payment") : Tr(L"每月月供", L"Monthly Payment"), RectF(px + 48.0f, ry + 16.0f, 200.0f, 20.0f), 13.0f, kDarkDim, 0, 0, 0);
        swprintf(rb, 96, L"¥ %.2f", monthly);
        TextIn(g, rb, RectF(px + 48.0f, ry + 38.0f, pw - 96.0f, 44.0f), 32.0f, kOrange, 1, 0, 0);
        if (s.loanEqualPrincipal) {
            swprintf(rb, 96, L"末月月供 ¥ %.2f（逐月递减 ¥ %.2f）", lastMonth, (firstMonth - lastMonth) / max(1.0, n - 1.0));
            TextIn(g, rb, RectF(px + 48.0f, ry + 84.0f, pw - 96.0f, 20.0f), 12.5f, kDarkDim, 0, 0, 0);
        }
        swprintf(rb, 96, L"支付总利息  ¥ %.2f", totalInterest);
        TextIn(g, rb, RectF(px + 48.0f, ry + 108.0f, pw - 96.0f, 22.0f), 14.5f, kDarkTxt, 0, 0, 0);
        swprintf(rb, 96, L"还款总额      ¥ %.2f", totalPay);
        TextIn(g, rb, RectF(px + 48.0f, ry + 134.0f, pw - 96.0f, 22.0f), 14.5f, kDarkTxt, 0, 0, 0);
    }
}

void PaintTaxExpanded(Graphics& g, St& s, float cx0, int w, int h) {
    const float pw = 520.0f, ph = 520.0f, px = cx0 - pw * 0.5f, py = 82.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 58, 59, 64), Color(255, 54, 55, 60), Color(255, 78, 80, 86));
    TextIn(g, Tr(L"个人所得税计算（月度）", L"Income Tax (Monthly)"), RectF(px, py + 22.0f, pw, 28.0f), 19.0f, kDarkTxt, 1, 1, 1);
    wchar_t b1[48], b2[48], b3[48];
    swprintf(b1, 48, L"%.0f 元", s.taxSalary);
    swprintf(b2, 48, L"%.0f 元", s.taxInsure);
    swprintf(b3, 48, L"%.0f 元", s.taxExtra);
    struct Field { const wchar_t* label; std::wstring val; int key; };
    Field fields[3] = { {L"月收入", b1, 420}, {L"三险一金", b2, 422}, {L"专项附加扣除", b3, 424} };
    for (int i = 0; i < 3; ++i) {
        const float y = py + 76.0f + i * 56.0f;
        TextIn(g, fields[i].label, RectF(px + 34.0f, y, 140.0f, 40.0f), 14.5f, kDarkDim, 0, 0, 1);
        auto btn = [&](float bx, const wchar_t* txt, int key) {
            const bool hot = s.hotKey == key, pr = s.pressKey == key;
            DarkRoundRect(g, bx, y + 2.0f, 36.0f, 36.0f, 8.0f, pr ? Color(255, 82, 84, 90) : (hot ? Color(255, 84, 86, 92) : Color(255, 74, 76, 82)),
                          Color(255, 66, 68, 74), Color(255, 96, 98, 104));
            TextIn(g, txt, RectF(bx, y + 1.0f, 36.0f, 36.0f), 20.0f, kDarkTxt, 1, 1, 1);
        };
        btn(px + pw - 252.0f, L"−", fields[i].key);
        TextIn(g, fields[i].val, RectF(px + pw - 214.0f, y, 152.0f, 40.0f), 17.0f, kDarkTxt, 1, 1, 1);
        btn(px + pw - 60.0f, L"+", fields[i].key + 1);
    }
    // 税额（简化月度税率表：扣除 5000 起征点）
    const double taxable = max(0.0, s.taxSalary - s.taxInsure - s.taxExtra - 5000.0);
    static const double kThr[7] = {0, 3000, 12000, 25000, 35000, 55000, 80000};
    static const double kRate[7] = {0.03, 0.10, 0.20, 0.25, 0.30, 0.35, 0.45};
    static const double kQuick[7] = {0, 210, 1410, 2660, 4410, 7160, 15160};
    int br = 0;
    for (int i = 6; i >= 0; --i) if (taxable > kThr[i]) { br = i; break; }
    const double tax = taxable > 0 ? taxable * kRate[br] - kQuick[br] : 0.0;
    const float ry = py + 266.0f;
    DarkRoundRect(g, px + 28.0f, ry, pw - 56.0f, 224.0f, 12.0f, Color(255, 48, 49, 54), Color(255, 45, 46, 51), Color(255, 70, 72, 78));
    wchar_t rb[128];
    TextIn(g, Tr(L"应纳税额", L"Tax Due"), RectF(px + 48.0f, ry + 16.0f, 200.0f, 20.0f), 13.0f, kDarkDim, 0, 0, 0);
    swprintf(rb, 128, L"¥ %.2f", tax);
    TextIn(g, rb, RectF(px + 48.0f, ry + 38.0f, pw - 96.0f, 44.0f), 32.0f, kOrange, 1, 0, 0);
    swprintf(rb, 128, L"应纳税所得额  ¥ %.2f", taxable);
    TextIn(g, rb, RectF(px + 48.0f, ry + 96.0f, pw - 96.0f, 22.0f), 14.5f, kDarkTxt, 0, 0, 0);
    swprintf(rb, 128, L"适用税率  %.0f%%    速算扣除数  ¥ %.0f", kRate[br] * 100.0, kQuick[br]);
    TextIn(g, rb, RectF(px + 48.0f, ry + 124.0f, pw - 96.0f, 22.0f), 14.5f, kDarkTxt, 0, 0, 0);
    swprintf(rb, 128, L"税后月收入  ¥ %.2f", s.taxSalary - s.taxInsure - tax);
    TextIn(g, rb, RectF(px + 48.0f, ry + 152.0f, pw - 96.0f, 22.0f), 14.5f, kDarkTxt, 0, 0, 0);
    TextIn(g, Tr(L"按月度综合所得税率表估算，不含年终奖等特殊计税", L"Estimated with the monthly tax table; excludes bonuses and special items"), RectF(px + 48.0f, ry + 186.0f, pw - 96.0f, 18.0f), 11.5f, kDarkDim, 0, 0, 0);
}

// ================================================================ 新版换算器（深色侧栏：计算器 / 科学 / 函数 / 房贷 / 个税 / 单位 / 进制）
const Color kCvBg(255, 30, 31, 35);
const Color kCvTop(255, 43, 44, 49);
const Color kCvSide(255, 45, 46, 50);
const Color kCvCard(255, 45, 46, 52);
const Color kCvCard2(255, 39, 40, 45);
const Color kCvLine(255, 64, 66, 74);
const Color kCvText(255, 240, 241, 244);
const Color kCvDim(255, 150, 154, 164);
const Color kCvSub(255, 190, 194, 204);
const Color kCvOrange(255, 245, 166, 35);
const float kCvSideW = 240.0f;
const float kCvSideTop = 58.0f;
const float kCvSideItemH = 48.0f;

float CvCx(const St& s) { return (kCvSideW + (float)s.w) * 0.5f; }
int ConvSideMaxScroll(int h) {
    const int contentBottom = (int)(kCvSideTop + kConvToolCount * kCvSideItemH + 8.0f);
    return max(0, contentBottom - (h - 4));
}
void EnsureConvSideVisible(St& s, int h) {
    const int y0 = (int)(kCvSideTop + s.convTool * kCvSideItemH);
    const int y1 = y0 + (int)kCvSideItemH;
    int sc = s.convSideScroll;
    if (y0 - sc < (int)kCvSideTop) sc = y0 - (int)kCvSideTop;
    if (y1 - sc > h - 10) sc = y1 - (h - 10);
    s.convSideScroll = max(0, min(ConvSideMaxScroll(h), sc));
}

void CvCardBg(Graphics& g, float x, float y, float w, float h, float r, bool hot, bool focus) {
    const Color top = focus ? Color(255, 54, 55, 62) : (hot ? Color(255, 51, 52, 59) : Color(255, 45, 46, 52));
    const Color bot = focus ? Color(255, 49, 50, 57) : (hot ? Color(255, 47, 48, 55) : Color(255, 41, 42, 48));
    const Color bd = focus ? kCvOrange : (hot ? Color(255, 112, 115, 126) : kCvLine);
    DarkRoundRect(g, x, y, w, h, r, top, bot, bd);
}

std::wstring FmtIntComma(double v) {
    if (!std::isfinite(v)) return L"—";
    const bool neg = v < 0;
    wchar_t buf[64] = {};
    swprintf(buf, 64, L"%.0f", std::fabs(v));
    std::wstring ip = buf;
    std::wstring out;
    for (size_t i = 0; i < ip.size(); ++i) {
        if (i > 0 && (ip.size() - i) % 3 == 0) out.push_back(L',');
        out.push_back(ip[i]);
    }
    if (neg && out != L"0") out = L"-" + out;
    return out;
}

// ---- 住房贷款
int LoanFieldCount(const St& s) { return s.loanType == 2 ? 5 : 3; }
double LoanFieldValue(const St& s, int fi) {
    if (s.loanType == 2) {
        if (fi == 0) return s.loanAmount / 10000.0;
        if (fi == 1) return s.loanAmount2 / 10000.0;
        if (fi == 2) return s.loanYears;
        if (fi == 3) return s.loanRate;
        return s.loanRate2;
    }
    if (fi == 0) return s.loanAmount / 10000.0;
    if (fi == 1) return s.loanYears;
    return s.loanRate;
}
void LoanSetField(St& s, int fi, double v) {
    if (!std::isfinite(v)) return;
    if (s.loanType == 2) {
        if (fi == 0) s.loanAmount = max(0.0, min(100000.0, v)) * 10000.0;
        else if (fi == 1) s.loanAmount2 = max(0.0, min(100000.0, v)) * 10000.0;
        else if (fi == 2) s.loanYears = max(1.0, min(50.0, v));
        else if (fi == 3) s.loanRate = max(0.0, min(30.0, v));
        else s.loanRate2 = max(0.0, min(30.0, v));
    } else {
        if (fi == 0) s.loanAmount = max(0.0, min(100000.0, v)) * 10000.0;
        else if (fi == 1) s.loanYears = max(1.0, min(50.0, v));
        else s.loanRate = max(0.0, min(30.0, v));
    }
}
std::wstring LoanFieldLabel(const St& s, int fi) {
    if (s.loanType == 2) {
        if (fi == 0) return Tr(L"商业贷款金额（万元）", L"Commercial Amount (10k ¥)");
        if (fi == 1) return Tr(L"公积金贷款金额（万元）", L"Provident Amount (10k ¥)");
        if (fi == 2) return Tr(L"贷款年限（年）", L"Term (years)");
        if (fi == 3) return Tr(L"商业贷款利率（%）", L"Commercial Rate (%)");
        return Tr(L"公积金贷款利率（%）", L"Provident Rate (%)");
    }
    if (fi == 0) return Tr(L"贷款金额（万元）", L"Loan Amount (10k ¥)");
    if (fi == 1) return Tr(L"贷款年限（年）", L"Term (years)");
    return Tr(L"贷款利率（%）", L"Interest Rate (%)");
}
std::wstring LoanFieldDisplay(const St& s, int fi) {
    wchar_t buf[40] = {};
    swprintf(buf, 40, L"%.4g", LoanFieldValue(s, fi));
    return buf;
}
struct LoanCalcOut { double monthly = 0, lastMonth = 0, totalInterest = 0, totalPay = 0; };
LoanCalcOut LoanCalc(const St& s) {
    LoanCalcOut out;
    const double n = max(1.0, s.loanYears) * 12.0;
    auto addLoan = [&](double P, double annualRate) {
        if (P <= 0.0) return;
        const double r = annualRate / 100.0 / 12.0;
        if (!s.loanEqualPrincipal) {
            const double m = (r <= 0.0) ? P / n : P * r * std::pow(1.0 + r, n) / (std::pow(1.0 + r, n) - 1.0);
            const double pay = m * n;
            out.monthly += m;
            out.lastMonth += m;
            out.totalPay += pay;
            out.totalInterest += pay - P;
        } else {
            const double principal = P / n;
            const double interestTotal = (n + 1.0) * P * r / 2.0;
            out.monthly += principal + P * r;
            out.lastMonth += principal + principal * r;
            out.totalInterest += interestTotal;
            out.totalPay += P + interestTotal;
        }
    };
    if (s.loanType == 2) {
        addLoan(s.loanAmount, s.loanRate);
        addLoan(s.loanAmount2, s.loanRate2);
    } else {
        addLoan(s.loanAmount, s.loanRate);
    }
    return out;
}

// ---- 个人所得税
int CurrentMonthNow() { SYSTEMTIME lt; GetLocalTime(&lt); return (int)lt.wMonth; }
double TaxFieldValue(const St& s, int fi) {
    if (fi == 0) return s.taxSalary;
    if (fi == 1) return s.taxExtra;
    return s.taxInsure;
}
void TaxSetField(St& s, int fi, double v) {
    if (!std::isfinite(v)) return;
    v = max(0.0, min(1.0e8, v));
    if (fi == 0) s.taxSalary = v;
    else if (fi == 1) s.taxExtra = v;
    else s.taxInsure = v;
}
std::wstring TaxFieldLabel(int fi) {
    if (fi == 0) return Tr(L"税前薪资", L"Gross Salary");
    if (fi == 1) return Tr(L"专项附加扣除", L"Special Deductions");
    if (fi == 2) return Tr(L"五险一金", L"Social Insurance");
    return Tr(L"减除费用（起征点）", L"Standard Deduction");
}
struct TaxMetrics {
    double cumIncome = 0, cumInsure = 0, taxable = 0, ratePct = 0;
    double cumTax = 0, prevTax = 0, monthTax = 0, afterTax = 0;
};
TaxMetrics CalcTaxMetrics(const St& s) {
    TaxMetrics r;
    const int m = (s.taxMonth >= 1 && s.taxMonth <= 12) ? s.taxMonth : CurrentMonthNow();
    if (s.taxType == 0) {
        const double sal = max(0.0, s.taxSalary), ins = max(0.0, s.taxInsure), extra = max(0.0, s.taxExtra);
        r.cumIncome = sal * m;
        r.cumInsure = ins * m;
        static const double thr[7] = {0, 36000, 144000, 300000, 420000, 660000, 960000};
        static const double rate[7] = {0.03, 0.10, 0.20, 0.25, 0.30, 0.35, 0.45};
        static const double quick[7] = {0, 2520, 16920, 31920, 52920, 85920, 181920};
        auto cumFor = [&](int months, double& rateOut, double& taxableOut) {
            const double taxable = max(0.0, sal * months - ins * months - extra * months - 5000.0 * months);
            int br = 0;
            for (int i = 6; i >= 0; --i) if (taxable > thr[i]) { br = i; break; }
            rateOut = rate[br];
            taxableOut = taxable;
            return taxable > 0.0 ? taxable * rate[br] - quick[br] : 0.0;
        };
        double rateNow = 0.03, taxableNow = 0;
        r.cumTax = cumFor(m, rateNow, taxableNow);
        r.taxable = taxableNow;
        r.ratePct = rateNow * 100.0;
        double ratePrev = 0.03, taxablePrev = 0;
        r.prevTax = (m > 1) ? cumFor(m - 1, ratePrev, taxablePrev) : 0.0;
        r.monthTax = max(0.0, r.cumTax - r.prevTax);
        r.afterTax = sal - ins - r.monthTax;
    } else if (s.taxType == 1) {
        const double bonus = max(0.0, s.taxSalary);
        static const double thr[7] = {0, 3000, 12000, 25000, 35000, 55000, 80000};
        static const double rate[7] = {0.03, 0.10, 0.20, 0.25, 0.30, 0.35, 0.45};
        static const double quick[7] = {0, 210, 1410, 2660, 4410, 7160, 15160};
        const double per = bonus / 12.0;
        int br = 0;
        for (int i = 6; i >= 0; --i) if (per > thr[i]) { br = i; break; }
        const double tax = bonus > 0.0 ? max(0.0, bonus * rate[br] - quick[br]) : 0.0;
        r.cumIncome = bonus;
        r.cumInsure = 0;
        r.taxable = bonus;
        r.ratePct = rate[br] * 100.0;
        r.cumTax = tax;
        r.prevTax = 0;
        r.monthTax = tax;
        r.afterTax = bonus - tax;
    } else {
        const double gross = max(0.0, s.taxSalary);
        const double taxable = gross <= 4000.0 ? max(0.0, gross - 800.0) : gross * 0.8;
        double rate = 0.20, quick = 0;
        if (taxable > 50000.0) { rate = 0.40; quick = 7000.0; }
        else if (taxable > 20000.0) { rate = 0.30; quick = 2000.0; }
        const double tax = taxable > 0.0 ? max(0.0, taxable * rate - quick) : 0.0;
        r.cumIncome = gross;
        r.cumInsure = 0;
        r.taxable = taxable;
        r.ratePct = rate * 100.0;
        r.cumTax = tax;
        r.prevTax = 0;
        r.monthTax = tax;
        r.afterTax = gross - tax;
    }
    return r;
}

// ---- 进制转换
int RadixBaseVal(int sel) {
    static const int b[4] = {2, 8, 10, 16};
    return b[max(0, min(3, sel))];
}
std::wstring RadixToString(unsigned long long v, int sel) {
    const int base = RadixBaseVal(sel);
    if (v == 0) return L"0";
    static const wchar_t* digs = L"0123456789ABCDEF";
    wchar_t buf[80]; int p = 0;
    while (v > 0 && p < 78) { buf[p++] = digs[v % (unsigned)base]; v /= (unsigned)base; }
    std::wstring out;
    while (p > 0) out.push_back(buf[--p]);
    return out;
}
bool RadixParseStr(const std::wstring& str, int sel, unsigned long long& out) {
    const int base = RadixBaseVal(sel);
    if (str.empty()) { out = 0; return true; }
    unsigned long long v = 0;
    for (wchar_t c : str) {
        int d = -1;
        if (c >= L'0' && c <= L'9') d = c - L'0';
        else if (c >= L'A' && c <= L'F') d = c - L'A' + 10;
        else if (c >= L'a' && c <= L'f') d = c - L'a' + 10;
        if (d < 0 || d >= base) return false;
        if (v > (0xFFFFFFFFFFFFFFFFULL - (unsigned long long)d) / (unsigned long long)base) return false;
        v = v * (unsigned long long)base + (unsigned long long)d;
    }
    out = v;
    return true;
}
const wchar_t* RadixSelName(int sel) {
    static const wchar_t* zh[4] = {L"二进制", L"八进制", L"十进制", L"十六进制"};
    static const wchar_t* en[4] = {L"Binary", L"Octal", L"Decimal", L"Hex"};
    return UiIsEN() ? en[max(0, min(3, sel))] : zh[max(0, min(3, sel))];
}
const wchar_t* kRadixKeys[16] = {L"7",L"8",L"9",L"F", L"4",L"5",L"6",L"E",
                                 L"1",L"2",L"3",L"D", L"0",L"A",L"B",L"C"};
const int kRadixKeyVal[16] = {7,8,9,15, 4,5,6,14, 1,2,3,13, 0,10,11,12};
void RadixSelectBase(St& s, int newSel) {
    newSel = max(0, min(3, newSel));
    if (newSel == s.convRadixBase) return;
    unsigned long long v = 0;
    if (!RadixParseStr(s.convRadixBuf, RadixBaseVal(s.convRadixBase), v)) v = 0;
    s.convRadixBase = newSel;
    s.convRadixBuf = RadixToString(v, newSel);
}
void RadixPushKey(St& s, int idx) {
    if (idx < 0 || idx >= 16) return;
    if (kRadixKeyVal[idx] >= RadixBaseVal(s.convRadixBase)) return;
    if (s.convRadixBuf == L"0") s.convRadixBuf.clear();
    if (s.convRadixBuf.size() >= 16) return;
    s.convRadixBuf.push_back(kRadixKeys[idx][0]);
}

// ---- 科学计算器
const wchar_t* kSciLabels[36] = {
    L"sin", L"cos", L"tan", L"ln", L"log", L"√",
    L"asin", L"acos", L"atan", L"x²", L"xʸ", L"n!",
    L"π", L"e", L"(", L")", L"%", L"⌫",
    L"7", L"8", L"9", L"÷", L"C", L"DEG",
    L"4", L"5", L"6", L"×", L"0", L".",
    L"1", L"2", L"3", L"−", L"+", L"="
};
const wchar_t* kSciTokens[36] = {
    L"sin(", L"cos(", L"tan(", L"ln(", L"log(", L"√(",
    L"asin(", L"acos(", L"atan(", L"^2", L"^", L"!",
    L"π", L"e", L"(", L")", L"%", L"",
    L"7", L"8", L"9", L"÷", L"", L"",
    L"4", L"5", L"6", L"×", L"0", L".",
    L"1", L"2", L"3", L"−", L"+", L""
};
void SciPreview(St& s) {
    s.sciResult.clear();
    if (s.sciExpr.empty()) return;
    double v = 0;
    if (CalcEvalEx(s.sciExpr, s.sciDeg, false, 0.0, v)) s.sciResult = FmtNum(v);
}
void SciAppend(St& s, const std::wstring& tok) {
    if (tok.empty()) return;
    const bool isOp = (tok == L"+" || tok == L"−" || tok == L"×" || tok == L"÷" || tok == L"^" || tok == L"%" || tok == L"!");
    if (s.sciJustEval) {
        if (!isOp) s.sciExpr.clear();
        s.sciJustEval = false;
    }
    if (s.sciExpr.size() + tok.size() > 120) return;
    s.sciExpr += tok;
    s.sciErr = false;
    SciPreview(s);
}
void SciBackspace(St& s) {
    if (s.sciJustEval) s.sciJustEval = false;
    if (!s.sciExpr.empty()) s.sciExpr.pop_back();
    s.sciErr = false;
    SciPreview(s);
}
void SciClear(St& s) {
    s.sciExpr.clear(); s.sciResult.clear(); s.sciErr = false; s.sciJustEval = false;
}
void SciEval(St& s) {
    if (s.sciExpr.empty()) return;
    double v = 0;
    if (CalcEvalEx(s.sciExpr, s.sciDeg, false, 0.0, v)) {
        s.sciExpr = FmtNum(v);
        s.sciResult.clear();
        s.sciErr = false;
        s.sciJustEval = true;
    } else {
        s.sciErr = true;
    }
}
void SciFeedKey(St& s, int idx) {
    if (idx < 0 || idx >= 36) return;
    if (idx == 17) { SciBackspace(s); return; }
    if (idx == 22) { SciClear(s); return; }
    if (idx == 23) { s.sciDeg = !s.sciDeg; s.sciErr = false; SciPreview(s); return; }
    if (idx == 35) { SciEval(s); return; }
    SciAppend(s, kSciTokens[idx]);
}

// ---- 函数计算器
const wchar_t* kFnChips[12] = {L"sin(", L"cos(", L"tan(", L"ln(", L"log(", L"√(",
                               L"π", L"e", L"x", L"^2", L"^", L"abs("};
void FuncEval(St& s) {
    if (s.fnExpr.empty()) { s.fnErr = true; s.fnResult.clear(); return; }
    wchar_t* end = nullptr;
    const std::wstring xs = s.fnX;
    const double xv = wcstod(xs.c_str(), &end);
    if (end == xs.c_str() || !std::isfinite(xv)) { s.fnErr = true; s.fnResult.clear(); return; }
    double v = 0;
    if (CalcEvalEx(s.fnExpr, false, true, xv, v)) {
        s.fnResult = FmtNum(v);
        s.fnErr = false;
    } else {
        s.fnErr = true;
        s.fnResult.clear();
    }
}

void PaintBasicCalc2(Graphics& g, St& s, int cx0) {
    const float pw = 520.0f, ph = 574.0f, px = cx0 - pw * 0.5f, py = 52.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 44, 45, 50), Color(255, 40, 41, 46), kCvLine);
    // 历史记录卡（上方）
    const float hx = px + 20.0f, hy = py + 16.0f, hw = pw - 40.0f, hh = 140.0f;
    DarkRoundRect(g, hx, hy, hw, hh, 12.0f, Color(255, 33, 34, 39), Color(255, 31, 32, 37), Color(255, 58, 60, 68));
    TextIn(g, Tr(L"历史记录", L"History"), RectF(hx + 14.0f, hy + 7.0f, 140.0f, 16.0f), 10.5f, Color(255, 116, 120, 132), 0, 0, 0);
    const int visibleRows = 4;
    const float rowTop = hy + 25.0f, rowH = 27.0f;
    const int total = (int)s.calcHist.size();
    const int maxSc = max(0, total - visibleRows);
    s.calcHistScroll = max(0, min(s.calcHistScroll, maxSc));
    if (total == 0) {
        TextIn(g, Tr(L"暂无历史记录", L"No history yet"), RectF(hx + 1.0f, rowTop - 2.0f, hw - 2.0f, hh - 25.0f), 12.5f, Color(255, 106, 110, 122), 0, 1, 1);
    } else {
        const int end = total - s.calcHistScroll;
        const int start = max(0, end - visibleRows);
        const int count = end - start;
        const float exprW = (hw - 32.0f) * 0.55f;
        const float resW = hw - 32.0f - exprW - 12.0f;
        for (int i = 0; i < count; ++i) {
            const auto& e = s.calcHist[start + i];
            const float y = rowTop + rowH * (float)(visibleRows - count + i);
            std::wstring ex = e.first;
            float efs = 13.5f;
            while (efs > 9.5f && MeasureW(g, ex, efs, 1) > exprW) efs -= 0.5f;
            if (MeasureW(g, ex, efs, 1) > exprW) {
                while (ex.size() > 1 && MeasureW(g, ex + L"…", efs, 1) > exprW) ex.pop_back();
                ex += L"…";
            }
            TextIn(g, ex, RectF(hx + 16.0f, y, exprW, rowH), efs, Color(255, 145, 149, 160), 0, 0, 1);
            const std::wstring rs = L"= " + e.second;
            float rfs = 13.5f;
            while (rfs > 9.5f && MeasureW(g, rs, rfs, 1) > resW) rfs -= 0.5f;
            TextIn(g, rs, RectF(hx + 16.0f + exprW + 12.0f, y, resW, rowH), rfs,
                   e.second == L"Error" ? Color(255, 226, 124, 110) : Color(255, 198, 202, 212), 0, 2, 1);
        }
    }
    if (maxSc > 0) {
        const float tx = hx + hw - 7.0f, ty = rowTop + 2.0f, th = visibleRows * rowH - 6.0f;
        FillRound(g, tx, ty, 3.0f, th, 1.5f, Color(40, 255, 255, 255));
        const float thumbH = max(16.0f, th * (float)visibleRows / (float)total);
        const float thumbY = ty + (th - thumbH) * (1.0f - (float)s.calcHistScroll / (float)maxSc);
        FillRound(g, tx, thumbY, 3.0f, thumbH, 1.5f, Color(150, 190, 193, 204));
    }
    // 当前表达式 / 实时结果
    const float cy0 = hy + hh + 8.0f, ch = 64.0f;
    DarkRoundRect(g, hx, cy0, hw, ch, 10.0f, Color(255, 42, 44, 50), Color(255, 36, 38, 44), Color(255, 66, 69, 78));
    {
        std::wstring cur = s.expr.empty() ? L"0" : s.expr;
        const bool hasRes = s.calcErr || !s.result.empty();
        const float resW = 196.0f;
        const float exprW = hasRes ? (hw - 40.0f - resW) : (hw - 32.0f);
        float cfs = 20.0f;
        while (cfs > 11.0f && MeasureW(g, cur, cfs, 1) > exprW) cfs -= 1.0f;
        if (MeasureW(g, cur, cfs, 1) > exprW) {
            while (cur.size() > 1 && MeasureW(g, L"…" + cur, cfs, 1) > exprW) cur.erase(cur.begin());
            cur = L"…" + cur;
        }
        TextIn(g, cur, RectF(hx + 16.0f, cy0, exprW, ch), cfs,
               cur == L"0" ? Color(255, 118, 122, 134) : kCvText, 1, 0, 1);
        if (s.calcErr) {
            TextIn(g, L"= Error", RectF(hx + hw - resW - 12.0f, cy0, resW, ch), 15.0f, Color(255, 236, 120, 110), 1, 2, 1);
        } else if (!s.result.empty()) {
            const std::wstring rs = L"= " + s.result;
            float rfs = 19.0f;
            while (rfs > 11.0f && MeasureW(g, rs, rfs, 1) > resW) rfs -= 1.0f;
            TextIn(g, rs, RectF(hx + hw - resW - 12.0f, cy0, resW, ch), rfs, kCvOrange, 1, 2, 1);
        }
    }

    const float m = 20.0f, gap = 10.0f, top = cy0 + ch + 14.0f, kh = 54.0f;
    const float kw = (pw - 2.0f * m - 3.0f * gap) / 4.0f;
    for (int r = 0; r < 5; ++r) {
        for (int c = 0; c < 4; ++c) {
            const int idx = r * 4 + c;
            const float x = px + m + c * (kw + gap), y = top + r * (kh + gap);
            const std::wstring lbl = kCalcKeys[idx];
            const bool hot = s.hotKey == idx, pr = s.pressKey == idx;
            const bool isEq = (lbl == L"=");
            const bool isOp = (lbl == L"÷" || lbl == L"×" || lbl == L"−" || lbl == L"+");
            Color topC(255, 58, 60, 68), botC(255, 50, 52, 60), bd(255, 74, 77, 88), tc = kCvText;
            if (isEq) {
                topC = pr ? Color(255, 255, 190, 64) : (hot ? Color(255, 255, 185, 60) : Color(255, 248, 170, 38));
                botC = pr ? Color(255, 226, 146, 22) : Color(255, 234, 148, 24);
                bd = Color(150, 255, 224, 160);
                tc = Color(255, 255, 255, 255);
            } else if (isOp) {
                tc = kCvOrange;
                if (pr || hot) { topC = Color(255, 68, 70, 80); bd = Color(255, 120, 122, 134); }
            } else if (lbl == L"C") {
                tc = kCvOrange;
            }
            DarkRoundRect(g, x, y, kw, kh, 10.0f, topC, botC, bd);
            if (idx == 0) {
                Pen dv(Color(45, 255, 255, 255), 1.0f);
                g.DrawLine(&dv, x + kw * 0.5f, y + 12.0f, x + kw * 0.5f, y + kh - 12.0f);
                TextIn(g, L"(", RectF(x, y - 1.0f, kw * 0.5f, kh), 20.0f, tc, 1, 1, 1);
                TextIn(g, L")", RectF(x + kw * 0.5f, y - 1.0f, kw * 0.5f, kh), 20.0f, tc, 1, 1, 1);
            } else {
                const float fpx = (lbl.size() > 1) ? 17.0f : ((isOp || isEq) ? 24.0f : 20.0f);
                TextIn(g, lbl, RectF(x, y - 1.0f, kw, kh), fpx, tc, (isOp || isEq) ? 1 : 0, 1, 1);
            }
        }
    }
}

// 科学计算器按键几何：上三排科学函数 6 列；下四排数字键盘 5 列（数字 1-9 紧凑成 3×3，0 在 1、2 下方加宽，运算符独立在右侧）
struct SciKeyRect { float x, y, w, h; };
static bool GetSciKeyRect(int idx, int cx0, SciKeyRect& o) {
    const float pw = 600.0f, px = cx0 - pw * 0.5f, py = 56.0f;
    const float kx0 = px + 18.0f, ky0 = py + 148.0f, gap = 8.0f, kh = 54.0f;
    if (idx < 0) return false;
    if (idx < 18) {
        const int r = idx / 6, c = idx % 6;
        const float kw = (pw - 36.0f - 5.0f * gap) / 6.0f;
        o = { kx0 + c * (kw + gap), ky0 + r * (kh + gap), kw, kh };
        return true;
    }
    const float lowerY = ky0 + 3.0f * (kh + gap) + 6.0f;
    const float kw = (pw - 36.0f - 4.0f * gap) / 5.0f;
    const float khL = 46.0f;
    int r = -1, c = -1, span = 1;
    switch (idx) {
    case 18: r = 0; c = 0; break;  case 19: r = 0; c = 1; break;  case 20: r = 0; c = 2; break;
    case 21: r = 0; c = 3; break;  case 22: r = 0; c = 4; break;
    case 24: r = 1; c = 0; break;  case 25: r = 1; c = 1; break;  case 26: r = 1; c = 2; break;
    case 27: r = 1; c = 3; break;  case 23: r = 1; c = 4; break;  // DEG / RAD
    case 30: r = 2; c = 0; break;  case 31: r = 2; c = 1; break;  case 32: r = 2; c = 2; break;
    case 33: r = 2; c = 3; break;  case 34: r = 2; c = 4; break;
    case 28: r = 3; c = 0; span = 2; break;                       // 0 加宽占两格，紧挨着 1、2
    case 29: r = 3; c = 2; break;                                 // .
    case 35: r = 3; c = 3; span = 2; break;                       // = 加宽占两格
    default: return false;
    }
    o = { kx0 + c * (kw + gap), lowerY + r * (khL + gap), kw * span + gap * (span - 1), khL };
    return true;
}

void PaintSciCalc(Graphics& g, St& s, int cx0) {
    const float pw = 600.0f, ph = 560.0f, px = cx0 - pw * 0.5f, py = 56.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 44, 45, 50), Color(255, 40, 41, 46), kCvLine);
    DarkRoundRect(g, px + 18.0f, py + 14.0f, pw - 36.0f, 120.0f, 12.0f, Color(255, 35, 36, 41), Color(255, 32, 33, 38), Color(255, 58, 60, 68));
    // 角度模式徽标
    {
        const wchar_t* mode = s.sciDeg ? L"DEG" : L"RAD";
        DarkRoundRect(g, px + 32.0f, py + 26.0f, 52.0f, 22.0f, 6.0f, Color(58, 245, 166, 35), Color(36, 245, 166, 35), Color(120, 245, 166, 35));
        TextIn(g, mode, RectF(px + 32.0f, py + 25.0f, 52.0f, 22.0f), 11.0f, kCvOrange, 1, 1, 1);
    }
    std::wstring big = s.sciExpr.empty() ? L"0" : s.sciExpr;
    std::wstring small;
    if (!s.sciResult.empty()) { small = s.sciExpr; big = s.sciResult; }
    if (s.sciErr) small = Tr(L"表达式错误，请检查格式", L"Invalid expression");
    if (!small.empty()) {
        float sfs = 14.0f;
        while (sfs > 9.5f && MeasureW(g, small, sfs, 1) > pw - 160.0f) sfs -= 1.0f;
        TextIn(g, small, RectF(px + 96.0f, py + 24.0f, pw - 132.0f, 24.0f), sfs,
               s.sciErr ? Color(255, 244, 104, 86) : kCvDim, 0, 2, 0);
    }
    float fs = 36.0f;
    while (fs > 16.0f && MeasureW(g, big, fs, 1) > pw - 96.0f) fs -= 2.0f;
    if (MeasureW(g, big, fs, 1) > pw - 96.0f) {
        while (big.size() > 1 && MeasureW(g, L"…" + big, fs, 1) > pw - 96.0f) big.erase(big.begin());
        big = L"…" + big;
    }
    TextIn(g, big, RectF(px + 30.0f, py + 52.0f, pw - 60.0f, 66.0f), fs,
           (big == L"0") ? Color(255, 118, 122, 134) : kCvText, 1, 2, 1);

    for (int idx = 0; idx < 36; ++idx) {
        SciKeyRect kr = {};
        if (!GetSciKeyRect(idx, cx0, kr)) continue;
        const float x = kr.x, y = kr.y, kw = kr.w, kh = kr.h;
        std::wstring lbl = kSciLabels[idx];
        if (idx == 23) lbl = s.sciDeg ? L"DEG" : L"RAD";
        const bool hot = s.hotKey == 2000 + idx, pr = s.pressKey == 2000 + idx;
        const bool isEq = (idx == 35);
        const bool isOp = (idx == 21 || idx == 27 || idx == 33 || idx == 34);
        const bool isFunc = (idx < 18);
        Color topC(255, 54, 56, 64), botC(255, 47, 49, 57), bd(255, 71, 74, 84), tc = kCvText;
        if (isEq) {
            topC = pr ? Color(255, 255, 190, 64) : Color(255, 248, 170, 38);
            botC = Color(255, 232, 146, 24);
            bd = Color(150, 255, 224, 160);
            tc = Color(255, 255, 255, 255);
        } else if (isOp) {
            tc = kCvOrange;
        } else if (idx == 22) {
            tc = kCvOrange;
        } else if (isFunc) {
            tc = Color(255, 222, 225, 233);
            topC = Color(255, 49, 51, 58);
            botC = Color(255, 43, 45, 52);
        }
        if (pr || (hot && !isEq)) { topC = Color(255, 70, 72, 82); bd = Color(255, 122, 124, 136); }
        DarkRoundRect(g, x, y, kw, kh, 9.0f, topC, botC, bd);
        float fpx = 20.0f;
        if (isFunc) fpx = (lbl.size() > 2) ? 11.5f : 14.0f;
        else if (idx == 23) fpx = 12.0f;
        else if (lbl.size() > 1) fpx = 17.0f;
        TextIn(g, lbl, RectF(x, y - 1.0f, kw, kh), fpx, tc, (isEq || isOp) ? 1 : 0, 1, 1);
    }
    TextIn(g, Tr(L"支持直接键盘输入，例如 sin(30)+√(16)^2，Enter 计算", L"Type expressions directly, e.g. sin(30)+sqrt(16)^2, Enter to evaluate"),
           RectF(px, py + ph + 6.0f, pw, 20.0f), 11.0f, Color(255, 122, 126, 138), 0, 1, 0);
}

void PaintFuncCalc(Graphics& g, St& s, int cx0) {
    const float pw = 720.0f, ph = 540.0f, px = cx0 - pw * 0.5f, py = 74.0f;
    DarkRoundRect(g, px, py, pw, ph, 14.0f, Color(255, 44, 45, 50), Color(255, 40, 41, 46), kCvLine);
    TextIn(g, Tr(L"函数计算器", L"Function Calculator"), RectF(px + 24.0f, py + 18.0f, 300.0f, 28.0f), 18.0f, kCvText, 1, 0, 0);
    {
        const bool hot = s.hotKey == 2103, pr = s.pressKey == 2103;
        DarkRoundRect(g, px + 318.0f, py + 58.0f, 66.0f, 26.0f, 7.0f, pr ? Color(255, 74, 76, 86) : Color(255, 50, 52, 59), Color(255, 43, 45, 52),
                      hot ? kCvOrange : kCvLine);
        TextIn(g, Tr(L"清空", L"Clear"), RectF(px + 318.0f, py + 57.0f, 66.0f, 26.0f), 12.0f, kCvSub, 0, 1, 1);
    }
    TextIn(g, L"f(x)", RectF(px + 24.0f, py + 64.0f, 80.0f, 20.0f), 13.0f, kCvOrange, 1, 0, 0);
    {
        const bool focus = (s.fnFocus == 1);
        const bool hot = s.hotKey == 2100, pr = s.pressKey == 2100;
        CvCardBg(g, px + 24.0f, py + 86.0f, 360.0f, 50.0f, 9.0f, hot || pr, focus);
        std::wstring disp = s.fnExpr;
        if (disp.empty()) {
            TextIn(g, Tr(L"例如：sin(x)+x^2", L"e.g. sin(x)+x^2"), RectF(px + 38.0f, py + 86.0f, 330.0f, 50.0f), 14.0f, Color(255, 110, 114, 126), 0, 0, 1);
        } else {
            if (focus) disp += L"|";
            float fs = 16.0f;
            while (fs > 10.0f && MeasureW(g, disp, fs, 1) > 328.0f) fs -= 1.0f;
            if (disp.size() > 40) disp = disp.substr(disp.size() - 40);
            TextIn(g, disp, RectF(px + 38.0f, py + 86.0f, 332.0f, 50.0f), fs, kCvText, 1, 0, 1);
        }
    }
    TextIn(g, L"x =", RectF(px + 24.0f, py + 148.0f, 60.0f, 20.0f), 13.0f, kCvOrange, 1, 0, 0);
    {
        const bool focus = (s.fnFocus == 2);
        const bool hot = s.hotKey == 2101, pr = s.pressKey == 2101;
        CvCardBg(g, px + 24.0f, py + 170.0f, 150.0f, 44.0f, 9.0f, hot || pr, focus);
        std::wstring disp = s.fnX;
        if (focus) disp += L"|";
        TextIn(g, disp, RectF(px + 38.0f, py + 170.0f, 122.0f, 44.0f), 16.0f, kCvText, 1, 0, 1);
    }
    {
        const bool hot = s.hotKey == 2102, pr = s.pressKey == 2102;
        const float bx = px + 190.0f, by = py + 170.0f, bw = 194.0f, bh = 44.0f;
        DarkRoundRect(g, bx, by, bw, bh, 10.0f, pr ? Color(255, 255, 188, 58) : Color(255, 245, 166, 35),
                      Color(255, 228, 142, 22), Color(150, 255, 224, 160));
        TextIn(g, Tr(L"计算 f(x)", L"Calculate f(x)"), RectF(bx, by - 1.0f, bw, bh), 15.5f, Color(255, 255, 255, 255), 1, 1, 1);
    }
    DarkRoundRect(g, px + 24.0f, py + 228.0f, 360.0f, 84.0f, 10.0f, Color(255, 35, 36, 41), Color(255, 32, 33, 38), Color(255, 58, 60, 68));
    TextIn(g, Tr(L"计算结果", L"Result"), RectF(px + 38.0f, py + 238.0f, 200.0f, 20.0f), 12.5f, kCvDim, 0, 0, 0);
    {
        std::wstring rt;
        Color rc = kCvOrange;
        if (s.fnErr) { rt = Tr(L"无法计算，请检查表达式或 x", L"Invalid expression or x"); rc = Color(255, 244, 104, 86); }
        else if (s.fnResult.empty()) rt = L"—";
        else rt = L"f(x) = " + s.fnResult;
        float fs = 24.0f;
        while (fs > 12.0f && MeasureW(g, rt, fs, 1) > 332.0f) fs -= 1.5f;
        TextIn(g, rt, RectF(px + 38.0f, py + 256.0f, 332.0f, 44.0f), fs, rc, 1, 0, 1);
    }
    TextIn(g, Tr(L"常用函数", L"Quick Functions"), RectF(px + 24.0f, py + 326.0f, 160.0f, 20.0f), 12.5f, kCvDim, 0, 0, 0);
    for (int i = 0; i < 12; ++i) {
        const int col = i % 6, row = i / 6;
        const float bx = px + 24.0f + col * 60.0f, by = py + 352.0f + row * 38.0f;
        const bool hot = s.hotKey == 2110 + i, pr = s.pressKey == 2110 + i;
        const Color top = (hot || pr) ? Color(255, 64, 66, 76) : Color(255, 49, 51, 58);
        DarkRoundRect(g, bx, by, 54.0f, 30.0f, 7.0f, top, Color(255, 43, 45, 52), (hot || pr) ? kCvOrange : Color(255, 68, 70, 80));
        TextIn(g, kFnChips[i], RectF(bx, by - 1.0f, 54.0f, 30.0f), 12.5f, kCvSub, 0, 1, 1);
    }
    TextIn(g, Tr(L"支持 + − × ÷ ^ ! %、π、e、sin/cos/tan/ln/log/√/abs，Enter 计算", L"Supports + - * / ^ ! %, pi, e, sin/cos/tan/ln/log/sqrt/abs; Enter to evaluate"),
           RectF(px + 24.0f, py + 436.0f, 360.0f, 36.0f), 10.5f, Color(255, 120, 124, 136), 0, 0, 0);

    // 右侧函数图像
    const float gx = px + 404.0f, gy = py + 70.0f, gw = 292.0f, gh = 420.0f;
    DarkRoundRect(g, gx, gy, gw, gh, 12.0f, Color(255, 35, 36, 41), Color(255, 31, 32, 37), Color(255, 58, 60, 68));
    TextIn(g, Tr(L"函数图像", L"Graph"), RectF(gx + 14.0f, gy + 12.0f, 160.0f, 20.0f), 12.5f, kCvDim, 0, 0, 0);
    const float plotX = gx + 14.0f, plotY = gy + 40.0f, plotW = gw - 28.0f, plotH = gh - 58.0f;
    SolidBrush plotBg(Color(255, 26, 27, 32));
    g.FillRectangle(&plotBg, plotX, plotY, plotW, plotH);
    // 采样
    const int N = 240;
    std::vector<double> ys(N, 0.0);
    std::vector<bool> good(N, false);
    double minY = 1e300, maxY = -1e300;
    bool anyGood = false;
    for (int i = 0; i < N; ++i) {
        const double xv = -6.0 + 12.0 * (double)i / (double)(N - 1);
        double yv = 0;
        if (CalcEvalEx(s.fnExpr, false, true, xv, yv) && std::isfinite(yv) && std::fabs(yv) < 1e9) {
            ys[i] = yv; good[i] = true; anyGood = true;
            minY = min(minY, yv); maxY = max(maxY, yv);
        }
    }
    if (anyGood) {
        if (maxY - minY < 1e-6) { minY -= 1.0; maxY += 1.0; }
        const double pad = (maxY - minY) * 0.10;
        minY -= pad; maxY += pad;
        // 网格
        Pen gridPen(Color(34, 255, 255, 255), 1.0f);
        for (int i = 1; i < 6; ++i) {
            const float gxl = plotX + plotW * (float)i / 6.0f;
            const float gyl = plotY + plotH * (float)i / 6.0f;
            g.DrawLine(&gridPen, gxl, plotY, gxl, plotY + plotH);
            g.DrawLine(&gridPen, plotX, gyl, plotX + plotW, gyl);
        }
        auto mapY = [&](double yv) { return plotY + (float)((maxY - yv) / (maxY - minY)) * plotH; };
        // 坐标轴
        Pen axisPen(Color(85, 255, 255, 255), 1.2f);
        const float axX = plotX + plotW * 0.5f;
        g.DrawLine(&axisPen, axX, plotY, axX, plotY + plotH);
        if (minY <= 0.0 && maxY >= 0.0) {
            const float ay = mapY(0.0);
            g.DrawLine(&axisPen, plotX, ay, plotX + plotW, ay);
        }
        // 曲线
        Pen curvePen(Color(255, 245, 166, 35), 2.2f);
        curvePen.SetStartCap(LineCapRound);
        curvePen.SetEndCap(LineCapRound);
        bool hasPrev = false; float prevX = 0, prevY = 0;
        for (int i = 0; i < N; ++i) {
            if (!good[i]) { hasPrev = false; continue; }
            const float xx = plotX + plotW * (float)i / (float)(N - 1);
            float yy = mapY(ys[i]);
            if (yy < plotY - plotH || yy > plotY + 2.0f * plotH) { hasPrev = false; continue; }
            yy = max(plotY, min(plotY + plotH, yy));
            if (hasPrev) g.DrawLine(&curvePen, prevX, prevY, xx, yy);
            prevX = xx; prevY = yy; hasPrev = true;
        }
        TextIn(g, L"-6", RectF(plotX, plotY + plotH + 2.0f, 30.0f, 16.0f), 10.0f, Color(255, 120, 124, 136), 0, 0, 0);
        TextIn(g, L"6", RectF(plotX + plotW - 30.0f, plotY + plotH + 2.0f, 30.0f, 16.0f), 10.0f, Color(255, 120, 124, 136), 0, 2, 0);
        TextIn(g, L"0", RectF(axX - 15.0f, plotY + plotH + 2.0f, 30.0f, 16.0f), 10.0f, Color(255, 120, 124, 136), 0, 1, 0);
    } else {
        TextIn(g, Tr(L"表达式无效，无法绘制图像", L"Invalid expression; cannot plot"), RectF(plotX, plotY, plotW, plotH), 12.0f, Color(255, 140, 144, 156), 0, 1, 1);
    }
}

void PaintLoan2(Graphics& g, St& s, int cx0) {
    const float px = cx0 - 300.0f, py = 64.0f, pw = 600.0f;
    // 顶部贷款类型分段
    DarkRoundRect(g, px, py, pw, 40.0f, 10.0f, Color(255, 37, 38, 43), Color(255, 35, 36, 41), Color(255, 56, 58, 66));
    {
        const wchar_t* zh[3] = {L"商业贷款", L"公积金", L"组合贷款"};
        const wchar_t* en[3] = {L"Commercial", L"Provident", L"Combined"};
        for (int t = 0; t < 3; ++t) {
            const float tx = px + t * 200.0f + 3.0f, ty = py + 3.0f, tw = 194.0f, th = 34.0f;
            const bool sel = (s.loanType == t);
            const bool hot = s.hotKey == 430 + t, pr = s.pressKey == 430 + t;
            if (sel) DarkRoundRect(g, tx, ty, tw, th, 8.0f, Color(255, 64, 66, 74), Color(255, 55, 57, 64), Color(255, 84, 86, 96));
            else if (hot || pr) FillRound(g, tx, ty, tw, th, 8.0f, Color(255, 49, 51, 58));
            TextIn(g, UiIsEN() ? en[t] : zh[t], RectF(tx, ty - 1.0f, tw, th), 14.5f, sel ? kCvText : kCvDim, sel ? 1 : 0, 1, 1);
        }
    }
    const int nf = LoanFieldCount(s);
    for (int i = 0; i < nf; ++i) {
        const float fy = py + 58.0f + i * 54.0f;
        const bool focus = (s.convValueFocus == 10 + i);
        const bool hot = (s.hotKey == 440 + i) || (s.pressKey == 440 + i);
        CvCardBg(g, px, fy, pw, 44.0f, 8.0f, hot, focus);
        TextIn(g, LoanFieldLabel(s, i), RectF(px + 16.0f, fy, pw - 220.0f, 44.0f), 14.5f, kCvSub, 0, 0, 1);
        std::wstring val = focus ? (s.convBuf + L"|") : LoanFieldDisplay(s, i);
        TextIn(g, val, RectF(px + pw - 220.0f, fy, 204.0f, 44.0f), 16.5f, kCvText, 1, 2, 1);
    }
    const float methodY = py + 58.0f + nf * 54.0f + 2.0f;
    {
        const bool hot = s.hotKey == 433, pr = s.pressKey == 433;
        if (hot || pr) FillRound(g, px, methodY, pw, 34.0f, 8.0f, Color(255, 45, 46, 53));
        TextIn(g, Tr(L"贷款方式", L"Repayment"), RectF(px + 6.0f, methodY, 180.0f, 34.0f), 14.5f, kCvSub, 0, 0, 1);
        const wchar_t* mt = s.loanEqualPrincipal ? Tr(L"等额本金", L"Equal Principal") : Tr(L"等额本息", L"Equal Payment");
        TextIn(g, mt, RectF(px + pw - 170.0f, methodY, 142.0f, 34.0f), 15.0f, (hot || pr) ? kCvOrange : kCvText, 1, 2, 1);
        TextIn(g, L"⌄", RectF(px + pw - 28.0f, methodY, 22.0f, 34.0f), 14.0f, kCvDim, 0, 1, 1);
    }
    const float btnY = methodY + 40.0f, btnH = 46.0f;
    {
        const bool hot = s.hotKey == 434, pr = s.pressKey == 434;
        DarkRoundRect(g, px, btnY, pw, btnH, 10.0f,
                      pr ? Color(255, 255, 188, 58) : (hot ? Color(255, 252, 178, 48) : Color(255, 245, 166, 35)),
                      Color(255, 228, 142, 22), Color(150, 255, 224, 160));
        TextIn(g, Tr(L"开始计算", L"Calculate"), RectF(px, btnY - 1.0f, pw, btnH), 16.0f, Color(255, 255, 255, 255), 1, 1, 1);
    }
    if (s.loanShowResult) {
        const float ry = btnY + 58.0f;
        const float rh = max(90.0f, min(138.0f, (float)s.h - ry - 12.0f));
        DarkRoundRect(g, px, ry, pw, rh, 12.0f, Color(255, 35, 36, 41), Color(255, 32, 33, 38), Color(255, 58, 60, 68));
        const LoanCalcOut lr = LoanCalc(s);
        const float leftX = px + 24.0f, rightX = px + 322.0f, rightW = pw - 346.0f;
        TextIn(g, s.loanEqualPrincipal ? Tr(L"首月月供", L"First Payment") : Tr(L"每月月供", L"Monthly Payment"),
               RectF(leftX, ry + 14.0f, 260.0f, 20.0f), 12.5f, kCvDim, 0, 0, 0);
        const std::wstring monthly = L"¥ " + FmtMoney(lr.monthly);
        float mfs = 28.0f;
        while (mfs > 14.0f && MeasureW(g, monthly, mfs, 1) > 270.0f) mfs -= 1.5f;
        TextIn(g, monthly, RectF(leftX, ry + 38.0f, 280.0f, 40.0f), mfs, kCvOrange, 1, 0, 0);
        TextIn(g, Tr(L"支付总利息", L"Total Interest"), RectF(rightX, ry + 18.0f, 150.0f, 18.0f), 12.0f, kCvDim, 0, 0, 0);
        TextIn(g, L"¥ " + FmtMoney(lr.totalInterest), RectF(rightX, ry + 38.0f, rightW, 22.0f), 14.5f, kCvText, 1, 2, 0);
        TextIn(g, Tr(L"还款总额", L"Total Payment"), RectF(rightX, ry + 66.0f, 150.0f, 18.0f), 12.0f, kCvDim, 0, 0, 0);
        TextIn(g, L"¥ " + FmtMoney(lr.totalPay), RectF(rightX, ry + 86.0f, rightW, 22.0f), 14.5f, kCvText, 1, 2, 0);
        if (s.loanEqualPrincipal && rh > 112.0f) {
            TextIn(g, Tr(L"末月月供 ¥ ", L"Last Payment ¥ ") + FmtMoney(lr.lastMonth), RectF(leftX, ry + 86.0f, 280.0f, 22.0f), 12.5f, kCvDim, 0, 0, 0);
        }
    }
}

void PaintTax2(Graphics& g, St& s, int cx0) {
    const float px = cx0 - 300.0f, py = 64.0f, pw = 600.0f;
    DarkRoundRect(g, px, py, pw, 40.0f, 10.0f, Color(255, 37, 38, 43), Color(255, 35, 36, 41), Color(255, 56, 58, 66));
    {
        const wchar_t* zh[3] = {L"工资薪金", L"年终奖金", L"劳务报酬"};
        const wchar_t* en[3] = {L"Salary", L"Annual Bonus", L"Freelance"};
        for (int t = 0; t < 3; ++t) {
            const float tx = px + t * 200.0f + 3.0f, ty = py + 3.0f, tw = 194.0f, th = 34.0f;
            const bool sel = (s.taxType == t);
            const bool hot = s.hotKey == 450 + t, pr = s.pressKey == 450 + t;
            if (sel) DarkRoundRect(g, tx, ty, tw, th, 8.0f, Color(255, 64, 66, 74), Color(255, 55, 57, 64), Color(255, 84, 86, 96));
            else if (hot || pr) FillRound(g, tx, ty, tw, th, 8.0f, Color(255, 49, 51, 58));
            TextIn(g, UiIsEN() ? en[t] : zh[t], RectF(tx, ty - 1.0f, tw, th), 14.5f, sel ? kCvText : kCvDim, sel ? 1 : 0, 1, 1);
        }
    }
    const int month = (s.taxMonth >= 1 && s.taxMonth <= 12) ? s.taxMonth : CurrentMonthNow();
    {
        const float my = py + 46.0f;
        const bool hot = s.hotKey == 453, pr = s.pressKey == 453;
        if (hot || pr) FillRound(g, px + pw - 190.0f, my, 190.0f, 36.0f, 8.0f, Color(255, 45, 46, 53));
        TextIn(g, Tr(L"当前月份", L"Current Month"), RectF(px + 6.0f, my, 180.0f, 36.0f), 14.5f, kCvSub, 0, 0, 1);
        wchar_t mb[24] = {};
        if (UiIsEN()) swprintf(mb, 24, L"%d", month); else swprintf(mb, 24, L"%d月", month);
        TextIn(g, mb, RectF(px + pw - 160.0f, my, 132.0f, 36.0f), 15.0f, (hot || pr) ? kCvOrange : kCvText, 1, 2, 1);
        TextIn(g, L"⌄", RectF(px + pw - 28.0f, my, 22.0f, 36.0f), 14.0f, kCvDim, 0, 1, 1);
    }
    for (int i = 0; i < 4; ++i) {
        const float fy = py + 92.0f + i * 50.0f;
        const bool focus = (i < 3 && s.convValueFocus == 20 + i);
        const bool hot = (i < 3) && ((s.hotKey == 460 + i) || (s.pressKey == 460 + i));
        CvCardBg(g, px, fy, pw, 42.0f, 8.0f, hot, focus);
        TextIn(g, TaxFieldLabel(i), RectF(px + 16.0f, fy, pw - 240.0f, 42.0f), 14.5f, kCvSub, 0, 0, 1);
        std::wstring val;
        if (i < 3) val = focus ? (s.convBuf + L"|") : FmtIntComma(TaxFieldValue(s, i));
        else val = Tr(L"¥ 5,000", L"¥ 5,000");
        TextIn(g, val, RectF(px + pw - 230.0f, fy, 214.0f, 42.0f), 16.0f, i == 3 ? kCvDim : kCvText, 1, 2, 1);
    }
    const TaxMetrics tm = CalcTaxMetrics(s);
    wchar_t rateBuf[32] = {};
    swprintf(rateBuf, 32, L"%.1f%%", tm.ratePct);
    std::wstring rateStr = rateBuf;
    if (!rateStr.empty() && rateStr.find(L".0%") != std::wstring::npos) rateStr.replace(rateStr.find(L".0%"), 3, L"%");
    const std::wstring vals[8] = {
        L"¥ " + FmtMoney(tm.cumIncome), L"¥ " + FmtMoney(tm.cumInsure), L"¥ " + FmtMoney(tm.taxable), rateStr,
        L"¥ " + FmtMoney(tm.cumTax), L"¥ " + FmtMoney(tm.prevTax), L"¥ " + FmtMoney(tm.monthTax), L"¥ " + FmtMoney(tm.afterTax)
    };
    const wchar_t* lblZh[8] = {L"累计收入", L"累计五险一金", L"应纳税所得额", L"税率", L"累计应纳税额", L"累计已缴纳税额", L"当月个税（应补税额）", L"税后工资"};
    const wchar_t* lblEn[8] = {L"Cumulative Income", L"Cumulative Insurance", L"Taxable Income", L"Tax Rate", L"Cumulative Tax", L"Paid Tax", L"Tax Payable This Month", L"After-tax Salary"};
    const float startY = py + 304.0f, cw = (pw - 10.0f) * 0.5f, chh = 58.0f;
    for (int i = 0; i < 8; ++i) {
        const int col = i % 2, row = i / 2;
        const float x = px + col * (cw + 10.0f), y = startY + row * 66.0f;
        DarkRoundRect(g, x, y, cw, chh, 8.0f, Color(255, 39, 40, 46), Color(255, 35, 36, 42), Color(255, 70, 72, 82));
        float vfs = 14.5f;
        while (vfs > 10.0f && MeasureW(g, vals[i], vfs, 1) > cw - 20.0f) vfs -= 0.5f;
        TextIn(g, vals[i], RectF(x + 8.0f, y + 7.0f, cw - 16.0f, 22.0f), vfs, kCvOrange, 1, 1, 0);
        TextIn(g, UiIsEN() ? lblEn[i] : lblZh[i], RectF(x + 8.0f, y + 30.0f, cw - 16.0f, 18.0f), 11.0f, kCvDim, 0, 1, 0);
    }
}

void PaintUnit2(Graphics& g, St& s, int w, int h, int cx0, int tool) {
    const ConvToolDef& td = kConvTools[tool];
    const int base = max(0, min(s.convBase, td.n - 1));
    const float px = cx0 - 190.0f, py = 70.0f, pw = 380.0f;
    const float viewH = (float)h - py - 12.0f;
    DarkRoundRect(g, px, py, pw, viewH, 14.0f, Color(255, 44, 45, 50), Color(255, 39, 40, 45), kCvLine);
    // 基础单位
    {
        const float bx = px + 10.0f, by = py + 10.0f, bw = pw - 20.0f, bh = 78.0f;
        const bool focus = (s.convValueFocus == 0);
        const bool hot = (s.hotKey == 90) || (s.pressKey == 90);
        CvCardBg(g, bx, by, bw, bh, 10.0f, hot, focus);
        TextIn(g, Tr(L"基础单位", L"Base Unit"), RectF(bx + 16.0f, by + 10.0f, 130.0f, 18.0f), 12.5f, kCvOrange, 1, 0, 0);
        const ConvUnit& bu = td.units[base];
        TextIn(g, UnitName(bu.name), RectF(bx + 16.0f, by + 30.0f, bw - 190.0f, 30.0f), 18.0f, kCvText, 1, 0, 0);
        std::wstring bv = focus ? (s.convBuf + L"|") : ConvValueStr(tool, base, s.convBaseVal, base);
        float bfs = 25.0f;
        while (bfs > 13.0f && MeasureW(g, bv, bfs, 1) > 190.0f) bfs -= 1.5f;
        TextIn(g, bv, RectF(bx + bw - 212.0f, by + 8.0f, 198.0f, 36.0f), bfs, kCvText, 1, 2, 1);
        TextIn(g, bu.sym, RectF(bx + bw - 96.0f, by + 45.0f, 82.0f, 20.0f), 12.5f, kCvDim, 0, 2, 0);
    }
    Pen sep(Color(52, 255, 255, 255), 1.0f);
    g.DrawLine(&sep, px + 1.0f, py + 96.0f, px + pw - 1.0f, py + 96.0f);
    // 其余单位卡片
    const float cardTop = py + 104.0f;
    const float cardBottom = py + viewH - 10.0f;
    const float viewCardsH = cardBottom - cardTop;
    const int rows = (td.n - 1 + 1) / 2;
    const float rowPitch = 60.0f, chh = 54.0f, cw = (pw - 20.0f - 8.0f) * 0.5f;
    const float contentH = rows * rowPitch - 6.0f;
    const int maxScroll = max(0, (int)(contentH - viewCardsH));
    s.convScroll = max(0, min(s.convScroll, maxScroll));
    {
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(RectF(px + 1.0f, cardTop, pw - 2.0f, viewCardsH));
        int idx = 0;
        for (int i = 0; i < td.n; ++i) {
            if (i == base) continue;
            const int col = idx % 2, row = idx / 2;
            ++idx;
            const float x = px + 10.0f + col * (cw + 8.0f);
            const float y = cardTop + row * rowPitch - (float)s.convScroll;
            if (y + chh < cardTop - 2.0f || y > cardBottom + 2.0f) continue;
            const bool hot = (s.hotKey == 300 + i) || (s.pressKey == 300 + i);
            CvCardBg(g, x, y, cw, chh, 9.0f, hot, false);
            const std::wstring vs = ConvValueStr(tool, i, s.convBaseVal, base);
            float vfs = 15.0f;
            while (vfs > 10.5f && MeasureW(g, vs, vfs, 1) > cw - 20.0f) vfs -= 0.5f;
            TextIn(g, vs, RectF(x + 10.0f, y + 6.0f, cw - 20.0f, 22.0f), vfs, kCvText, 1, 2, 0);
            TextIn(g, UnitName(td.units[i].name), RectF(x + 10.0f, y + 28.0f, cw - 58.0f, 18.0f), 12.0f, kCvDim, 0, 0, 0);
            TextIn(g, td.units[i].sym, RectF(x + cw - 58.0f, y + 29.0f, 48.0f, 16.0f), 11.0f, Color(255, 126, 130, 142), 0, 2, 0);
        }
        g.SetClip(&oldRgn);
    }
    if (maxScroll > 0) {
        const float trackX = px + pw - 8.0f, trackY = cardTop + 4.0f, trackH = viewCardsH - 8.0f;
        FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Color(45, 255, 255, 255));
        const float thumbH = max(28.0f, trackH * viewCardsH / contentH);
        const float thumbY = trackY + (trackH - thumbH) * ((float)s.convScroll / (float)maxScroll);
        FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Color(150, 190, 193, 204));
    }
}

void PaintRadix2(Graphics& g, St& s, int cx0) {
    const float px = cx0 - 190.0f, py = 70.0f, pw = 380.0f;
    unsigned long long val = 0;
    if (!RadixParseStr(s.convRadixBuf, RadixBaseVal(s.convRadixBase), val)) val = 0;
    for (int i = 0; i < 4; ++i) {
        const float y = py + i * 50.0f;
        const bool sel = (i == s.convRadixBase);
        const bool hot = (s.hotKey == 500 + i);
        if (sel) DarkRoundRect(g, px, y, pw, 42.0f, 8.0f, Color(255, 49, 50, 57), Color(255, 43, 44, 50), kCvOrange);
        else DarkRoundRect(g, px, y, pw, 42.0f, 8.0f, hot ? Color(255, 49, 50, 57) : Color(255, 43, 44, 50),
                           Color(255, 39, 40, 46), hot ? Color(255, 112, 115, 126) : Color(255, 64, 66, 74));
        TextIn(g, RadixSelName(i), RectF(px + 18.0f, y, pw - 200.0f, 42.0f), 15.0f, sel ? kCvText : kCvDim, sel ? 1 : 0, 0, 1);
        std::wstring show = (sel && !s.convRadixBuf.empty()) ? s.convRadixBuf : RadixToString(val, i);
        if (show.empty()) show = L"0";
        float fs = 16.0f;
        while (fs > 11.0f && MeasureW(g, show, fs, 1) > 178.0f) fs -= 0.5f;
        TextIn(g, show, RectF(px + pw - 194.0f, y, 176.0f, 42.0f), fs, sel ? kCvText : kCvSub, 1, 2, 1);
    }
    const float tabsY = py + 206.0f, tabsH = 36.0f;
    DarkRoundRect(g, px, tabsY, pw, tabsH, 8.0f, Color(255, 35, 36, 41), Color(255, 33, 34, 39), Color(255, 56, 58, 66));
    for (int i = 0; i < 4; ++i) {
        const float tx = px + i * (pw * 0.25f) + 3.0f, tw = pw * 0.25f - 6.0f;
        const bool sel = (i == s.convRadixBase);
        const bool hot = (s.hotKey == 500 + i);
        if (sel) FillRound(g, tx, tabsY + 3.0f, tw, tabsH - 6.0f, 6.0f, Color(255, 61, 63, 71));
        else if (hot) FillRound(g, tx, tabsY + 3.0f, tw, tabsH - 6.0f, 6.0f, Color(255, 46, 47, 54));
        TextIn(g, RadixSelName(i), RectF(tx, tabsY - 1.0f, tw, tabsH), 12.5f, sel ? kCvText : kCvDim, sel ? 1 : 0, 1, 1);
    }
    const float kx = px + 19.0f, ky = py + 254.0f, keyW = 62.0f, colPitch = 70.0f, keyH = 58.0f, rowPitch = 66.0f;
    const int base = RadixBaseVal(s.convRadixBase);
    for (int idx = 0; idx < 16; ++idx) {
        const int col = idx % 4, row = idx / 4;
        const float x = kx + col * colPitch, y = ky + row * rowPitch;
        const bool enabled = (kRadixKeyVal[idx] < base);
        const bool hot = (s.hotKey == 510 + idx), pr = (s.pressKey == 510 + idx);
        Color top = enabled ? (pr ? Color(255, 73, 76, 86) : (hot ? Color(255, 66, 68, 78) : Color(255, 59, 61, 69))) : Color(255, 47, 49, 55);
        Color bot = enabled ? Color(255, 51, 53, 60) : Color(255, 43, 45, 51);
        Color bd = (hot && enabled) ? kCvOrange : Color(255, 76, 79, 90);
        Color tc = enabled ? kCvText : Color(255, 92, 95, 106);
        DarkRoundRect(g, x, y, keyW, keyH, 9.0f, top, bot, bd);
        TextIn(g, kRadixKeys[idx], RectF(x, y - 1.0f, keyW, keyH), 20.0f, tc, 1, 1, 1);
    }
    {
        const bool hot = s.hotKey == 526, pr = s.pressKey == 526;
        const float x = kx + 4 * colPitch, y = ky;
        DarkRoundRect(g, x, y, keyW, keyH, 9.0f, pr ? Color(255, 73, 76, 86) : Color(255, 59, 61, 69), Color(255, 51, 53, 60), hot ? kCvOrange : Color(255, 76, 79, 90));
        TextIn(g, L"⌫", RectF(x, y - 1.0f, keyW, keyH), 21.0f, kCvText, 1, 1, 1);
    }
    {
        const bool hot = s.hotKey == 527, pr = s.pressKey == 527;
        const float x = kx + 4 * colPitch, y = ky + rowPitch;
        const float chh = keyH + 2.0f * rowPitch;
        DarkRoundRect(g, x, y, keyW, chh, 9.0f, pr ? Color(255, 73, 76, 86) : Color(255, 59, 61, 69), Color(255, 51, 53, 60), hot ? kCvOrange : Color(255, 76, 79, 90));
        TextIn(g, Tr(L"清空", L"Clear"), RectF(x, y - 1.0f, keyW, chh), 15.0f, kCvText, 0, 1, 1);
    }
}

void PaintConvExpanded(Graphics& g, St& s, int w, int h) {
    DrawPanelBase(g, w, h, kCvTop, kCvBg, kCvOrange, 18.0f, 252, 250);
    // 标题栏
    {
        SolidBrush tb(kCvTop);
        FillRectF(g, &tb, 0, 0, (float)w, 48.0f);
        Separator(g, 0.0f, (float)w, 48.5f);
        TextIn(g, Tr(L"换算器", L"Converter"), RectF(0, 12.0f, (float)w, 24.0f), 16.5f, kCvText, 1, 1, 1);
        const float cx = (float)w - 24.0f, cy = 24.0f, r = 10.5f;
        const bool hot = s.hotKey == 900, pr = s.pressKey == 900;
        LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                              pr ? Color(255, 236, 120, 60) : (hot ? Color(255, 255, 158, 84) : Color(255, 255, 142, 62)),
                              pr ? Color(255, 214, 86, 36) : Color(255, 248, 106, 34));
        g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
        Pen xp(Color(255, 255, 255, 255), 2.2f);
        xp.SetStartCap(LineCapRound);
        xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, cx - 4.0f, cy - 4.0f, cx + 4.0f, cy + 4.0f);
        g.DrawLine(&xp, cx + 4.0f, cy - 4.0f, cx - 4.0f, cy + 4.0f);
    }
    // 主区域底色
    {
        SolidBrush mainBg(kCvBg);
        FillRectF(g, &mainBg, kCvSideW + 0.5f, 49.0f, (float)w - kCvSideW - 0.5f, (float)h - 49.0f);
    }
    // 左侧栏
    {
        SolidBrush sb(kCvSide);
        FillRectF(g, &sb, 0, 49.0f, kCvSideW, (float)h - 49.0f);
        Pen vsep(Color(48, 255, 255, 255), 1.0f);
        g.DrawLine(&vsep, kCvSideW + 0.5f, 49.0f, kCvSideW + 0.5f, (float)h);
        const int maxSc = ConvSideMaxScroll(h);
        s.convSideScroll = max(0, min(s.convSideScroll, maxSc));
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(RectF(0.0f, 49.0f, kCvSideW, (float)h - 49.0f));
        for (int i = 0; i < kConvToolCount; ++i) {
            const float y = kCvSideTop + kCvSideItemH * (float)i - (float)s.convSideScroll;
            if (y + kCvSideItemH < 49.0f || y > (float)h) continue;
            const bool cur = (i == s.convTool);
            const bool hot = (s.hotKey == 1000 + i) || (s.pressKey == 1000 + i);
            const float py = y + 6.0f;
            if (cur) {
                LinearGradientBrush b(PointF(12.0f, py), PointF(228.0f, py + 36.0f), Color(255, 250, 176, 48), Color(255, 240, 150, 24));
                GraphicsPath p;
                RoundPath(p, 12.0f, py, 216.0f, 36.0f, 10.0f);
                g.FillPath(&b, &p);
            } else if (hot) {
                FillRound(g, 12.0f, py, 216.0f, 36.0f, 10.0f, Color(255, 60, 62, 69));
            }
            const Color col = cur ? Color(255, 255, 255, 255) : Color(255, 172, 176, 186);
            DrawConvIcon(g, i, 34.0f, py + 18.0f, 18.0f, col);
            TextIn(g, ConvToolName(i), RectF(58.0f, py - 1.0f, 168.0f, 36.0f), 14.5f, col, cur ? 1 : 0, 0, 1);
        }
        g.SetClip(&oldRgn);
        if (maxSc > 0) {
            const float trackX = kCvSideW - 7.0f, trackY = 56.0f, trackH = (float)h - 66.0f;
            FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Color(40, 255, 255, 255));
            const float contentH = kConvToolCount * kCvSideItemH;
            const float thumbH = max(30.0f, trackH * trackH / contentH);
            const float thumbY = trackY + (trackH - thumbH) * ((float)s.convSideScroll / (float)maxSc);
            FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Color(150, 190, 193, 204));
        }
    }
    const float cx0 = CvCx(s);
    switch (s.convTool) {
    case kToolBasic: PaintBasicCalc2(g, s, (int)cx0); break;
    case kToolSci: PaintSciCalc(g, s, (int)cx0); break;
    case kToolFunc: PaintFuncCalc(g, s, (int)cx0); break;
    case kToolLoan: PaintLoan2(g, s, (int)cx0); break;
    case kToolTax: PaintTax2(g, s, (int)cx0); break;
    case kToolRadix: PaintRadix2(g, s, (int)cx0); break;
    default: PaintUnit2(g, s, w, h, (int)cx0, s.convTool); break;
    }
}

void PaintCalc(Graphics& g, St& s, int w, int h) {
    if (s.sizeLevel == 3) PaintConvExpanded(g, s, w, h);
    else PaintConvCards(g, s, w, h);
}

// ---------------------------------------------------------------- 便签（旧版，保留备用）
void PaintNoteOld(Graphics& g, St& s) {
    const int w = s.w, h = s.h;
    const Color accGlow(255, 255, 198, 118);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 250, 240, 224), accGlow, kRadius);

    FillCircle(g, 22.0f, 27.0f, 3.0f, Color(245, 232, 156, 40));
    TextIn(g, Tr(L"便签", L"Sticky Note"), RectF(31, 15, 90, 24), 13.0f, Color(225, 72, 62, 38), 0, 0, 0);

    // 清空按钮
    bool hot = s.hotKey == 0, pr = s.pressKey == 0;
    if (hot || pr) FillRound(g, (float)w - 58.0f, 13.0f, 42.0f, 24.0f, 12.0f,
                             pr ? Color(150, 220, 226, 244) : Color(205, 255, 255, 255));
    TextIn(g, Tr(L"清空", L"Clear"), RectF((float)w - 58.0f, 12.0f, 42.0f, 24.0f), 12.0f,
           hot ? Color(255, 216, 70, 82) : Color(205, 106, 100, 104), 0, 1, 1);

    // 输入区底板（子 EDIT 背景色与它一致 RGB(236,240,248)）
    FillRound(g, 12.0f, 40.0f, (float)w - 24.0f, (float)h - 52.0f, 12.0f, Color(255, 236, 240, 248));
    StrokeRound(g, 12.5f, 40.5f, (float)w - 25.0f, (float)h - 53.0f, 12.0f, Color(74, 64, 80, 122));
}
// ================================================================ 待办（To do：小 / 中 / 大 / 展开）
void TodoEnsure(St& s) {
    if (s.todoLoaded) return;
    s.todoLoaded = true;
    s.todoLists.clear();
    s.todoLists.push_back({ Tr(L"日常计划", L"Daily Plan"), { { L"1111", false } } });
    s.todoLists.push_back({ Tr(L"工作计划", L"Work Plan"), {} });
    s.todoLists.push_back({ Tr(L"新建列表", L"New List"), {} });
    s.todoList = 0;
    const std::wstring path = g_cfgDir + L"todo.txt";
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return;
    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0 || sz > 500000) { fclose(f); return; }
    std::string u((size_t)sz, '\0');
    const size_t rd = fread(&u[0], 1, (size_t)sz, f);
    fclose(f);
    u.resize(rd);
    size_t off = 0;
    if (u.size() >= 3 && (unsigned char)u[0] == 0xEF && (unsigned char)u[1] == 0xBB && (unsigned char)u[2] == 0xBF) off = 3;
    std::vector<TodoList> lists;
    size_t i = off;
    while (i < u.size()) {
        size_t e = u.find('\n', i);
        if (e == std::string::npos) e = u.size();
        std::string line = u.substr(i, e - i);
        i = e + 1;
        while (!line.empty() && (line.back() == '\r')) line.pop_back();
        if (line.size() >= 3 && line[0] == 'L' && line[1] == ':') {
            lists.push_back({ Utf8ToWide(line.substr(2)), {} });
        } else if (line.size() >= 4 && line[0] == 'T' && line[1] == ':' && (line[2] == '0' || line[2] == '1') && line[3] == '|' && !lists.empty()) {
            TodoItem it;
            it.done = (line[2] == '1');
            std::string rest = line.substr(4);
            if (!rest.empty() && rest[0] == '@') {
                const size_t b1 = rest.find('|', 1);
                const size_t b2 = (b1 == std::string::npos) ? std::string::npos : rest.find('|', b1 + 1);
                if (b1 != std::string::npos && b2 != std::string::npos) {
                    it.remindAt = _strtoi64(rest.substr(1, b1 - 1).c_str(), nullptr, 10);
                    it.reminded = (b1 + 1 < b2 && rest[b1 + 1] == '1');
                    rest = rest.substr(b2 + 1);
                }
            }
            it.text = Utf8ToWide(rest);
            lists.back().items.push_back(it);
        }
    }
    if (!lists.empty()) {
        s.todoLists = lists;
        if (s.todoList >= (int)s.todoLists.size()) s.todoList = 0;
    }
}

void SaveTodoData(St& s) {
    if (s.id != kNote || !s.todoLoaded || g_cfgDir.empty()) return;
    const std::wstring path = g_cfgDir + L"todo.txt";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    fwrite("\xEF\xBB\xBF", 1, 3, f);
    for (const TodoList& L : s.todoLists) {
        const std::string ln = "L:" + WideToUtf8(L.name) + "\n";
        fwrite(ln.data(), 1, ln.size(), f);
        for (const TodoItem& it : L.items) {
            std::string tn = std::string("T:") + (it.done ? "1|" : "0|");
            if (it.remindAt > 0) tn += "@" + std::to_string(it.remindAt) + "|" + (it.reminded ? "1" : "0") + "|";
            tn += WideToUtf8(it.text) + "\n";
            fwrite(tn.data(), 1, tn.size(), f);
        }
    }
    fclose(f);
}

void LoadTodoData(St& s) { TodoEnsure(s); }

// ---------------- 待办：定时提醒（可选）与删除列表 ----------------
std::wstring TodoTrim(const std::wstring& in) {
    size_t a = 0, b = in.size();
    while (a < b && (in[a] == L' ' || in[a] == L'\t' || in[a] == L'\r' || in[a] == L'\n' || in[a] == 0x3000)) ++a;
    while (b > a && (in[b - 1] == L' ' || in[b - 1] == L'\t' || in[b - 1] == L'\r' || in[b - 1] == L'\n' || in[b - 1] == 0x3000)) --b;
    return in.substr(a, b - a);
}

std::wstring TodoFmtRemind(long long ts, bool full = false) {
    if (ts <= 0) return L"";
    time_t t = (time_t)ts;
    tm lt = {}, nt = {};
    localtime_s(&lt, &t);
    time_t nowT = time(nullptr);
    localtime_s(&nt, &nowT);
    wchar_t b[40] = {};
    if (full || lt.tm_year != nt.tm_year) swprintf(b, 40, L"%04d-%02d-%02d %02d:%02d", lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    else if (lt.tm_yday != nt.tm_yday) swprintf(b, 40, L"%02d-%02d %02d:%02d", lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
    else swprintf(b, 40, L"%02d:%02d", lt.tm_hour, lt.tm_min);
    return b;
}

bool TodoParseRemind(const std::wstring& in, long long& out) {
    out = 0;
    std::wstring s = TodoTrim(in);
    if (s.empty()) return true;   // 留空 = 不定时
    for (wchar_t& c : s) {
        if (c == L'：') c = L':';
        else if (c == L'／' || c == L'．') c = L'/';
        else if (c == 0x3000) c = L' ';
    }
    // 拆分日期部分与时间部分
    std::wstring datePart, timePart;
    const size_t sp = s.find(L' ');
    if (sp == std::wstring::npos) timePart = s;
    else { datePart = s.substr(0, sp); timePart = TodoTrim(s.substr(sp + 1)); }
    // 解析 HH:MM
    auto parseHM = [](const std::wstring& t, int& h, int& m) -> bool {
        if (t.empty()) return false;
        int a[3] = {0, 0, 0}, cnt = 0;
        size_t i = 0;
        while (i < t.size()) {
            if (t[i] >= L'0' && t[i] <= L'9') {
                int v = 0, digits = 0;
                while (i < t.size() && t[i] >= L'0' && t[i] <= L'9' && digits < 4) { v = v * 10 + (t[i] - L'0'); ++i; ++digits; }
                if (cnt >= 3) return false;
                a[cnt++] = v;
            } else if (t[i] == L':' && cnt == 1) ++i;
            else if (t[i] == L'-' || t[i] == L'/' || t[i] == L'.') return false;
            else return false;
        }
        if (cnt != 2) return false;
        h = a[0]; m = a[1];
        return h >= 0 && h <= 23 && m >= 0 && m <= 59;
    };
    int hh = 0, mm = 0;
    if (!parseHM(timePart, hh, mm)) return false;
    time_t nowT = time(nullptr);
    tm base = {};
    localtime_s(&base, &nowT);
    tm tt = base;
    if (!datePart.empty()) {
        std::vector<int> nums;
        for (size_t i = 0; i < datePart.size();) {
            if (datePart[i] >= L'0' && datePart[i] <= L'9') {
                int v = 0;
                while (i < datePart.size() && datePart[i] >= L'0' && datePart[i] <= L'9') { v = v * 10 + (datePart[i] - L'0'); ++i; }
                nums.push_back(v);
            } else if (datePart[i] == L'-' || datePart[i] == L'/' || datePart[i] == L'.') ++i;
            else return false;
        }
        if (nums.size() == 2) {   // MM-DD
            tt.tm_year = base.tm_year; tt.tm_mon = nums[0] - 1; tt.tm_mday = nums[1];
        } else if (nums.size() == 3) {
            tt.tm_year = nums[0] - 1900; tt.tm_mon = nums[1] - 1; tt.tm_mday = nums[2];
        } else return false;
    }
    tt.tm_hour = hh; tt.tm_min = mm; tt.tm_sec = 0; tt.tm_isdst = -1;
    time_t cand = mktime(&tt);
    if (cand == (time_t)-1) return false;
    tm chk = {};
    localtime_s(&chk, &cand);
    if (chk.tm_hour != hh || chk.tm_min != mm || chk.tm_mon != tt.tm_mon || chk.tm_mday != tt.tm_mday) return false;   // 如 2 月 30 日被归一化
    if (datePart.empty() && cand <= nowT) {   // 只填 HH:MM 且今天已过：安排到明天
        tt.tm_mday += 1; tt.tm_isdst = -1;
        cand = mktime(&tt);
        if (cand == (time_t)-1) return false;
    }
    out = (long long)cand;
    return true;
}

// ---------------- 待办：时间选择弹窗面板（圆角卡片 + 日历 + 时间步进器） ----------------
const float kTpW = 396.0f, kTpH = 456.0f;

int TpDaysInMonth(int y, int m) {
    static const int dim[12] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    if (m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0)) return 29;
    return dim[max(0, min(11, m - 1))];
}

int TpWeekday(int y, int m, int d) {
    tm t = {};
    t.tm_year = y - 1900; t.tm_mon = m - 1; t.tm_mday = d; t.tm_hour = 12;
    mktime(&t);
    return t.tm_wday;
}

struct TodoTimePanelState {
    HWND hwnd = nullptr;
    int y = 0, m = 1, d = 1, hour = 0, minute = 0;
    int viewY = 0, viewM = 1;
    bool noTime = false, hadReminder = false, done = false, ok = false, seenActive = false;
    long long resultTs = 0;
    int hot = 0;
};
TodoTimePanelState* g_todoPanel = nullptr;

struct TpDate { int y, m, d; };
TpDate TpCellDate(const TodoTimePanelState& st, int idx) {
    tm t = {};
    t.tm_year = st.viewY - 1900; t.tm_mon = st.viewM - 1; t.tm_mday = 1; t.tm_hour = 12;
    mktime(&t);
    const int firstW = t.tm_wday;
    tm c = {};
    c.tm_year = st.viewY - 1900; c.tm_mon = st.viewM - 1; c.tm_mday = 1 - firstW + idx; c.tm_hour = 12;
    mktime(&c);
    return { c.tm_year + 1900, c.tm_mon + 1, c.tm_mday };
}

static bool TpIn(float x, float y, float rx, float ry, float rw, float rh) { return x >= rx && x <= rx + rw && y >= ry && y <= ry + rh; }
int TodoTimePanelHit(const TodoTimePanelState& st, float x, float y) {
    const float W = kTpW;
    if (x >= W - 48.0f && x < W - 10.0f && y >= 10.0f && y < 48.0f) return 43;   // 右上角 ×
    for (int i = 0; i < 4; ++i)
        if (TpIn(x, y, 24.0f + 88.0f * i, 64.0f, 80.0f, 32.0f)) return 10 + i;   // 今天/明天/后天/不定时
    if (TpIn(x, y, 30.0f, 110.0f, 34.0f, 30.0f)) return 20;   // 上个月
    if (TpIn(x, y, W - 64.0f, 110.0f, 34.0f, 30.0f)) return 21;   // 下个月
    const float x0 = 28.0f, colW = (W - 56.0f) / 7.0f, yy0 = 164.0f, cellH = 27.0f;
    if (x >= x0 && x < x0 + colW * 7.0f && y >= yy0 && y < yy0 + cellH * 6.0f) {
        const int col = (int)((x - x0) / colW), row = (int)((y - yy0) / cellH);
        return 100 + row * 7 + col;
    }
    if (TpIn(x, y, 90.0f, 346.0f, 36.0f, 38.0f)) return 30;   // 小时 -
    if (TpIn(x, y, 168.0f, 346.0f, 36.0f, 38.0f)) return 31;  // 小时 +
    if (TpIn(x, y, 224.0f, 346.0f, 36.0f, 38.0f)) return 32;  // 分钟 -
    if (TpIn(x, y, 302.0f, 346.0f, 36.0f, 38.0f)) return 33;  // 分钟 +
    if (st.hadReminder && TpIn(x, y, 20.0f, 404.0f, 104.0f, 38.0f)) return 40;   // 清除定时
    if (TpIn(x, y, W - 206.0f, 404.0f, 86.0f, 38.0f)) return 41;   // 取消
    if (TpIn(x, y, W - 112.0f, 404.0f, 92.0f, 38.0f)) return 42;   // 确定
    return -1;
}

void PaintTodoTimePanel(HWND h, const TodoTimePanelState& st) {
    const int W = (int)kTpW, H = (int)kTpH;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && mem) {
        HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
        {
            Gdiplus::Bitmap gb(W, H, PixelFormat32bppPARGB);
            Graphics g(&gb);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetTextRenderingHint(TextRenderingHintAntiAlias);
            g.Clear(Color(0, 0, 0, 0));
            // 卡片底与阴影
            FillRound(g, 2.0f, 4.0f, kTpW - 4.0f, kTpH - 8.0f, 18.0f, Color(34, 20, 24, 40));
            FillRound(g, 0.0f, 0.0f, kTpW, kTpH - 6.0f, 18.0f, Color(252, 255, 255, 255));
            StrokeRound(g, 0.5f, 0.5f, kTpW - 1.0f, kTpH - 7.0f, 18.0f, Color(95, 208, 214, 226));
            const Color ink(255, 38, 42, 52), sub(255, 128, 134, 146), blue(255, 64, 124, 236);
            // 标题 / 副标题
            TextIn(g, Tr(L"设置定时提醒", L"Set Reminder"), RectF(24.0f, 12.0f, 280.0f, 30.0f), 17.0f, ink, 1, 0, 1);
            TextIn(g, Tr(L"定时为可选项，不设置也能正常添加待办", L"Timing is optional - to-dos work fine without it"),
                   RectF(24.0f, 40.0f, 320.0f, 20.0f), 11.5f, sub, 0, 0, 1);
            // 右上角关闭 ×
            {
                const bool hot = (st.hot == 43);
                const float cx = kTpW - 28.0f, cy = 26.0f;
                if (hot) FillCircle(g, cx, cy, 13.0f, Color(255, 244, 228, 230));
                Pen xp(hot ? Color(255, 224, 64, 72) : Color(170, 156, 162, 174), 1.7f);
                xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
                g.DrawLine(&xp, cx - 4.5f, cy - 4.5f, cx + 4.5f, cy + 4.5f);
                g.DrawLine(&xp, cx + 4.5f, cy - 4.5f, cx - 4.5f, cy + 4.5f);
            }
            // 快捷日期：今天 / 明天 / 后天 / 不定时
            {
                time_t nowT = time(nullptr);
                tm nt = {};
                localtime_s(&nt, &nowT);
                const wchar_t* labels[4] = { Tr(L"今天", L"Today"), Tr(L"明天", L"Tomorrow"), Tr(L"后天", L"Day After"), Tr(L"不定时", L"No Time") };
                for (int i = 0; i < 4; ++i) {
                    time_t dT = nowT + (time_t)i * 86400;
                    tm dt = {};
                    localtime_s(&dt, &dT);
                    const bool chosen = (i == 3) ? st.noTime : (!st.noTime && st.y == dt.tm_year + 1900 && st.m == dt.tm_mon + 1 && st.d == dt.tm_mday);
                    const bool hot = (st.hot == 10 + i);
                    const float x = 24.0f + 88.0f * i, y = 64.0f;
                    if (chosen) FillRound(g, x, y, 80.0f, 32.0f, 16.0f, blue);
                    else FillRound(g, x, y, 80.0f, 32.0f, 16.0f, hot ? Color(255, 224, 233, 252) : Color(255, 243, 245, 249));
                    TextIn(g, labels[i], RectF(x, y - 1.0f, 80.0f, 32.0f), 12.5f, chosen ? Color(255, 255, 255, 255) : Color(255, 76, 82, 96), chosen ? 1 : 0, 1, 1);
                }
            }
            // 日历底板
            FillRound(g, 20.0f, 104.0f, kTpW - 40.0f, 232.0f, 13.0f, Color(255, 247, 248, 251));
            StrokeRound(g, 20.5f, 104.5f, kTpW - 41.0f, 231.0f, 13.0f, Color(110, 230, 233, 240));
            // 月份切换
            {
                static const wchar_t* kMonEn[12] = { L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec" };
                wchar_t mt[40] = {};
                if (UiIsEN()) swprintf(mt, 40, L"%ls %d", kMonEn[max(0, min(11, st.viewM - 1))], st.viewY);
                else swprintf(mt, 40, L"%d年%d月", st.viewY, st.viewM);
                auto chevron = [&](float bx, float by, bool left, bool hot) {
                    if (hot) FillRound(g, bx, by, 34.0f, 30.0f, 8.0f, Color(255, 226, 235, 252));
                    Pen cp(hot ? blue : Color(255, 96, 102, 116), 1.8f);
                    cp.SetStartCap(LineCapRound); cp.SetEndCap(LineCapRound);
                    const float cx = bx + 17.0f, cy = by + 15.0f;
                    if (left) { g.DrawLine(&cp, cx + 2.5f, cy - 4.5f, cx - 2.5f, cy); g.DrawLine(&cp, cx - 2.5f, cy, cx + 2.5f, cy + 4.5f); }
                    else { g.DrawLine(&cp, cx - 2.5f, cy - 4.5f, cx + 2.5f, cy); g.DrawLine(&cp, cx + 2.5f, cy, cx - 2.5f, cy + 4.5f); }
                };
                chevron(30.0f, 110.0f, true, st.hot == 20);
                chevron(kTpW - 64.0f, 110.0f, false, st.hot == 21);
                TextIn(g, mt, RectF(64.0f, 110.0f, kTpW - 128.0f, 30.0f), 14.5f, ink, 1, 1, 1);
            }
            // 星期表头
            {
                const float x0 = 28.0f, colW = (kTpW - 56.0f) / 7.0f;
                const wchar_t* wk[7] = { L"Su", L"Mo", L"Tu", L"We", L"Th", L"Fr", L"Sa" };
                for (int c = 0; c < 7; ++c) {
                    if (UiIsEN()) TextIn(g, wk[c], RectF(x0 + colW * c, 140.0f, colW, 20.0f), 11.5f, sub, 0, 1, 1);
                    else {
                        wchar_t s[2] = { L"日一二三四五六"[c], 0 };
                        TextIn(g, s, RectF(x0 + colW * c, 140.0f, colW, 20.0f), 11.5f, sub, 0, 1, 1);
                    }
                }
            }
            // 日期网格
            {
                const float x0 = 28.0f, colW = (kTpW - 56.0f) / 7.0f, y0 = 164.0f, cellH = 27.0f;
                time_t nowT = time(nullptr);
                tm nt = {};
                localtime_s(&nt, &nowT);
                const int ty = nt.tm_year + 1900, tm_ = nt.tm_mon + 1, td = nt.tm_mday;
                for (int idx = 0; idx < 42; ++idx) {
                    const int r = idx / 7, c = idx % 7;
                    const TpDate dt = TpCellDate(st, idx);
                    const float cx = x0 + colW * c, cy = y0 + cellH * r;
                    const bool thisMonth = (dt.y == st.viewY && dt.m == st.viewM);
                    const bool sel = (!st.noTime && dt.y == st.y && dt.m == st.m && dt.d == st.d);
                    const bool today = (dt.y == ty && dt.m == tm_ && dt.d == td);
                    const bool hot = (st.hot == 100 + idx);
                    if (hot && !sel) FillRound(g, cx + 5.0f, cy + 1.0f, colW - 10.0f, cellH - 2.0f, 8.0f, Color(255, 228, 236, 253));
                    if (sel) FillRound(g, cx + colW * 0.5f - 14.0f, cy + 0.5f, 28.0f, cellH - 1.5f, 9.0f, blue);
                    else if (today) StrokeRound(g, cx + colW * 0.5f - 13.5f, cy + 1.0f, 27.0f, cellH - 2.0f, 9.0f, Color(150, 64, 124, 236));
                    wchar_t db[8] = {};
                    swprintf(db, 8, L"%d", dt.d);
                    Color tc = sel ? Color(255, 255, 255, 255) : (today ? blue : (thisMonth ? ink : Color(255, 190, 194, 202)));
                    TextIn(g, db, RectF(cx, cy, colW, cellH), 13.0f, tc, (sel || today) ? 1 : 0, 1, 1);
                }
            }
            // 时间步进器
            {
                const Color dig = st.noTime ? Color(255, 150, 154, 164) : ink;
                TextIn(g, Tr(L"时间", L"Time"), RectF(26.0f, 348.0f, 60.0f, 32.0f), 13.0f, sub, 0, 0, 1);
                auto stepBtn = [&](float x, const wchar_t* sym, int key) {
                    const float y = 346.0f, s = 32.0f;
                    const bool hot = (st.hot == key);
                    FillRound(g, x, y, s, s, 9.0f, hot ? Color(255, 220, 231, 252) : Color(255, 241, 243, 247));
                    Pen p(hot ? blue : Color(255, 92, 98, 112), 1.8f);
                    p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
                    const float cx = x + s * 0.5f, cy = y + s * 0.5f;
                    g.DrawLine(&p, cx - 4.5f, cy, cx + 4.5f, cy);
                    if (sym[0] == L'+') g.DrawLine(&p, cx, cy - 4.5f, cx, cy + 4.5f);
                };
                stepBtn(90.0f, L"-", 30);
                stepBtn(168.0f, L"+", 31);
                stepBtn(224.0f, L"-", 32);
                stepBtn(302.0f, L"+", 33);
                wchar_t hb[8] = {}, mb[8] = {};
                swprintf(hb, 8, L"%02d", st.hour);
                swprintf(mb, 8, L"%02d", st.minute);
                TextIn(g, hb, RectF(126.0f, 346.0f, 42.0f, 32.0f), 23.0f, dig, 1, 1, 1);
                TextIn(g, L":", RectF(198.0f, 342.0f, 24.0f, 38.0f), 25.0f, st.noTime ? dig : sub, 1, 1, 1);
                TextIn(g, mb, RectF(260.0f, 346.0f, 42.0f, 32.0f), 23.0f, dig, 1, 1, 1);
                if (st.noTime) TextIn(g, Tr(L"未启用定时", L"Reminder off"), RectF(334.0f - 2.0f, 346.0f, 44.0f, 32.0f), 1.0f, Color(0, 0, 0, 0), 0, 0, 1);   // 占位
            }
            // 底部按钮
            {
                if (st.hadReminder) {
                    const bool hot = (st.hot == 40);
                    TextIn(g, Tr(L"清除定时", L"Clear"), RectF(24.0f, 404.0f, 98.0f, 38.0f), 13.0f, hot ? Color(255, 224, 64, 72) : Color(255, 122, 128, 140), 0, 0, 1);
                } else {
                    TextIn(g, Tr(L"可不设置定时", L"Optional"), RectF(24.0f, 404.0f, 110.0f, 38.0f), 12.0f, Color(255, 156, 160, 170), 0, 0, 1);
                }
                // 取消
                {
                    const bool hot = (st.hot == 41);
                    const float x = kTpW - 206.0f, y = 404.0f, w = 86.0f, h = 38.0f;
                    FillRound(g, x, y, w, h, 11.0f, hot ? Color(255, 235, 237, 242) : Color(255, 244, 245, 248));
                    StrokeRound(g, x + 0.5f, y + 0.5f, w - 1.0f, h - 1.0f, 11.0f, Color(90, 214, 218, 226));
                    TextIn(g, Tr(L"取消", L"Cancel"), RectF(x, y - 1.0f, w, h), 13.5f, Color(255, 78, 84, 98), 0, 1, 1);
                }
                // 确定
                {
                    const bool hot = (st.hot == 42);
                    const float x = kTpW - 112.0f, y = 404.0f, w = 92.0f, h = 38.0f;
                    LinearGradientBrush b(PointF(x, y), PointF(x, y + h),
                                          hot ? Color(255, 86, 142, 248) : Color(255, 70, 128, 242),
                                          hot ? Color(255, 52, 104, 226) : Color(255, 46, 96, 218));
                    GraphicsPath p;
                    RoundPath(p, x, y, w, h, 11.0f);
                    g.FillPath(&b, &p);
                    TextIn(g, Tr(L"确定", L"OK"), RectF(x, y - 1.0f, w, h), 14.0f, Color(255, 255, 255, 255), 1, 1, 1);
                }
            }
            BitmapData bd = {};
            Rect lockRc(0, 0, W, H);
            if (gb.LockBits(&lockRc, ImageLockModeRead, PixelFormat32bppPARGB, &bd) == Ok) {
                unsigned char* dst = (unsigned char*)bits;
                for (int y = 0; y < H; ++y)
                    memcpy(dst + (size_t)y * W * 4, (unsigned char*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)W * 4);
                gb.UnlockBits(&bd);
            }
        }
        POINT ptSrc = {0, 0};
        SIZE sz = {W, H};
        BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
        UpdateLayeredWindow(h, screen, nullptr, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);
        SelectObject(mem, old);
    }
    if (bmp) DeleteObject(bmp);
    if (mem) DeleteDC(mem);
    if (screen) ReleaseDC(nullptr, screen);
}

void TodoTimePanelCommit(TodoTimePanelState& st, bool clear) {
    if (clear) { st.resultTs = 0; st.ok = true; st.done = true; return; }
    if (st.noTime) { st.resultTs = 0; st.ok = true; st.done = true; return; }
    tm t = {};
    t.tm_year = st.y - 1900; t.tm_mon = st.m - 1; t.tm_mday = st.d;
    t.tm_hour = st.hour; t.tm_min = st.minute; t.tm_sec = 0; t.tm_isdst = -1;
    time_t cand = mktime(&t);
    if (cand == (time_t)-1) cand = time(nullptr);
    st.resultTs = (long long)cand;
    st.ok = true;
    st.done = true;
}

LRESULT CALLBACK TodoTimePanelProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    TodoTimePanelState* st = g_todoPanel;
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (!st) break;
        const int key = TodoTimePanelHit(*st, (float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp));
        if (key != st->hot) {
            st->hot = key;
            SetCursor(key >= 0 ? LoadCursorW(nullptr, IDC_HAND) : LoadCursorW(nullptr, IDC_ARROW));
            PaintTodoTimePanel(h, *st);
        }
        return 0;
    }
    case WM_SETCURSOR: {
        if (st && LOWORD(lp) == HTCLIENT) {
            SetCursor(st->hot >= 0 ? LoadCursorW(nullptr, IDC_HAND) : LoadCursorW(nullptr, IDC_ARROW));
            return TRUE;
        }
        break;
    }
    case WM_LBUTTONDOWN: {
        if (!st) break;
        const int key = TodoTimePanelHit(*st, (float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp));
        if (key < 0) break;
        if (key == 43 || key == 41) { DestroyWindow(h); return 0; }
        if (key == 40) { TodoTimePanelCommit(*st, true); DestroyWindow(h); return 0; }
        if (key == 42) { TodoTimePanelCommit(*st, false); DestroyWindow(h); return 0; }
        if (key >= 10 && key <= 13) {
            const int qi = key - 10;
            if (qi == 3) {
                st->noTime = true;
            } else {
                time_t nowT = time(nullptr);
                time_t dT = nowT + (time_t)qi * 86400;
                tm dt = {};
                localtime_s(&dt, &dT);
                st->y = dt.tm_year + 1900; st->m = dt.tm_mon + 1; st->d = dt.tm_mday;
                st->viewY = st->y; st->viewM = st->m;
                st->noTime = false;
            }
        } else if (key == 20 || key == 21) {
            if (key == 20) { if (--st->viewM < 1) { st->viewM = 12; --st->viewY; } }
            else { if (++st->viewM > 12) { st->viewM = 1; ++st->viewY; } }
        } else if (key >= 100 && key < 142) {
            const TpDate dt = TpCellDate(*st, key - 100);
            st->y = dt.y; st->m = dt.m; st->d = dt.d;
            st->viewY = dt.y; st->viewM = dt.m;
            st->noTime = false;
        } else if (key >= 30 && key <= 33) {
            st->noTime = false;
            if (key == 30 || key == 31) st->hour = (st->hour + (key == 31 ? 1 : 23)) % 24;
            else {
                int total = st->hour * 60 + st->minute + (key == 33 ? 5 : -5);
                total = (total % 1440 + 1440) % 1440;
                st->hour = total / 60; st->minute = total % 60;
            }
        }
        st->hot = TodoTimePanelHit(*st, (float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp));
        PaintTodoTimePanel(h, *st);
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE) { if (st) st->seenActive = true; }
        else if (st && st->seenActive) { DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        if (st) st->done = true;
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// 返回 true 表示已确认（out=0 表示不定时/清除定时）；false 表示取消
bool PromptTodoRemind(HWND owner, long long cur, long long& out) {
    static bool reg = false;
    if (!reg) {
        reg = true;
        WNDCLASSW wc = {};
        wc.lpfnWndProc = TodoTimePanelProc;
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"WmTodoTimePanel";
        RegisterClassW(&wc);
    }
    TodoTimePanelState st;
    st.hadReminder = (cur > 0);
    st.noTime = false;
    if (cur > 0) {
        time_t t = (time_t)cur;
        tm lt = {};
        localtime_s(&lt, &t);
        st.y = lt.tm_year + 1900; st.m = lt.tm_mon + 1; st.d = lt.tm_mday;
        st.hour = lt.tm_hour; st.minute = lt.tm_min;
    } else {
        // 新提醒默认给出最近的下一个 5 分钟整点（约 30 分钟后），可点「不定时」或「清除定时」
        time_t t = time(nullptr) + 30 * 60;
        tm lt = {};
        localtime_s(&lt, &t);
        lt.tm_min = ((lt.tm_min + 4) / 5) * 5;
        if (lt.tm_min >= 60) { lt.tm_min -= 60; lt.tm_hour += 1; }
        time_t norm = mktime(&lt);
        localtime_s(&lt, &norm);
        st.y = lt.tm_year + 1900; st.m = lt.tm_mon + 1; st.d = lt.tm_mday;
        st.hour = lt.tm_hour; st.minute = lt.tm_min;
    }
    st.viewY = st.y; st.viewM = st.m;
    RECT wa = {0, 0, 1920, 1080};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    POINT cp = {};
    GetCursorPos(&cp);
    int x = cp.x - (int)kTpW / 2;
    int y = cp.y - (int)kTpH - 14;
    if (y < wa.top + 8) y = cp.y + 18;
    x = max((int)wa.left + 8, min((int)wa.right - (int)kTpW - 8, x));
    y = max((int)wa.top + 8, min((int)wa.bottom - (int)kTpH - 8, y));
    g_todoPanel = &st;
    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW, L"WmTodoTimePanel", L"", WS_POPUP,
                             x, y, (int)kTpW, (int)kTpH, owner, nullptr, g_inst, nullptr);
    if (!h) { g_todoPanel = nullptr; return false; }
    st.hwnd = h;
    PaintTodoTimePanel(h, st);
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(h);
    MSG m;
    while (!st.done && IsWindow(h)) {
        const BOOL r = GetMessageW(&m, nullptr, 0, 0);
        if (r <= 0) {
            if (r == 0) PostQuitMessage((int)m.wParam);
            break;
        }
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (IsWindow(h)) DestroyWindow(h);
    g_todoPanel = nullptr;
    if (!st.ok) return false;
    out = st.resultTs;
    return true;
}

void ShowTodoReminderToast(const std::wstring& listName, const std::wstring& text, long long when) {
    struct ToastData { std::wstring list, text, time; };
    static ToastData g_td;
    g_td.list = listName; g_td.text = text; g_td.time = TodoFmtRemind(when);
    const int W = 380, H = 116;
    auto paint = [&](HWND h) {
        HDC screen = GetDC(nullptr);
        HDC mem = CreateCompatibleDC(screen);
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = W;
        bi.bmiHeader.biHeight = -H;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* bits = nullptr;
        HBITMAP bmp = CreateDIBSection(screen, (BITMAPINFO*)&bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (bmp && mem) {
            HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
            {
                Gdiplus::Bitmap gb(W, H, PixelFormat32bppPARGB);
                Graphics g(&gb);
                g.SetSmoothingMode(SmoothingModeAntiAlias);
                g.SetTextRenderingHint(TextRenderingHintAntiAlias);
                g.Clear(Color(0, 0, 0, 0));
                FillRound(g, 2.0f, 4.0f, (float)W - 4.0f, (float)H - 8.0f, 15.0f, Color(250, 255, 255, 255));
                StrokeRound(g, 2.5f, 4.5f, (float)W - 5.0f, (float)H - 9.0f, 15.0f, Color(110, 206, 214, 228));
                // 左侧蓝色时钟图标
                const float cx = 30.0f, cy = 34.0f;
                SolidBrush blue(Color(255, 60, 124, 236));
                g.FillEllipse(&blue, cx - 13.0f, cy - 13.0f, 26.0f, 26.0f);
                Pen wp(Color(255, 255, 255, 255), 2.0f);
                wp.SetStartCap(LineCapRound); wp.SetEndCap(LineCapRound);
                g.DrawLine(&wp, cx, cy, cx, cy - 7.0f);
                g.DrawLine(&wp, cx, cy, cx + 5.6f, cy + 3.0f);
                const std::wstring title = (UiIsEN() ? L"To-do Reminder" : L"待办提醒") + (g_td.list.empty() ? L"" : L" · " + g_td.list);
                TextIn(g, title, RectF(52.0f, 16.0f, 230.0f, 34.0f), 13.5f, Color(255, 52, 106, 208), 1, 0, 1);
                TextIn(g, g_td.time, RectF(280.0f, 16.0f, 80.0f, 34.0f), 12.5f, Color(255, 128, 134, 146), 0, 2, 1);
                std::wstring body = g_td.text;
                if (MeasureW(g, body, 15.5f, 0) > 332.0f) {
                    while (body.size() > 1 && MeasureW(g, body + L"…", 15.5f, 0) > 332.0f) body.pop_back();
                    body += L"…";
                }
                TextIn(g, body, RectF(24.0f, 50.0f, 334.0f, 36.0f), 15.5f, Color(255, 40, 44, 54), 1, 0, 1);
                TextIn(g, Tr(L"点击关闭", L"Click to dismiss"), RectF(252.0f, 84.0f, 106.0f, 20.0f), 10.5f, Color(170, 130, 136, 148), 0, 2, 1);
                BitmapData bd = {};
                Rect lockRc(0, 0, W, H);
                if (gb.LockBits(&lockRc, ImageLockModeRead, PixelFormat32bppPARGB, &bd) == Ok) {
                    unsigned char* dst = (unsigned char*)bits;
                    for (int y = 0; y < H; ++y)
                        memcpy(dst + (size_t)y * W * 4, (unsigned char*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)W * 4);
                    gb.UnlockBits(&bd);
                }
            }
            POINT ptSrc = {0, 0};
            SIZE sz = {W, H};
            BLENDFUNCTION bf = {AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
            UpdateLayeredWindow(h, screen, nullptr, &sz, mem, &ptSrc, 0, &bf, ULW_ALPHA);
            SelectObject(mem, old);
        }
        if (bmp) DeleteObject(bmp);
        if (mem) DeleteDC(mem);
        if (screen) ReleaseDC(nullptr, screen);
    };
    static HWND g_toast = nullptr;
    if (g_toast && IsWindow(g_toast)) DestroyWindow(g_toast);
    static bool reg = false;
    if (!reg) {
        reg = true;
        WNDCLASSW wc = {};
        wc.lpfnWndProc = [](HWND h, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            if (msg == WM_TIMER) { DestroyWindow(h); return 0; }
            if (msg == WM_LBUTTONUP) { DestroyWindow(h); return 0; }
            if (msg == WM_DESTROY) { KillTimer(h, 1); return 0; }
            return DefWindowProcW(h, msg, wp, lp);
        };
        wc.hInstance = g_inst;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = L"WmTodoReminderToast";
        RegisterClassW(&wc);
    }
    RECT wa = {0, 0, 1920, 1080};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int x = wa.right - W - 22;
    const int y = wa.bottom - H - 22;
    HWND h = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"WmTodoReminderToast", L"", WS_POPUP,
                             x, y, W, H, nullptr, nullptr, g_inst, nullptr);
    if (!h) return;
    g_toast = h;
    paint(h);
    ShowWindow(h, SW_SHOWNOACTIVATE);
    SetTimer(h, 1, 10000, nullptr);
    MessageBeep(MB_ICONINFORMATION);
}

void TodoCheckReminders(St& s) {
    if (!s.todoLoaded) return;
    const long long now = (long long)time(nullptr);
    bool changed = false;
    for (auto& L : s.todoLists) {
        for (auto& it : L.items) {
            if (it.done || it.remindAt <= 0 || it.reminded) continue;
            if (it.remindAt <= now) {
                it.reminded = true;
                changed = true;
                if (now - it.remindAt <= 86400) ShowTodoReminderToast(L.name, it.text, it.remindAt);
            }
        }
    }
    if (changed) SaveTodoData(s);
}


void DrawTodoBlueIcon(Graphics& g, float x, float y, float sz, float rad, const Color& c1, const Color& c2) {
    FillRoundGrad(g, x, y, sz, sz, rad, c1, c2);
    Pen p(Color(255, 255, 255, 255), max(1.4f, sz * 0.085f));
    p.SetStartCap(LineCapRound);
    p.SetEndCap(LineCapRound);
    const float lx = x + sz * 0.20f, ly = y + sz * 0.28f;
    const float step = sz * 0.22f;
    for (int i = 0; i < 3; ++i) {
        const float cy = ly + step * i;
        // 小对勾
        g.DrawLine(&p, lx, cy + sz * 0.035f, lx + sz * 0.06f, cy + sz * 0.095f);
        g.DrawLine(&p, lx + sz * 0.06f, cy + sz * 0.095f, lx + sz * 0.15f, cy - sz * 0.04f);
        g.DrawLine(&p, lx + sz * 0.24f, cy + sz * 0.03f, x + sz * 0.80f, cy + sz * 0.03f);
    }
}

void DrawTodoRibbon(Graphics& g, float cx, float w, float h) {
    const float x0 = cx - w * 0.5f;
    GraphicsPath p;
    p.StartFigure();
    p.AddLine(x0, 0.0f, x0, h * 0.30f);
    p.AddBezier(x0, h * 0.30f, x0, h * 0.86f, x0 + w * 0.10f, h, x0 + w * 0.24f, h);
    p.AddLine(x0 + w * 0.24f, h, x0 + w * 0.76f, h);
    p.AddBezier(x0 + w * 0.76f, h, x0 + w * 0.90f, h, x0 + w, h * 0.86f, x0 + w, h * 0.30f);
    p.AddLine(x0 + w, 0.0f, x0, 0.0f);
    p.CloseFigure();
    LinearGradientBrush b(PointF(cx, 0), PointF(cx, h), Color(255, 92, 146, 244), Color(255, 62, 114, 226));
    g.FillPath(&b, &p);
}

void DrawTodoTargetIcon(Graphics& g, float x, float y, float sz) {
    FillRoundGrad(g, x, y, sz, sz, sz * 0.22f, Color(255, 232, 246, 238), Color(255, 196, 230, 220));
    const float cx = x + sz * 0.47f, cy = y + sz * 0.53f;
    Pen ring(Color(255, 74, 190, 130), max(1.6f, sz * 0.085f));
    g.DrawEllipse(&ring, cx - sz * 0.30f, cy - sz * 0.30f, sz * 0.60f, sz * 0.60f);
    g.DrawEllipse(&ring, cx - sz * 0.17f, cy - sz * 0.17f, sz * 0.34f, sz * 0.34f);
    SolidBrush dot(Color(255, 60, 176, 112));
    g.FillEllipse(&dot, cx - sz * 0.06f, cy - sz * 0.06f, sz * 0.12f, sz * 0.12f);
    Pen hit(Color(255, 88, 196, 140), max(1.4f, sz * 0.07f));
    hit.SetEndCap(LineCapRound);
    g.DrawLine(&hit, cx + sz * 0.06f, cy - sz * 0.06f, cx + sz * 0.28f, cy - sz * 0.30f);
    g.DrawLine(&hit, cx + sz * 0.16f, cy - sz * 0.26f, cx + sz * 0.28f, cy - sz * 0.30f);
    g.DrawLine(&hit, cx + sz * 0.24f, cy - sz * 0.18f, cx + sz * 0.28f, cy - sz * 0.30f);
}

void PaintTodo(Graphics& g, St& s, int w, int h) {
    TodoEnsure(s);
    const int lv = s.sizeLevel;
    const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
    const TodoList& list = s.todoLists.empty() ? TodoList{L"", {}} : s.todoLists[li];
    const int totalItems = (int)list.items.size();

    if (lv == 0) {
        // 小：210×90 胶囊（内容居中偏移 15,15）
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 244, 248, 255), Color(255, 130, 168, 250), 16.0f);
        // 装饰淡蓝圆
        FillCircle(g, 161.0f, 35.0f, 15.0f, Color(40, 120, 160, 250));
        FillCircle(g, 183.0f, 29.0f, 3.0f, Color(46, 120, 160, 250));
        FillCircle(g, 139.0f, 59.0f, 5.0f, Color(36, 120, 160, 250));
        DrawTodoBlueIcon(g, 25.0f, 26.0f, 38.0f, 10.0f, Color(255, 106, 150, 246), Color(255, 62, 110, 228));
        TextIn(g, L"To do", RectF(72.0f, 23.0f, 100.0f, 24.0f), 17.0f, Color(255, 64, 108, 222), 1, 0, 0);
        TextIn(g, Tr(L"新建计划 >>", L"New List >>"), RectF(72.0f, 46.0f, 110.0f, 20.0f), 12.0f, Color(255, 112, 146, 236), 0, 0, 0);
        return;
    }
    if (lv == 1) {
        // 中：180×180 白卡 + 顶部蓝色挂耳
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 248, 250, 254), Color(255, 130, 168, 250), 18.0f);
        DrawTodoRibbon(g, (float)w * 0.5f, 100.0f, 25.0f);
        TextIn(g, L"To do +", RectF(0.0f, 1.0f, (float)w, 20.0f), 14.5f, Color(255, 255, 255, 255), 1, 1, 1);
        const float y0 = 42.0f, rh = 26.0f;
        int shown = 0;
        for (int i = 0; i < totalItems && shown < 5; ++i) {
            const TodoItem& it = list.items[i];
            if (!s.todoShowDone && it.done) continue;
            const float y = y0 + rh * shown;
            const bool hot = s.hotKey == 100 + i;
            if (hot) FillRound(g, 10.0f, y - 2.0f, (float)w - 20.0f, rh - 2.0f, 7.0f, Color(255, 240, 245, 254));
            FillRound(g, 15.0f, y + 5.0f, 4.0f, 11.0f, 2.0f, it.done ? Color(190, 190, 194, 200) : Color(255, 244, 170, 64));
            std::wstring tx = it.text;
            if (MeasureW(g, tx, 14.0f, 0) > (float)w - 52.0f) {
                while (tx.size() > 1 && MeasureW(g, tx + L"…", 14.0f, 0) > (float)w - 52.0f) tx.pop_back();
                tx += L"…";
            }
            TextIn(g, tx, RectF(27.0f, y + 1.0f, (float)w - 40.0f, rh - 4.0f), 14.0f, it.done ? Color(255, 172, 176, 184) : Color(255, 78, 82, 92), 0, 0, 1);
            ++shown;
        }
        if (shown == 0) TextIn(g, Tr(L"点击 To do + 添加待办", L"Tap To-Do + to add an item"), RectF(0.0f, 90.0f, (float)w, 20.0f), 12.0f, Color(255, 170, 176, 190), 0, 1, 1);
        return;
    }
    if (lv == 2) {
        // 大：420×180 左统计 + 右列表
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 249, 251, 255), Color(255, 130, 168, 250), 16.0f);
        GraphicsPath clipP;
        RoundPath(clipP, 0, 0, (float)w, (float)h, 16.0f);
        Region oldRgn;
        g.GetClip(&oldRgn);
        g.SetClip(&clipP);
        SolidBrush lb(Color(160, 243, 245, 249));
        FillRectF(g, &lb, 0, 0, 150.0f, (float)h);
        g.SetClip(&oldRgn);
        // 图标组
        DrawTodoBlueIcon(g, 20.0f, 14.0f, 46.0f, 12.0f, Color(255, 96, 146, 246), Color(255, 62, 110, 228));
        DrawTodoTargetIcon(g, 44.0f, 26.0f, 42.0f);
        TextIn(g, L"To do", RectF(20.0f, 94.0f, 120.0f, 26.0f), 21.0f, Color(255, 86, 136, 244), 1, 0, 0);
        wchar_t nb[16];
        swprintf(nb, 16, L"%d", totalItems);
        TextIn(g, nb, RectF(21.0f, 118.0f, 70.0f, 46.0f), 40.0f, Color(255, 46, 104, 240), 1, 0, 0);
        TextIn(g, Tr(L"条记录", L" items"), RectF(57.0f, 144.0f, 80.0f, 20.0f), 13.5f, Color(255, 74, 120, 234), 0, 0, 0);
        // 右列表
        const bool newHot = s.hotKey == 0;
        TextIn(g, Tr(L"新建计划 >>", L"New List >>"), RectF(160.0f, 14.0f, 140.0f, 22.0f), 14.0f, newHot ? Color(255, 36, 88, 230) : Color(255, 86, 136, 244), newHot ? 1 : 0, 0, 0);
        const float y0 = 46.0f, rh = 26.0f;
        int shown = 0;
        for (int i = 0; i < totalItems && shown < 5; ++i) {
            const TodoItem& it = list.items[i];
            if (!s.todoShowDone && it.done) continue;
            const float y = y0 + rh * shown;
            const bool hot = s.hotKey == 100 + i;
            if (hot) FillRound(g, 158.0f, y - 2.0f, 250.0f, rh - 2.0f, 7.0f, Color(255, 242, 246, 255));
            FillRound(g, 172.0f, y + 5.0f, 4.0f, 11.0f, 2.0f, it.done ? Color(190, 190, 194, 200) : Color(255, 244, 170, 64));
            std::wstring tx = it.text;
            if (MeasureW(g, tx, 14.0f, 0) > 220.0f) {
                while (tx.size() > 1 && MeasureW(g, tx + L"…", 14.0f, 0) > 220.0f) tx.pop_back();
                tx += L"…";
            }
            TextIn(g, tx, RectF(185.0f, y + 1.0f, 225.0f, rh - 4.0f), 14.0f, it.done ? Color(255, 172, 176, 184) : Color(255, 78, 82, 92), 0, 0, 1);
            ++shown;
        }
        if (shown == 0) TextIn(g, Tr(L"点击「新建计划 >>」开始记录待办", L"Click “New List >>” to start adding to-dos"), RectF(160.0f, 90.0f, 240.0f, 20.0f), 12.0f, Color(255, 170, 176, 190), 0, 0, 0);
        return;
    }

    // ---------------- 展开：完整待办面板 1024×648
    DrawPanelBase(g, w, h, Color(255, 255, 255, 255), Color(255, 250, 250, 252), Color(255, 226, 228, 234), 18.0f, 250, 250);
    const float sw = 315.0f;   // 左侧栏宽
    SolidBrush lb(Color(255, 245, 245, 247));
    FillRectF(g, &lb, 0, 1.0f, sw, (float)h - 2.0f);
    Pen vsep(Color(255, 230, 230, 234), 1.0f);
    g.DrawLine(&vsep, sw + 0.5f, 0.0f, sw + 0.5f, (float)h);
    // 右上角 × 与左上角 ✓
    {
        const float cx = (float)w - 26.0f, cy = 24.0f, r = 9.5f;
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                              pr ? Color(255, 236, 120, 60) : (hot ? Color(255, 255, 158, 84) : Color(255, 255, 142, 62)),
                              pr ? Color(255, 214, 86, 36) : Color(255, 248, 106, 34));
        g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
        Pen xp(Color(255, 255, 255, 255), 2.1f);
        xp.SetStartCap(LineCapRound);
        xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, cx - 3.6f, cy - 3.6f, cx + 3.6f, cy + 3.6f);
        g.DrawLine(&xp, cx + 3.6f, cy - 3.6f, cx - 3.6f, cy + 3.6f);
        const float gx = 24.0f;
        const bool ghot = s.hotKey == 60, gpr = s.pressKey == 60;
        FillCircleGrad(g, gx, cy, r, gpr ? Color(255, 40, 184, 96) : (ghot ? Color(255, 74, 212, 126) : Color(255, 56, 198, 108)),
                       Color(255, 40, 178, 92));
        Pen ck(Color(255, 255, 255, 255), 2.1f);
        ck.SetStartCap(LineCapRound);
        ck.SetEndCap(LineCapRound);
        g.DrawLine(&ck, gx - 4.0f, cy + 0.2f, gx - 1.2f, cy + 3.2f);
        g.DrawLine(&ck, gx - 1.2f, cy + 3.2f, gx + 4.4f, cy - 3.2f);
    }
    // 搜索框
    {
        const float bx = 14.0f, by = 56.0f, bw = sw - 28.0f, bh = 36.0f;
        FillRound(g, bx, by, bw, bh, 9.0f, s.todoSearchFocus ? Color(255, 236, 238, 242) : Color(255, 235, 235, 238));
        if (s.todoSearchFocus) StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 9.0f, Color(150, 66, 126, 232));
        // 放大镜
        Pen mg(Color(255, 120, 124, 132), 1.8f);
        mg.SetStartCap(LineCapRound);
        g.DrawEllipse(&mg, bx + 10.0f, by + 10.0f, 11.0f, 11.0f);
        g.DrawLine(&mg, bx + 19.0f, by + 19.0f, bx + 24.0f, by + 24.0f);
        std::wstring stx = s.todoSearch;
        if (!s.todoSearchFocus && stx.empty()) stx = Tr(L"搜索", L"Search");
        TextIn(g, stx + (s.todoSearchFocus ? L"|" : L""), RectF(bx + 32.0f, by - 1.0f, bw - 42.0f, bh), 13.5f,
               (s.todoSearchFocus || !s.todoSearch.empty()) ? Color(255, 40, 44, 52) : Color(255, 150, 154, 162), 0, 0, 1);
    }
    // 统计卡片：今天 / 计划
    {
        int doneCnt = 0;
        for (const TodoItem& it : list.items) if (it.done) ++doneCnt;
        struct Stat { int cnt; const wchar_t* label; bool green; int key; };
        Stat stt[2] = { { 0, Tr(L"今天", L"Today"), false, 66 }, { (int)list.items.size(), Tr(L"计划", L"Planned"), true, 67 } };
        for (int i = 0; i < 2; ++i) {
            const float x = 14.0f + i * (134.0f + 8.0f), y = 108.0f, cw = 134.0f, chh = 58.0f;
            const bool hot = s.hotKey == stt[i].key;
            FillRound(g, x, y, cw, chh, 10.0f, hot ? Color(255, 250, 250, 252) : Color(255, 255, 255, 255));
            StrokeRound(g, x + 0.5f, y + 0.5f, cw - 1.0f, chh - 1.0f, 10.0f, Color(40, 200, 204, 214));
            wchar_t cb[16];
            swprintf(cb, 16, L"%d", stt[i].cnt);
            TextIn(g, cb, RectF(x + 14.0f, y + 8.0f, 60.0f, 24.0f), 19.0f, Color(255, 48, 52, 60), 1, 0, 0);
            TextIn(g, stt[i].label, RectF(x + 14.0f, y + 32.0f, 60.0f, 18.0f), 12.5f, Color(255, 90, 94, 102), 0, 0, 0);
            if (stt[i].green) DrawTodoTargetIcon(g, x + cw - 44.0f, y + 14.0f, 30.0f);
            else DrawTodoBlueIcon(g, x + cw - 44.0f, y + 14.0f, 30.0f, 8.0f, Color(255, 100, 148, 246), Color(255, 62, 110, 228));
        }
    }
    TextIn(g, Tr(L"我的列表", L"My Lists"), RectF(14.0f, 186.0f, sw - 28.0f, 18.0f), 12.0f, Color(255, 150, 154, 162), 0, 1, 0);
    // 列表
    {
        const float y0 = 212.0f, rh = 34.0f;
        for (int i = 0; i < (int)s.todoLists.size() && y0 + rh * i < h - 60.0f; ++i) {
            const float y = y0 + rh * i;
            const bool cur = (i == s.todoList);
            const bool hot = (s.hotKey == 70 + i || s.hotKey == 400 + i);
            const bool delHot = (s.hotKey == 400 + i);
            if (cur) {
                FillRound(g, 12.0f, y, sw - 24.0f, rh - 4.0f, 8.0f, Color(255, 255, 255, 255));
                StrokeRound(g, 12.5f, y + 0.5f, sw - 25.0f, rh - 5.0f, 8.0f, Color(50, 206, 210, 220));
            } else if (hot) {
                FillRound(g, 12.0f, y, sw - 24.0f, rh - 4.0f, 8.0f, Color(255, 238, 239, 243));
            }
            FillRound(g, 24.0f, y + 8.0f, 15.0f, 14.0f, 3.5f, Color(255, 72, 124, 240));
            Pen lp(Color(255, 255, 255, 255), 1.4f);
            lp.SetStartCap(LineCapRound);
            for (int k = 0; k < 3; ++k) g.DrawLine(&lp, 27.5f, y + 11.5f + k * 3.2f, 35.5f, y + 11.5f + k * 3.2f);
            TextIn(g, UiIsEN() && s.todoLists[i].name == L"日常计划" ? L"Daily Plan" : (UiIsEN() && s.todoLists[i].name == L"工作计划" ? L"Work Plan" : (UiIsEN() && s.todoLists[i].name == L"新建列表" ? L"New List" : s.todoLists[i].name.c_str())), RectF(48.0f, y - 1.0f, sw - 146.0f, rh - 4.0f), 13.5f, Color(255, 48, 52, 60), cur ? 1 : 0, 0, 1);
            wchar_t cnt[16];
            swprintf(cnt, 16, L"%d", (int)s.todoLists[i].items.size());
            TextIn(g, cnt, RectF(sw - 86.0f, y - 1.0f, 32.0f, rh - 4.0f), 13.0f, Color(255, 110, 114, 122), 0, 2, 1);
            // 删除列表按钮（×）
            const float dx = sw - 30.0f, dy = y + (rh - 4.0f) * 0.5f;
            if (delHot) FillCircle(g, dx, dy, 9.0f, Color(255, 255, 226, 228));
            Pen xp(delHot ? Color(255, 224, 64, 72) : Color(150, 150, 156, 166), 1.6f);
            xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, dx - 3.6f, dy - 3.6f, dx + 3.6f, dy + 3.6f);
            g.DrawLine(&xp, dx + 3.6f, dy - 3.6f, dx - 3.6f, dy + 3.6f);
        }
    }
    // 左下角 +
    {
        const float bx = 16.0f, by = (float)h - 46.0f, bs = 28.0f;
        const bool hot = s.hotKey == 62, pr = s.pressKey == 62;
        FillRound(g, bx, by, bs, bs, 7.0f, pr ? Color(255, 116, 118, 124) : (hot ? Color(255, 150, 152, 158) : Color(255, 138, 140, 146)));
        TextIn(g, L"+", RectF(bx, by - 2.0f, bs, bs), 22.0f, Color(255, 255, 255, 255), 1, 1, 1);
    }
    // 右侧主区
    const float mx = sw + 24.0f;
    const std::wstring listName = s.todoLists.empty() ? L"" : s.todoLists[li].name;
    TextIn(g, listName, RectF(mx, 20.0f, 320.0f, 30.0f), 20.0f, Color(255, 32, 36, 44), 1, 0, 0);
    int doneCnt = 0;
    for (const TodoItem& it : list.items) if (it.done) ++doneCnt;
    {
        // 「N 已完成 · 清理」条 + 显示按钮
        const float bx = 612.0f, by = 18.0f, bw = 262.0f, bh = 30.0f;
        FillRound(g, bx, by, bw, bh, 6.0f, Color(255, 236, 236, 238));
        wchar_t cb[64];
        if (UiIsEN()) swprintf(cb, 64, L"%d done · ", doneCnt); else swprintf(cb, 64, L"%d 已完成 · ", doneCnt);
        const float cw = MeasureW(g, cb, 13.0f, 0);
        TextIn(g, cb, RectF(bx + 10.0f, by - 1.0f, cw + 4.0f, bh), 13.0f, Color(255, 130, 134, 142), 0, 0, 1);
        const bool clrHot = s.hotKey == 63;
        TextIn(g, Tr(L"清理", L"Clear"), RectF(bx + 10.0f + cw, by - 1.0f, 50.0f, bh), 13.0f, clrHot ? Color(255, 30, 100, 230) : Color(255, 64, 126, 232), clrHot ? 1 : 0, 0, 1);
        // 显示/隐藏已完成
        const float dx = (float)w - 134.0f, dw = 66.0f;
        const bool dHot = s.hotKey == 64;
        FillRound(g, dx, by, dw, bh, 6.0f, dHot ? Color(255, 52, 104, 220) : Color(255, 64, 124, 232));
        TextIn(g, s.todoShowDone ? Tr(L"显示", L"Show") : Tr(L"隐藏", L"Hide"), RectF(dx, by - 1.0f, dw, bh), 13.0f, Color(255, 255, 255, 255), 1, 1, 1);
    }
    Separator(g, mx, (float)w - 24.0f, 58.5f);
    // 待办列表
    {
        const float y0 = 74.0f, rh = 46.0f;
        float y = y0;
        int visIdx = 0;
        for (int i = 0; i < (int)list.items.size(); ++i) {
            const TodoItem& it = list.items[i];
            if (!s.todoShowDone && it.done) continue;
            if (!s.todoSearch.empty() && it.text.find(s.todoSearch) == std::wstring::npos) continue;
            if (y + rh > h - 62.0f) break;
            const bool hot = s.hotKey == 200 + i;
            const bool timeHot = s.hotKey == 500 + i;
            if (hot) FillRound(g, mx - 6.0f, y, (float)w - mx - 20.0f, rh - 2.0f, 8.0f, Color(255, 244, 247, 255));
            // 圆形勾选框
            const float ccx = mx + 12.0f, ccy = y + 23.0f, cr = 9.0f;
            if (it.done) {
                FillCircle(g, ccx, ccy, cr, Color(255, 64, 124, 232));
                Pen ck(Color(255, 255, 255, 255), 2.0f);
                ck.SetStartCap(LineCapRound);
                ck.SetEndCap(LineCapRound);
                g.DrawLine(&ck, ccx - 4.0f, ccy, ccx - 1.2f, ccy + 3.0f);
                g.DrawLine(&ck, ccx - 1.2f, ccy + 3.0f, ccx + 4.4f, ccy - 3.2f);
            } else {
                Pen ring(Color(255, 188, 190, 198), 1.6f);
                g.DrawEllipse(&ring, ccx - cr, ccy - cr, cr * 2.0f, cr * 2.0f);
            }
            const float textMaxW = (float)w - mx - 200.0f;
            std::wstring tx = it.text;
            if (MeasureW(g, tx, 15.0f, 0) > textMaxW) {
                while (tx.size() > 1 && MeasureW(g, tx + L"…", 15.0f, 0) > textMaxW) tx.pop_back();
                tx += L"…";
            }
            TextIn(g, tx, RectF(mx + 34.0f, y + 1.0f, textMaxW + 10.0f, rh - 4.0f), 15.0f,
                   it.done ? Color(255, 170, 174, 182) : Color(255, 48, 52, 60), 0, 0, 1);
            if (it.done) {
                const float lw = MeasureW(g, tx, 15.0f, 0);
                Pen strike(Color(255, 176, 180, 188), 1.0f);
                g.DrawLine(&strike, mx + 34.0f, ccy + 1.0f, mx + 34.0f + lw, ccy + 1.0f);
            }
            // 行右侧定时标签（可选；未设置时显示淡色「定时」提示，可点击设置）
            {
                const float chipR = (float)w - 24.0f;
                const float cy = y + (rh - 4.0f) * 0.5f;
                if (it.remindAt > 0) {
                    const float chipL = chipR - 128.0f;
                    const bool overdue = (!it.done && !it.reminded && it.remindAt <= (long long)time(nullptr));
                    const Color fg = it.done ? Color(255, 168, 172, 180)
                                             : (overdue ? Color(255, 224, 64, 72) : Color(255, 58, 116, 226));
                    FillRound(g, chipL, y + 8.0f, 128.0f, rh - 18.0f, 8.0f,
                              timeHot ? Color(255, 228, 236, 255)
                                      : (it.done ? Color(255, 240, 240, 243) : (overdue ? Color(255, 255, 234, 235) : Color(255, 236, 241, 255))));
                    Pen cp(fg, 1.5f);
                    const float ckx = chipL + 14.0f;
                    g.DrawEllipse(&cp, ckx - 5.2f, cy - 5.2f, 10.4f, 10.4f);
                    g.DrawLine(&cp, ckx, cy, ckx, cy - 3.0f);
                    g.DrawLine(&cp, ckx, cy, ckx + 2.6f, cy + 1.4f);
                    TextIn(g, TodoFmtRemind(it.remindAt), RectF(chipL + 24.0f, y + 1.0f, 98.0f, rh - 4.0f), 12.5f, fg, 0, 0, 1);
                } else {
                    const float chipL = chipR - 48.0f;
                    const Color fg = timeHot ? Color(255, 58, 116, 226) : Color(170, 136, 142, 154);
                    if (timeHot) FillRound(g, chipL, y + 8.0f, 48.0f, rh - 18.0f, 8.0f, Color(255, 234, 240, 255));
                    Pen cp(fg, 1.4f);
                    const float ckx = chipL + 10.0f;
                    g.DrawEllipse(&cp, ckx - 4.8f, cy - 4.8f, 9.6f, 9.6f);
                    g.DrawLine(&cp, ckx, cy, ckx, cy - 2.8f);
                    g.DrawLine(&cp, ckx, cy, ckx + 2.2f, cy + 1.2f);
                    TextIn(g, Tr(L"定时", L"Time"), RectF(chipL + 18.0f, y + 1.0f, 34.0f, rh - 4.0f), 12.0f, fg, 0, 0, 1);
                }
            }
            Separator(g, mx + 30.0f, (float)w - 24.0f, y + rh - 2.5f);
            y += rh;
            ++visIdx;
        }
        static int unusedVis = 0; (void)unusedVis;
        (void)visIdx;
        if (list.items.empty() || (!s.todoShowDone && doneCnt == (int)list.items.size() && !list.items.empty())) {
            const wchar_t* hint = !s.todoSearch.empty() ? Tr(L"没有匹配的待办", L"No matching to-dos") : Tr(L"还没有待办，在下方输入框添加一条吧", L"No to-dos yet. Add one below.");
            TextIn(g, hint, RectF(mx, y0 + 24.0f, (float)w - mx - 40.0f, 24.0f), 14.0f, Color(255, 176, 180, 188), 0, 0, 0);
        }
    }
    // 底部「添加待办」
    {
        const float bx = mx - 8.0f, bw = (float)w - bx - 22.0f, bh = 40.0f, by = (float)h - 54.0f;
        FillRound(g, bx, by, bw, bh, 9.0f, s.todoInputFocus ? Color(255, 234, 236, 240) : Color(255, 240, 240, 242));
        if (s.todoInputFocus) StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 9.0f, Color(170, 64, 124, 232));
        // 铅笔图标
        Pen pp(Color(255, 66, 126, 232), 2.0f);
        pp.SetStartCap(LineCapRound);
        pp.SetEndCap(LineCapRound);
        g.DrawLine(&pp, bx + 14.0f, by + 27.0f, bx + 28.0f, by + 13.0f);
        g.DrawLine(&pp, bx + 14.0f, by + 27.0f, bx + 13.0f, by + 31.0f);
        g.DrawLine(&pp, bx + 13.0f, by + 31.0f, bx + 17.0f, by + 30.0f);
        // 右侧：新待办的定时提醒（可选）
        const float tW = 172.0f, tX = bx + bw - tW - 6.0f, tY = by + 4.0f, tH = bh - 8.0f;
        const bool hasT = s.todoInputRemindAt > 0;
        const bool tHot = s.hotKey == 68;
        FillRound(g, tX, tY, tW, tH, 8.0f, hasT ? (tHot ? Color(255, 220, 232, 255) : Color(255, 230, 238, 255))
                                                 : (tHot ? Color(255, 226, 228, 234) : Color(255, 248, 248, 250)));
        if (hasT) StrokeRound(g, tX + 0.5f, tY + 0.5f, tW - 1.0f, tH - 1.0f, 8.0f, Color(90, 64, 124, 232));
        Pen tp(hasT ? Color(255, 58, 116, 226) : Color(255, 132, 136, 146), 1.6f);
        const float tcx = tX + 16.0f, tcy = tY + tH * 0.5f;
        g.DrawEllipse(&tp, tcx - 5.8f, tcy - 5.8f, 11.6f, 11.6f);
        g.DrawLine(&tp, tcx, tcy, tcx, tcy - 3.4f);
        g.DrawLine(&tp, tcx, tcy, tcx + 2.8f, tcy + 1.6f);
        const std::wstring tTxt = hasT ? TodoFmtRemind(s.todoInputRemindAt) : Tr(L"定时（可选）", L"Time (optional)");
        TextIn(g, tTxt, RectF(tX + 28.0f, tY - 1.0f, tW - 36.0f, tH), hasT ? 13.5f : 13.0f,
               hasT ? Color(255, 50, 104, 214) : Color(255, 122, 126, 136), hasT ? 1 : 0, 0, 1);
        const float inputW = tX - (bx + 40.0f) - 8.0f;
        if (s.todoInput.empty() && !s.todoInputFocus) {
            TextIn(g, Tr(L"添加待办", L"Add a to-do"), RectF(bx + 40.0f, by - 1.0f, inputW, bh), 14.0f, Color(255, 156, 160, 168), 0, 0, 1);
        } else {
            std::wstring tx = s.todoInput + (s.todoInputFocus ? L"|" : L"");
            TextIn(g, tx, RectF(bx + 40.0f, by - 1.0f, inputW, bh), 14.5f, Color(255, 44, 48, 56), 0, 0, 1);
        }
    }
}

// ================================================================ AI 翻译（小 / 中 / 大 / 展开）
const UINT kMsgTranslateDone = WM_APP + 59;
const wchar_t* kTrErrNet = L"翻译失败，请检查网络后重试";
const wchar_t* kTrErrEmpty = L"请输入要翻译的文字";

void DrawSparkle(Graphics& g, float cx, float cy, float r, const Color& c) {
    GraphicsPath p;
    p.AddBezier(cx, cy - r, cx + r * 0.22f, cy - r * 0.22f, cx + r * 0.22f, cy - r * 0.22f, cx + r, cy);
    p.AddBezier(cx + r, cy, cx + r * 0.22f, cy + r * 0.22f, cx + r * 0.22f, cy + r * 0.22f, cx, cy + r);
    p.AddBezier(cx, cy + r, cx - r * 0.22f, cy + r * 0.22f, cx - r * 0.22f, cy + r * 0.22f, cx - r, cy);
    p.AddBezier(cx - r, cy, cx - r * 0.22f, cy - r * 0.22f, cx - r * 0.22f, cy - r * 0.22f, cx, cy - r);
    p.CloseFigure();
    SolidBrush br(c);
    g.FillPath(&br, &p);
}

void DrawTranslateIcon(Graphics& g, float cx, float cy, float sz) {
    const float s = sz;
    LinearGradientBrush lg(PointF(cx - s, cy - s), PointF(cx + s, cy + s), Color(255, 108, 124, 255), Color(255, 76, 96, 232));
    g.FillEllipse(&lg, cx - s, cy - s, s * 2.0f, s * 2.0f);
    DrawSparkle(g, cx + s * 0.52f, cy - s * 0.52f, s * 0.30f, Color(255, 255, 255, 255));
    Font f(L"Microsoft YaHei UI", s * 0.95f, FontStyleBold, UnitPixel);
    SolidBrush wb(Color(255, 255, 255, 255));
    StringFormat sf; sf.SetAlignment(StringAlignmentCenter); sf.SetLineAlignment(StringAlignmentCenter);
    RectF rc(cx - s, cy - s, s * 2.0f, s * 2.0f);
    g.DrawString(L"文", -1, &f, rc, &sf, &wb);
}

void WrapTextLines(Graphics& g, const std::wstring& text, float px, float maxW, std::vector<std::wstring>& out, int maxLines = 99) {
    out.clear();
    std::wstring cur;
    for (size_t i = 0; i <= text.size(); ++i) {
        if (i == text.size() || text[i] == L'\n') {
            if (!cur.empty() || i == text.size()) { out.push_back(cur); cur.clear(); }
            if ((int)out.size() >= maxLines) break;
            continue;
        }
        std::wstring cand = cur;
        cand.push_back(text[i]);
        if (!cur.empty() && MeasureW(g, cand, px, FontStyleRegular) > maxW) {
            out.push_back(cur);
            cur.assign(1, text[i]);
            if ((int)out.size() >= maxLines) break;
        } else cur.swap(cand);
    }
    if (out.empty()) out.push_back(L"");
}

void CopyTextToClipboard(HWND h, const std::wstring& text) {
    if (text.empty()) return;
    if (!OpenClipboard(h)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        if (void* p = GlobalLock(mem)) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(mem);
            if (SetClipboardData(CF_UNICODETEXT, mem)) mem = nullptr;
        }
        if (mem) GlobalFree(mem);
    }
    CloseClipboard();
}

std::wstring ReadClipboardText(HWND h) {
    std::wstring out;
    if (!OpenClipboard(h)) return out;
    if (HANDLE hd = GetClipboardData(CF_UNICODETEXT)) {
        if (const wchar_t* p = (const wchar_t*)GlobalLock(hd)) {
            out = p;
            GlobalUnlock(hd);
        }
    }
    CloseClipboard();
    return out;
}

struct TrJob {
    HWND hwnd = nullptr;
    int gen = 0;
    std::wstring input;
    int dir = 0;
    std::wstring result;
    std::wstring err;
};

std::string UrlEncodeUtf8(const std::wstring& w) {
    const std::string s = WideToUtf8(w);
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size() * 3);
    for (unsigned char c : s) {
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' || c == '.' || c == '~')
            o.push_back((char)c);
        else if (c == ' ') o += "%20";
        else { o.push_back('%'); o.push_back(hex[c >> 4]); o.push_back(hex[c & 15]); }
    }
    return o;
}

std::wstring DecodeJsonString(const std::string& s) {
    std::wstring out;
    auto hexv = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return 0;
    };
    auto readU = [&](size_t at) -> unsigned {
        unsigned cp = 0;
        for (int k = 0; k < 4 && at + k < s.size(); ++k) cp = (cp << 4) | (unsigned)hexv(s[at + k]);
        return cp;
    };
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        if (c == '\\' && i + 1 < s.size()) {
            char e = s[++i];
            if (e == 'n') out.push_back(L'\n');
            else if (e == 'r') out.push_back(L'\r');
            else if (e == 't') out.push_back(L'\t');
            else if (e == 'u' && i + 4 < s.size()) {
                unsigned cp = readU(i + 1);
                i += 4;
                if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < s.size() && s[i + 1] == '\\' && s[i + 2] == 'u') {
                    unsigned lo = readU(i + 3);
                    if (lo >= 0xDC00 && lo <= 0xDFFF) {
                        out.push_back((wchar_t)cp);
                        out.push_back((wchar_t)lo);
                        i += 6;
                        continue;
                    }
                }
                out.push_back((wchar_t)cp);
            } else if (e == '"' || e == '\\' || e == '/') out.push_back((wchar_t)e);
            else { out.push_back(L'\\'); out.push_back((wchar_t)e); }
        } else if (c < 0x80) {
            out.push_back((wchar_t)c);
        } else {
            unsigned cp = 0; int extra = 0;
            if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
            else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
            else if ((c & 0xF8) == 0xF0) { cp = c & 0x07; extra = 3; }
            for (int k = 0; k < extra && i + 1 < s.size(); ++k) { ++i; cp = (cp << 6) | ((unsigned char)s[i] & 0x3F); }
            if (cp <= 0xFFFF) out.push_back((wchar_t)cp);
            else {
                cp -= 0x10000;
                out.push_back((wchar_t)(0xD800 + (cp >> 10)));
                out.push_back((wchar_t)(0xDC00 + (cp & 0x3FF)));
            }
        }
    }
    auto repl = [&](const wchar_t* from, const wchar_t* to) {
        const size_t fl = wcslen(from);
        for (size_t p = out.find(from); p != std::wstring::npos; p = out.find(from, p)) out.replace(p, fl, to);
    };
    repl(L"&quot;", L"\"");
    repl(L"&#39;", L"'");
    repl(L"&amp;", L"&");
    repl(L"&lt;", L"<");
    repl(L"&gt;", L">");
    return out;
}

DWORD WINAPI TranslateThreadProc(LPVOID param) {
    TrJob* j = (TrJob*)param;
    bool cjk = false;
    for (wchar_t ch : j->input) if (ch >= 0x4E00 && ch <= 0x9FFF) { cjk = true; break; }
    std::string pair;
    if (j->dir == 1) pair = "zh-CN|en";
    else if (j->dir == 2) pair = "en|zh-CN";
    else pair = cjk ? "zh-CN|en" : "en|zh-CN";
    std::wstring url = L"https://api.mymemory.translated.net/get?q=" + Utf8ToWide(UrlEncodeUtf8(j->input)) +
                       L"&langpair=" + Utf8ToWide(pair);
    std::string body;
    bool ok = false;
    HINTERNET net = InternetOpenW(L"WallMotion/1.4.7", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (net) {
        DWORD connTimeout = 6000, recvTimeout = 9000;
        InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &connTimeout, sizeof(connTimeout));
        InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &recvTimeout, sizeof(recvTimeout));
        HINTERNET req = InternetOpenUrlW(net, url.c_str(), nullptr, 0, INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE, 0);
        if (req) {
            char buf[4096];
            DWORD rd = 0;
            while (InternetReadFile(req, buf, sizeof(buf), &rd) && rd > 0) {
                body.append(buf, rd);
                if (body.size() > 200000) break;
            }
            InternetCloseHandle(req);
            ok = !body.empty();
        }
        InternetCloseHandle(net);
    }
    if (!ok) {
        j->err = kTrErrNet;
    } else {
        const std::string marker = "\"translatedText\":\"";
        size_t p = body.find(marker);
        if (p == std::string::npos || body.find("\"quotaFinished\":true") != std::string::npos || body.find("\"responseStatus\":4") != std::string::npos) {
            j->err = L"翻译服务暂时不可用，请稍后重试";
        } else {
            p += marker.size();
            std::string raw;
            bool esc = false;
            for (size_t i = p; i < body.size(); ++i) {
                char c = body[i];
                if (esc) { raw.push_back('\\'); raw.push_back(c); esc = false; continue; }
                if (c == '\\') { esc = true; continue; }
                if (c == '"') break;
                raw.push_back(c);
            }
            j->result = DecodeJsonString(raw);
            if (j->result.empty()) j->err = L"翻译服务暂时不可用，请稍后重试";
        }
    }
    if (IsWindow(j->hwnd)) PostMessageW(j->hwnd, kMsgTranslateDone, (WPARAM)j->gen, (LPARAM)j);
    else delete j;
    return 0;
}

void StartTranslate(St& s) {
    if (s.trBusy) return;
    std::wstring text = s.trInput;
    bool blank = true;
    for (wchar_t c : text) if (c != L' ' && c != L'\t' && c != L'\r' && c != L'\n') { blank = false; break; }
    if (blank) {
        s.trErr = kTrErrEmpty;
        s.trResult.clear();
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        return;
    }
    s.trErr.clear();
    s.trResult.clear();
    s.trBusy = true;
    ++s.trGen;
    TrJob* j = new TrJob();
    j->hwnd = s.hwnd;
    j->gen = s.trGen;
    j->input = text;
    j->dir = s.trDir;
    HANDLE th = CreateThread(nullptr, 0, TranslateThreadProc, j, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        delete j;
        s.trBusy = false;
        s.trErr = L"无法启动翻译线程";
    }
    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
}

void PaintTranslate(Graphics& g, St& s, int w, int h) {
    const Color acc(255, 96, 110, 246);
    if (s.sizeLevel == 0) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 236, 240, 255), Color(255, 140, 156, 252), kRadius);
        DrawTranslateIcon(g, 45.0f, 45.0f, 14.0f);
        TextIn(g, Tr(L"AI 翻译", L"AI Translate"), RectF(67.0f, 28.0f, 120.0f, 22.0f), 14.0f, Color(255, 42, 48, 76), 1, 0, 0);
        TextIn(g, Tr(L"点一下开始翻译", L"Tap to translate"), RectF(67.0f, 49.0f, 130.0f, 18.0f), 11.0f, Color(255, 130, 136, 160), 0, 0, 0);
        return;
    }
    if (s.sizeLevel == 1) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 232, 237, 255), Color(255, 140, 156, 252), kRadius);
        DrawTranslateIcon(g, 36.0f, 36.0f, 16.0f);
        TextIn(g, Tr(L"AI 翻译", L"AI Translate"), RectF(58.0f, 18.0f, 100.0f, 22.0f), 15.0f, Color(255, 42, 48, 76), 1, 0, 0);
        TextIn(g, Tr(L"中英互译 · 自动识别", L"ZH ⇄ EN · Auto detect"), RectF(58.0f, 40.0f, 114.0f, 18.0f), 10.5f, Color(255, 130, 136, 160), 0, 0, 0);
        // 中间两个语言气泡（210 宽居中偏移 15）
        FillRound(g, 33.0f, 76.0f, 66.0f, 38.0f, 10.0f, Color(255, 236, 242, 255));
        TextIn(g, L"中文", RectF(33.0f, 75.0f, 66.0f, 38.0f), 14.0f, Color(255, 66, 92, 232), 1, 1, 1);
        TextIn(g, L"⇄", RectF(99.0f, 75.0f, 14.0f, 38.0f), 13.0f, Color(255, 150, 156, 180), 0, 1, 1);
        FillRound(g, 113.0f, 76.0f, 64.0f, 38.0f, 10.0f, Color(255, 243, 238, 255));
        TextIn(g, L"English", RectF(113.0f, 75.0f, 64.0f, 38.0f), 12.5f, Color(255, 126, 86, 226), 1, 1, 1);
        TextIn(g, Tr(L"双击展开输入翻译", L"Double-click to translate"), RectF(33.0f, 138.0f, 144.0f, 18.0f), 10.5f, Color(255, 148, 152, 172), 0, 1, 1);
        FillRound(g, 33.0f, 160.0f, 144.0f, 4.0f, 2.0f, Color(255, 232, 234, 246));
        FillRound(g, 33.0f, 160.0f, 56.0f, 4.0f, 2.0f, acc);
        return;
    }
    if (s.sizeLevel == 2) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 232, 237, 255), Color(255, 140, 156, 252), kRadius);
        DrawTranslateIcon(g, 42.0f, 44.0f, 20.0f);
        TextIn(g, Tr(L"AI 翻译", L"AI Translate"), RectF(74.0f, 26.0f, 180.0f, 28.0f), 20.0f, Color(255, 34, 42, 72), 1, 0, 0);
        TextIn(g, Tr(L"中英互译 · 自动识别 · 即输即译", L"ZH ⇄ EN · Auto detect"), RectF(74.0f, 58.0f, 240.0f, 20.0f), 12.0f, Color(255, 126, 134, 160), 0, 0, 0);
        // 右侧示意
        FillRound(g, 258.0f, 42.0f, 62.0f, 44.0f, 12.0f, Color(255, 236, 242, 255));
        TextIn(g, L"中文", RectF(258.0f, 41.0f, 62.0f, 44.0f), 15.0f, Color(255, 66, 92, 232), 1, 1, 1);
        TextIn(g, L"⇄", RectF(322.0f, 41.0f, 22.0f, 44.0f), 16.0f, Color(255, 150, 156, 180), 0, 1, 1);
        FillRound(g, 346.0f, 42.0f, 62.0f, 44.0f, 12.0f, Color(255, 243, 238, 255));
        TextIn(g, L"English", RectF(346.0f, 41.0f, 62.0f, 44.0f), 12.5f, Color(255, 126, 86, 226), 1, 1, 1);
        const std::wstring preview = s.trBusy ? Tr(L"AI 翻译中…", L"Translating…") : (s.trResult.empty() ? Tr(L"双击展开，输入文字即可翻译", L"Double-click to expand and translate") : s.trResult);
        FillRound(g, 24.0f, 104.0f, (float)w - 48.0f, 56.0f, 12.0f, Color(255, 246, 247, 252));
        TextIn(g, preview, RectF(40.0f, 103.0f, (float)w - 80.0f, 56.0f), 13.5f, s.trResult.empty() ? Color(255, 156, 160, 178) : Color(255, 42, 48, 76), s.trResult.empty() ? 0 : 1, 0, 1);
        return;
    }
    // ---- 展开面板
    DrawPanelBase(g, w, h, Color(255, 250, 250, 253), Color(255, 240, 242, 252), Color(255, 216, 220, 244), 18.0f, 248, 244);
    // 标题
    DrawTranslateIcon(g, 38.0f, 34.0f, 17.0f);
    TextIn(g, Tr(L"AI 翻译", L"AI Translate"), RectF(64.0f, 18.0f, 200.0f, 34.0f), 22.0f, Color(255, 30, 36, 62), 1, 0, 0);
    {
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        FillCircle(g, 34.0f, 34.0f, 0.0f, Color(0, 0, 0, 0));
        if (hot || pr) FillCircle(g, (float)w - 28.0f, 34.0f, 14.0f, pr ? Color(255, 226, 226, 236) : Color(255, 236, 236, 244));
        Pen xp(Color(255, 118, 124, 140), 1.8f);
        xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, (float)w - 33.0f, 29.0f, (float)w - 23.0f, 39.0f);
        g.DrawLine(&xp, (float)w - 23.0f, 29.0f, (float)w - 33.0f, 39.0f);
    }
    // 语言方向
    {
        static const wchar_t* kDirZh[3] = { L"自动检测", L"中 → 英", L"英 → 中" };
        static const wchar_t* kDirEn[3] = { L"Auto", L"ZH → EN", L"EN → ZH" };
        const float bw = 96.0f, bh = 34.0f, gap = 8.0f;
        const float sx = (float)w - 24.0f - (bw * 3 + gap * 2);
        for (int i = 0; i < 3; ++i) {
            const float x = sx + (bw + gap) * (float)i;
            const bool on = s.trDir == i, hot = s.hotKey == 1 + i, pr = s.pressKey == 1 + i;
            FillRound(g, x, 56.0f, bw, bh, 17.0f, on ? acc : (pr ? Color(255, 226, 228, 240) : (hot ? Color(255, 240, 242, 250) : Color(255, 250, 250, 252))));
            if (!on) StrokeRound(g, x + 0.5f, 56.5f, bw - 1.0f, bh - 1.0f, 17.0f, Color(255, 226, 228, 238));
            TextIn(g, Tr(kDirZh[i], kDirEn[i]), RectF(x, 55.0f, bw, bh), 12.5f, on ? Color(255, 255, 255, 255) : Color(255, 86, 92, 112), on ? 1 : 0, 1, 1);
        }
    }
    // 输入框
    {
        const float bx = 32.0f, by = 104.0f, bw = (float)w - 64.0f, bh = 164.0f;
        FillRound(g, bx, by, bw, bh, 14.0f, Color(255, 255, 255, 255));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 14.0f, s.trFocus ? acc : Color(255, 226, 228, 238), s.trFocus ? 1.8f : 1.0f);
        TextIn(g, Tr(L"原文", L"Source"), RectF(bx + 18.0f, by + 10.0f, 100.0f, 20.0f), 12.0f, Color(255, 132, 138, 158), 0, 0, 0);
        if (s.trInput.empty() && !s.trFocus) {
            TextIn(g, Tr(L"输入或粘贴要翻译的文字，按 Enter 开始翻译…", L"Type or paste text, press Enter to translate…"), RectF(bx + 18.0f, by + 42.0f, bw - 36.0f, 30.0f), 17.0f, Color(255, 170, 174, 190), 0, 0, 0);
        } else {
            std::vector<std::wstring> lines;
            WrapTextLines(g, s.trInput + (s.trFocus ? L"|" : L""), 17.0f, bw - 36.0f, lines, 3);
            float ly = by + 38.0f;
            for (size_t i = 0; i < lines.size(); ++i) {
                TextIn(g, lines[i], RectF(bx + 18.0f, ly, bw - 36.0f, 26.0f), 17.0f, Color(255, 34, 40, 64), 0, 0, 0);
                ly += 27.0f;
            }
        }
        wchar_t cnt[48];
        swprintf(cnt, 48, L"%d / 300", (int)s.trInput.size());
        TextIn(g, cnt, RectF(bx + bw - 110.0f, by + bh - 26.0f, 92.0f, 18.0f), 11.0f, Color(255, 166, 170, 186), 0, 2, 0);
    }
    // 翻译 / 复制 / 清空 按钮
    {
        const bool busy = s.trBusy;
        const bool hot = s.hotKey == 11 && !busy, pr = s.pressKey == 11 && !busy;
        FillRoundGrad(g, 32.0f, 282.0f, 176.0f, 44.0f, 12.0f,
                      busy ? Color(255, 150, 160, 240) : (pr ? Color(255, 76, 92, 224) : (hot ? Color(255, 112, 128, 255) : Color(255, 96, 112, 244))),
                      busy ? Color(255, 136, 148, 232) : (pr ? Color(255, 60, 74, 200) : Color(255, 78, 94, 232)));
        TextIn(g, busy ? Tr(L"翻译中…", L"Translating…") : Tr(L"开始翻译", L"Translate"), RectF(32.0f, 281.0f, 176.0f, 44.0f), 15.0f, Color(255, 255, 255, 255), busy ? 0 : 1, 1, 1);
        const bool hasRes = !s.trResult.empty();
        const bool chot = s.hotKey == 12 && hasRes, cpr = s.pressKey == 12 && hasRes;
        FillRound(g, 220.0f, 282.0f, 128.0f, 44.0f, 12.0f, cpr ? Color(255, 224, 228, 240) : (chot && hasRes ? Color(255, 238, 242, 252) : Color(255, 246, 247, 251)));
        StrokeRound(g, 220.5f, 282.5f, 127.0f, 43.0f, 12.0f, Color(255, 222, 226, 240));
        TextIn(g, Tr(L"复制译文", L"Copy"), RectF(220.0f, 281.0f, 128.0f, 44.0f), 14.0f, hasRes ? Color(255, 66, 80, 168) : Color(255, 178, 182, 196), 0, 1, 1);
        const bool lhot = s.hotKey == 13, lpr = s.pressKey == 13;
        FillRound(g, 360.0f, 282.0f, 86.0f, 44.0f, 12.0f, lpr ? Color(255, 224, 228, 240) : (lhot ? Color(255, 238, 242, 252) : Color(255, 246, 247, 251)));
        StrokeRound(g, 360.5f, 282.5f, 85.0f, 43.0f, 12.0f, Color(255, 222, 226, 240));
        TextIn(g, Tr(L"清空", L"Clear"), RectF(360.0f, 281.0f, 86.0f, 44.0f), 14.0f, Color(255, 94, 100, 120), 0, 1, 1);
    }
    // 译文框
    {
        const float bx = 32.0f, by = 348.0f, bw = (float)w - 64.0f, bh = 242.0f;
        FillRound(g, bx, by, bw, bh, 14.0f, Color(255, 244, 247, 255));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 14.0f, Color(255, 222, 228, 250));
        TextIn(g, Tr(L"译文", L"Translation"), RectF(bx + 18.0f, by + 10.0f, 100.0f, 20.0f), 12.0f, Color(255, 122, 130, 160), 0, 0, 0);
        const wchar_t* tlbl = (s.trDir == 1) ? L"English" : ((s.trDir == 2) ? L"简体中文" : L"");
        if (tlbl[0]) TextIn(g, tlbl, RectF(bx + bw - 150.0f, by + 10.0f, 132.0f, 20.0f), 12.0f, Color(255, 128, 136, 176), 0, 2, 0);
        if (s.trBusy) {
            TextIn(g, Tr(L"AI 翻译中，请稍候…", L"Translating, please wait…"), RectF(bx + 18.0f, by + 48.0f, bw - 36.0f, 30.0f), 16.0f, Color(255, 128, 136, 170), 0, 0, 0);
        } else if (!s.trErr.empty()) {
            TextIn(g, s.trErr, RectF(bx + 18.0f, by + 48.0f, bw - 36.0f, 30.0f), 15.5f, Color(255, 224, 72, 72), 0, 0, 0);
        } else if (s.trResult.empty()) {
            TextIn(g, Tr(L"译文将显示在这里", L"Translation will appear here"), RectF(bx + 18.0f, by + 48.0f, bw - 36.0f, 30.0f), 15.5f, Color(255, 166, 172, 194), 0, 0, 0);
        } else {
            std::vector<std::wstring> lines;
            WrapTextLines(g, s.trResult, 18.0f, bw - 36.0f, lines, 6);
            float ly = by + 40.0f;
            for (size_t i = 0; i < lines.size(); ++i) {
                TextIn(g, lines[i], RectF(bx + 18.0f, ly, bw - 36.0f, 28.0f), 18.0f, Color(255, 28, 36, 64), 0, 0, 0);
                ly += 29.0f;
            }
        }
    }
    TextIn(g, Tr(L"支持中英互译 · 点击输入框输入文字，Enter 立即翻译", L"Chinese ⇄ English · click the input box and press Enter to translate"), RectF(32.0f, 602.0f, (float)w - 64.0f, 20.0f), 11.5f, Color(255, 158, 164, 184), 0, 0, 0);
}

// ================================================================ 代办清单（小 / 中 / 大 / 展开）
std::wstring ChecklistPath() {
    return g_cfgDir + (g_mode ? L"checklist_mac.txt" : L"checklist.txt");
}
void LoadChecklist(St& s) {
    if (s.ckLoaded) return;
    s.ckItems.clear();
    FILE* f = _wfopen(ChecklistPath().c_str(), L"r");
    if (f) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            char* bar = strchr(line, '|');
            if (!bar) continue;
            *bar = 0;
            std::string txt(bar + 1);
            while (!txt.empty() && (txt.back() == '\r' || txt.back() == '\n')) txt.pop_back();
            if (txt.empty()) continue;
            TodoItem it;
            it.done = (line[0] == '1');
            it.text = Utf8ToWide(txt);
            s.ckItems.push_back(it);
        }
        fclose(f);
    }
    s.ckLoaded = true;
}
void SaveChecklist(St& s) {
    if (g_cfgDir.empty()) return;
    FILE* f = _wfopen(ChecklistPath().c_str(), L"w");
    if (!f) return;
    for (const TodoItem& it : s.ckItems) {
        std::string u8 = WideToUtf8(it.text);
        fprintf(f, "%d|%s\n", it.done ? 1 : 0, u8.c_str());
    }
    fclose(f);
}
void ChecklistAdd(St& s) {
    std::wstring t = s.ckInput;
    size_t a = 0, b = t.size();
    while (a < b && (t[a] == L' ' || t[a] == L'\t')) ++a;
    while (b > a && (t[b - 1] == L' ' || t[b - 1] == L'\t')) --b;
    t = t.substr(a, b - a);
    if (t.empty()) return;
    TodoItem it;
    it.text = t;
    it.done = false;
    s.ckItems.push_back(it);
    s.ckInput.clear();
    SaveChecklist(s);
}
void ChecklistClearDone(St& s) {
    std::vector<TodoItem> keep;
    for (const TodoItem& it : s.ckItems) if (!it.done) keep.push_back(it);
    s.ckItems.swap(keep);
    SaveChecklist(s);
}
void DrawCheckListIcon(Graphics& g, float cx, float cy, float r) {
    LinearGradientBrush lg(PointF(cx - r, cy - r), PointF(cx + r, cy + r), Color(255, 96, 200, 152), Color(255, 46, 160, 116));
    g.FillEllipse(&lg, cx - r, cy - r, r * 2.0f, r * 2.0f);
    Pen p(Color(255, 255, 255, 255), max(1.5f, r * 0.18f));
    p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
    g.DrawLine(&p, cx - r * 0.45f, cy + r * 0.02f, cx - r * 0.10f, cy + r * 0.36f);
    g.DrawLine(&p, cx - r * 0.10f, cy + r * 0.36f, cx + r * 0.50f, cy - r * 0.32f);
}
void PaintChecklist(Graphics& g, St& s, int w, int h) {
    const Color acc(255, 62, 178, 128);
    int done = 0;
    for (const TodoItem& it : s.ckItems) if (it.done) ++done;
    const int total = (int)s.ckItems.size();
    if (s.sizeLevel == 0) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 230, 248, 240), Color(255, 120, 218, 176), kRadius);
        DrawCheckListIcon(g, 45.0f, 45.0f, 14.0f);
        TextIn(g, Tr(L"代办清单", L"Checklist"), RectF(67.0f, 28.0f, 110.0f, 22.0f), 14.0f, Color(255, 34, 62, 52), 1, 0, 0);
        wchar_t pr[48];
        swprintf(pr, 48, L"%d / %d %s", done, total, UiIsEN() ? L"done" : L"已完成");
        TextIn(g, pr, RectF(67.0f, 49.0f, 130.0f, 18.0f), 11.0f, Color(255, 118, 150, 138), 0, 0, 0);
        return;
    }
    if (s.sizeLevel == 1) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 230, 248, 240), Color(255, 120, 218, 176), kRadius);
        DrawCheckListIcon(g, 32.0f, 30.0f, 13.0f);
        TextIn(g, Tr(L"代办清单", L"Checklist"), RectF(52.0f, 16.0f, 100.0f, 24.0f), 14.5f, Color(255, 34, 62, 52), 1, 0, 0);
        wchar_t pr[32]; swprintf(pr, 32, L"%d/%d", done, total);
        TextIn(g, pr, RectF((float)w - 60.0f, 18.0f, 46.0f, 20.0f), 12.0f, acc, 0, 2, 0);
        // 进度条
        FillRound(g, 16.0f, 48.0f, (float)w - 32.0f, 5.0f, 2.5f, Color(255, 228, 242, 236));
        if (total > 0) FillRound(g, 16.0f, 48.0f, ((float)w - 32.0f) * done / total, 5.0f, 2.5f, acc);
        int y = 62;
        if (total == 0) TextIn(g, Tr(L"还没有事项，双击添加", L"No items yet"), RectF(16.0f, 62.0f, (float)w - 32.0f, 22.0f), 11.5f, Color(255, 152, 172, 164), 0, 0, 0);
        for (int i = 0; i < total && i < 5; ++i) {
            const bool hot = s.hotKey == 100 + i;
            if (hot) FillRound(g, 10.0f, (float)y - 2.0f, (float)w - 20.0f, 22.0f, 5.0f, Color(255, 238, 248, 244));
            FillRound(g, 16.0f, (float)y + 1.0f, 14.0f, 14.0f, 4.0f, s.ckItems[i].done ? acc : Color(255, 255, 255, 255));
            StrokeRound(g, 16.5f, (float)y + 1.5f, 13.0f, 13.0f, 4.0f, s.ckItems[i].done ? acc : Color(255, 190, 206, 200));
            if (s.ckItems[i].done) {
                Pen p(Color(255, 255, 255, 255), 1.5f); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
                g.DrawLine(&p, 19.0f, (float)y + 8.0f, 21.5f, (float)y + 10.5f);
                g.DrawLine(&p, 21.5f, (float)y + 10.5f, 27.0f, (float)y + 5.0f);
            }
            TextIn(g, s.ckItems[i].text, RectF(36.0f, (float)y - 1.0f, (float)w - 48.0f, 20.0f), 12.0f,
                   s.ckItems[i].done ? Color(255, 158, 178, 170) : Color(255, 40, 56, 50), 0, 0, 0);
            y += 22;
        }
        if (total > 5) TextIn(g, L"…", RectF(16.0f, (float)y, 30.0f, 16.0f), 12.0f, Color(255, 150, 170, 162), 0, 0, 0);
        return;
    }
    if (s.sizeLevel == 2) {
        DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 230, 248, 240), Color(255, 120, 218, 176), kRadius);
        DrawCheckListIcon(g, 36.0f, 38.0f, 16.0f);
        TextIn(g, Tr(L"代办清单", L"Checklist"), RectF(60.0f, 22.0f, 130.0f, 26.0f), 17.0f, Color(255, 30, 58, 48), 1, 0, 0);
        wchar_t pr[48]; swprintf(pr, 48, L"%d / %d", done, total);
        TextIn(g, pr, RectF(60.0f, 50.0f, 100.0f, 18.0f), 11.5f, Color(255, 118, 150, 138), 0, 0, 0);
        FillRound(g, 24.0f, 78.0f, 132.0f, 6.0f, 3.0f, Color(255, 228, 242, 236));
        if (total > 0) FillRound(g, 24.0f, 78.0f, 132.0f * done / total, 6.0f, 3.0f, acc);
        TextIn(g, Tr(L"双击展开管理全部事项", L"Double-click to manage"), RectF(24.0f, 108.0f, 150.0f, 18.0f), 10.5f, Color(255, 148, 168, 160), 0, 0, 0);
        // 右侧前 4 条
        int y = 28;
        for (int i = 0; i < total && i < 4; ++i) {
            const bool hot = s.hotKey == 100 + i;
            if (hot) FillRound(g, 176.0f, (float)y - 3.0f, 228.0f, 28.0f, 6.0f, Color(255, 238, 248, 244));
            FillRound(g, 182.0f, (float)y + 2.0f, 16.0f, 16.0f, 4.5f, s.ckItems[i].done ? acc : Color(255, 255, 255, 255));
            StrokeRound(g, 182.5f, (float)y + 2.5f, 15.0f, 15.0f, 4.5f, s.ckItems[i].done ? acc : Color(255, 190, 206, 200));
            if (s.ckItems[i].done) {
                Pen p(Color(255, 255, 255, 255), 1.6f); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
                g.DrawLine(&p, 185.5f, (float)y + 10.0f, 188.5f, (float)y + 13.0f);
                g.DrawLine(&p, 188.5f, (float)y + 13.0f, 194.5f, (float)y + 6.5f);
            }
            TextIn(g, s.ckItems[i].text, RectF(206.0f, (float)y, 200.0f, 22.0f), 13.0f,
                   s.ckItems[i].done ? Color(255, 158, 178, 170) : Color(255, 40, 56, 50), 0, 0, 0);
            y += 32;
        }
        if (total == 0) TextIn(g, Tr(L"还没有事项，双击展开添加", L"No items yet — double-click to add"), RectF(180.0f, 62.0f, 220.0f, 24.0f), 12.0f, Color(255, 152, 172, 164), 0, 0, 0);
        else if (total > 4) { wchar_t more[40]; swprintf(more, 40, UiIsEN() ? L"+%d more" : L"还有 %d 条…", total - 4); TextIn(g, more, RectF(206.0f, 158.0f, 180.0f, 16.0f), 10.5f, Color(255, 150, 170, 162), 0, 0, 0); }
        return;
    }
    // ---- 展开面板
    DrawPanelBase(g, w, h, Color(255, 250, 252, 251), Color(255, 238, 248, 243), Color(255, 208, 230, 220), 18.0f, 248, 244);
    // 标题 + 关闭
    DrawCheckListIcon(g, 38.0f, 34.0f, 17.0f);
    TextIn(g, Tr(L"代办清单", L"Checklist"), RectF(64.0f, 18.0f, 200.0f, 34.0f), 22.0f, Color(255, 24, 50, 40), 1, 0, 0);
    {
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        if (hot || pr) FillCircle(g, (float)w - 28.0f, 34.0f, 14.0f, pr ? Color(255, 226, 232, 230) : Color(255, 236, 242, 240));
        Pen xp(Color(255, 112, 130, 124), 1.8f);
        xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, (float)w - 33.0f, 29.0f, (float)w - 23.0f, 39.0f);
        g.DrawLine(&xp, (float)w - 23.0f, 29.0f, (float)w - 33.0f, 39.0f);
    }
    // 左侧进度卡
    {
        const float cx = 24.0f, cy = 76.0f, cw = 276.0f, ch = 520.0f;
        FillRound(g, cx, cy, cw, ch, 16.0f, Color(255, 255, 255, 255));
        StrokeRound(g, cx + 0.5f, cy + 0.5f, cw - 1.0f, ch - 1.0f, 16.0f, Color(255, 218, 232, 224));
        // 圆环进度
        const float ox = cx + cw * 0.5f, oy = cy + 112.0f, r = 52.0f;
        Pen base(Color(255, 232, 240, 236), 11.0f); base.SetStartCap(LineCapRound); base.SetEndCap(LineCapRound);
        g.DrawEllipse(&base, ox - r, oy - r, r * 2.0f, r * 2.0f);
        const float frac = total > 0 ? (float)done / (float)total : 0.0f;
        if (frac > 0.001f) {
            Pen pp(acc, 11.0f); pp.SetStartCap(LineCapRound); pp.SetEndCap(LineCapRound);
            g.DrawArc(&pp, ox - r, oy - r, r * 2.0f, r * 2.0f, -90.0f, 360.0f * frac);
        }
        wchar_t pct[32]; swprintf(pct, 32, L"%d%%", (int)(frac * 100.0f + 0.5f));
        TextIn(g, pct, RectF(ox - 60.0f, oy - 26.0f, 120.0f, 40.0f), 28.0f, Color(255, 30, 76, 60), 1, 1, 1);
        TextIn(g, Tr(L"完成进度", L"Completed"), RectF(ox - 60.0f, oy + 12.0f, 120.0f, 20.0f), 11.5f, Color(255, 136, 160, 152), 0, 1, 0);
        // 统计
        wchar_t st[96];
        swprintf(st, 96, UiIsEN() ? L"%d total · %d done · %d left" : L"共 %d 项 · 已完成 %d · 待完成 %d", total, done, total - done);
        TextIn(g, st, RectF(cx + 16.0f, cy + 206.0f, cw - 32.0f, 22.0f), 13.0f, Color(255, 76, 104, 94), 0, 1, 0);
        Separator(g, cx + 20.0f, cx + cw - 20.0f, cy + 244.0f);
        // 清空已完成
        const bool hasDone = done > 0;
        const bool hot = s.hotKey == 63 && hasDone, pr = s.pressKey == 63 && hasDone;
        FillRound(g, cx + 20.0f, cy + 262.0f, cw - 40.0f, 40.0f, 10.0f, pr ? Color(255, 224, 242, 233) : (hot && hasDone ? Color(255, 236, 250, 244) : Color(255, 244, 249, 247)));
        StrokeRound(g, cx + 20.5f, cy + 262.5f, cw - 41.0f, 39.0f, 10.0f, Color(255, 218, 234, 226));
        TextIn(g, Tr(L"清空已完成事项", L"Clear Completed"), RectF(cx + 20.0f, cy + 261.0f, cw - 40.0f, 40.0f), 13.5f, hasDone ? Color(255, 56, 132, 104) : Color(255, 170, 190, 182), 0, 1, 1);
        TextIn(g, Tr(L"点击左侧勾选框可完成 / 取消事项", L"Click a checkbox to toggle an item"), RectF(cx + 16.0f, cy + 320.0f, cw - 32.0f, 36.0f), 11.5f, Color(255, 144, 164, 158), 0, 1, 0);
    }
    // 右侧事项列表
    {
        const float lx = 324.0f, ly = 76.0f, lw = (float)w - lx - 24.0f, lh = 430.0f;
        FillRound(g, lx, ly, lw, lh, 16.0f, Color(255, 255, 255, 255));
        StrokeRound(g, lx + 0.5f, ly + 0.5f, lw - 1.0f, lh - 1.0f, 16.0f, Color(255, 218, 232, 224));
        TextIn(g, Tr(L"待完成事项", L"Items"), RectF(lx + 22.0f, ly + 14.0f, 200.0f, 24.0f), 14.0f, Color(255, 80, 108, 100), 1, 0, 0);
        wchar_t cnt[32]; swprintf(cnt, 32, L"%d", total);
        TextIn(g, cnt, RectF(lx + lw - 80.0f, ly + 14.0f, 58.0f, 22.0f), 13.0f, acc, 1, 2, 0);
        if (total == 0) {
            DrawCheckListIcon(g, lx + lw * 0.5f, ly + 170.0f, 24.0f);
            TextIn(g, Tr(L"还没有待办事项", L"No items yet"), RectF(lx + 40.0f, ly + 208.0f, lw - 80.0f, 26.0f), 15.0f, Color(255, 140, 162, 154), 1, 1, 0);
            TextIn(g, Tr(L"在下方输入框添加第一条吧", L"Add your first item below"), RectF(lx + 40.0f, ly + 236.0f, lw - 80.0f, 20.0f), 12.0f, Color(255, 172, 188, 182), 0, 1, 0);
        } else {
            const float rowH = 46.0f;
            int maxRows = (int)((lh - 56.0f) / rowH);
            int start = 0;
            // 简单滚动：优先把新项/未完成显示出来；超过一屏时显示最后 maxRows 条
            if (total > maxRows) start = total - maxRows;
            for (int i = start; i < total && i < start + maxRows; ++i) {
                const float ry = ly + 52.0f + rowH * (float)(i - start);
                const bool hot = s.hotKey == 200 + i, pr = s.pressKey == 200 + i;
                if (hot || pr) FillRound(g, lx + 12.0f, ry, lw - 24.0f, rowH - 6.0f, 9.0f, pr ? Color(255, 236, 246, 241) : Color(255, 243, 250, 246));
                const bool on = s.ckItems[i].done;
                FillRound(g, lx + 26.0f, ry + 10.0f, 20.0f, 20.0f, 6.0f, on ? acc : Color(255, 255, 255, 255));
                StrokeRound(g, lx + 26.5f, ry + 10.5f, 19.0f, 19.0f, 6.0f, on ? acc : Color(255, 184, 204, 196), 1.4f);
                if (on) {
                    Pen p(Color(255, 255, 255, 255), 2.0f); p.SetStartCap(LineCapRound); p.SetEndCap(LineCapRound);
                    g.DrawLine(&p, lx + 30.5f, ry + 20.0f, lx + 34.5f, ry + 24.0f);
                    g.DrawLine(&p, lx + 34.5f, ry + 24.0f, lx + 42.0f, ry + 15.0f);
                }
                TextIn(g, s.ckItems[i].text, RectF(lx + 58.0f, ry + 7.0f, lw - 100.0f, 24.0f), 14.5f,
                       on ? Color(255, 150, 174, 166) : Color(255, 34, 52, 46), 0, 0, 0);
                // 删除按钮
                const bool dhot = s.hotKey == 300 + i;
                if (dhot) FillCircle(g, lx + lw - 38.0f, ry + 20.0f, 11.0f, Color(255, 252, 232, 232));
                Pen dp(dhot ? Color(255, 220, 88, 88) : Color(255, 196, 204, 200), 1.5f);
                dp.SetStartCap(LineCapRound); dp.SetEndCap(LineCapRound);
                g.DrawLine(&dp, lx + lw - 43.0f, ry + 15.0f, lx + lw - 33.0f, ry + 25.0f);
                g.DrawLine(&dp, lx + lw - 33.0f, ry + 15.0f, lx + lw - 43.0f, ry + 25.0f);
                if (i > start) Separator(g, lx + 26.0f, lx + lw - 26.0f, ry - 3.0f);
            }
        }
    }
    // 底部添加输入框
    {
        const float bx = 324.0f, by = 522.0f, bw = (float)w - bx - 24.0f, bh = 50.0f;
        FillRound(g, bx, by, bw, bh, 12.0f, s.ckInputFocus ? Color(255, 255, 255, 255) : Color(255, 250, 252, 251));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 12.0f, s.ckInputFocus ? acc : Color(255, 216, 232, 224), s.ckInputFocus ? 1.8f : 1.0f);
        // 加号图标
        Pen pp(acc, 2.0f); pp.SetStartCap(LineCapRound); pp.SetEndCap(LineCapRound);
        g.DrawLine(&pp, bx + 20.0f, by + 25.0f, bx + 34.0f, by + 25.0f);
        g.DrawLine(&pp, bx + 27.0f, by + 18.0f, bx + 27.0f, by + 32.0f);
        if (s.ckInput.empty() && !s.ckInputFocus) {
            TextIn(g, Tr(L"添加待办事项，按 Enter 确认", L"Add an item, press Enter"), RectF(bx + 48.0f, by - 1.0f, bw - 60.0f, bh), 14.0f, Color(255, 156, 174, 166), 0, 0, 1);
        } else {
            std::wstring tx = s.ckInput + (s.ckInputFocus ? L"|" : L"");
            TextIn(g, tx, RectF(bx + 48.0f, by - 1.0f, bw - 110.0f, bh), 14.5f, Color(255, 34, 52, 46), 0, 0, 1);
        }
        wchar_t cnt[48];
        swprintf(cnt, 48, UiIsEN() ? L"%d / 60" : L"%d / 60", (int)s.ckInput.size());
        TextIn(g, cnt, RectF(bx + bw - 78.0f, by - 1.0f, 62.0f, bh), 11.0f, Color(255, 172, 188, 182), 0, 2, 1);
    }
}

// ---------------------------------------------------------------- 截图小组件
void PaintShot(Graphics& g, St& s, int w, int h) {
    const float k = (float)w / (float)kBaseW;
    const Color acc(235, 48, 112, 232);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 228, 237, 255),
                 Color(255, 126, 176, 250), kRadius / k);

    FillCircle(g, 22.0f, 27.0f, 3.0f, acc);
    TextIn(g, Tr(L"截图", L"Screenshot"), RectF(31, 15, 90, 24), 13.0f, Color(225, 48, 96, 204), 0, 0, 0);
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
        TextIn(g, Tr(L"区域截图", L"Region Capture"), RectF(bx + 58.0f, by + 9.0f, bw - 70.0f, 24.0f), 16.0f,
               Color(255, 255, 255, 255), 1, 0, 0);
        TextIn(g, g_shotHotkeyLabel + Tr(L" 快捷截图，拖动框选后标注", L" quick capture · drag to select and annotate"), RectF(bx + 58.0f, by + 33.0f, bw - 70.0f, 18.0f), 11.5f,
               Color(220, 255, 255, 255), 0, 0, 0);
    }

    // 次按钮：全屏截图
    {
        const float bx = 16.0f, by = 122.0f, bw = (float)w - 32.0f, bh = 38.0f;
        const bool hot = s.hotKey == 1, pr = s.pressKey == 1;
        FillRound(g, bx, by, bw, bh, 12.0f, pr ? Color(160, 214, 222, 244) : (hot ? Color(225, 255, 255, 255) : Color(125, 255, 255, 255)));
        StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 12.0f, Color(56, 60, 78, 110));
        TextIn(g, Tr(L"全屏截图", L"Full Screen"), RectF(bx, by - 1.0f, bw, bh), 14.0f,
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

// ================================================================ 倒计时（小 / 中 / 大 / 展开）
const wchar_t* kCdRepeats[5] = { L"不重复", L"每天", L"每周", L"每月", L"每年" };
const wchar_t* kCdRepeatsEn[5] = { L"Once", L"Daily", L"Weekly", L"Monthly", L"Yearly" };
static const wchar_t* CdRepeatName(int i) { i = std::max(0, std::min(4, i)); return Tr(kCdRepeats[i], kCdRepeatsEn[i]); }

void LoadCountdown(St& s) {
    if (s.cdLoaded) return;
    s.cdLoaded = true;
    const std::wstring path = g_cfgDir + L"countdown.txt";
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char* v = eq + 1;
        size_t n = strlen(v);
        while (n > 0 && (v[n - 1] == '\n' || v[n - 1] == '\r')) v[--n] = 0;
        if (!strcmp(line, "title")) { std::wstring t = Utf8ToWide(v); if (!t.empty()) s.cdTitle = t; }
        else if (!strcmp(line, "date")) sscanf(v, "%d-%d-%d", &s.cdYear, &s.cdMonth, &s.cdDay);
        else if (!strcmp(line, "repeat")) s.cdRepeat = max(0, min(4, atoi(v)));
        else if (!strcmp(line, "color")) s.cdColor = max(0, min(7, atoi(v)));
        else if (!strcmp(line, "bg")) s.cdBg = max(0, min(5, atoi(v)));
        else if (!strcmp(line, "custom")) s.cdCustomBg = Utf8ToWide(v);
        else if (!strcmp(line, "mask")) s.cdMask = max(0, min(80, atoi(v)));
    }
    fclose(f);
    if (s.cdMonth < 1 || s.cdMonth > 12) s.cdMonth = 1;
    if (s.cdDay < 1 || s.cdDay > 31) s.cdDay = 1;
}

void SaveCountdown(St& s) {
    if (g_cfgDir.empty()) return;
    const std::wstring path = g_cfgDir + L"countdown.txt";
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    std::string out;
    out += "title=" + WideToUtf8(s.cdTitle) + "\n";
    char b[128];
    sprintf(b, "date=%d-%d-%d\nrepeat=%d\ncolor=%d\nbg=%d\nmask=%d\n", s.cdYear, s.cdMonth, s.cdDay, s.cdRepeat, s.cdColor, s.cdBg, s.cdMask);
    out += b;
    out += "custom=" + WideToUtf8(s.cdCustomBg) + "\n";
    fwrite(out.data(), 1, out.size(), f);
    fclose(f);
}

int CountdownRemain(const St& s) {
    SYSTEMTIME lt;
    GetLocalTime(&lt);
    const long long now = lunar::DaysFromCivil(lt.wYear, lt.wMonth, lt.wDay);
    if (s.cdRepeat == 0) {
        const long long tgt = lunar::DaysFromCivil(s.cdYear, s.cdMonth, s.cdDay);
        return (int)max(0LL, tgt - now);
    }
    if (s.cdRepeat == 1) return 0;
    if (s.cdRepeat == 2) {
        const int tw = lunar::WeekdayMon(s.cdYear, s.cdMonth, s.cdDay);
        const int nw = (int)((now + 3) % 7 + 7) % 7;
        return (tw - nw + 7) % 7;
    }
    if (s.cdRepeat == 3) {
        int y = lt.wYear, m = lt.wMonth;
        int d = min(s.cdDay, lunar::DaysInMonth(y, m));
        if (d < (int)lt.wDay) { if (++m > 12) { m = 1; ++y; } d = min(s.cdDay, lunar::DaysInMonth(y, m)); }
        return (int)(lunar::DaysFromCivil(y, m, d) - now);
    }
    // 每年
    int y = lt.wYear;
    int m = s.cdMonth;
    int d = min(s.cdDay, lunar::DaysInMonth(y, m));
    long long t = lunar::DaysFromCivil(y, m, d);
    if (t < now) { ++y; d = min(s.cdDay, lunar::DaysInMonth(y, m)); t = lunar::DaysFromCivil(y, m, d); }
    return (int)(t - now);
}

std::wstring CountdownDateStr(const St& s) {
    wchar_t b[64];
    if (UiIsEN()) swprintf(b, 64, L"%04d-%02d-%02d", s.cdYear, s.cdMonth, s.cdDay); else swprintf(b, 64, L"%d年%d月%d日", s.cdYear, s.cdMonth, s.cdDay);
    return b;
}

struct CdPreset { Color c1, c2, c3; };
const CdPreset kCdPresets[6] = {
    { Color(255, 52, 66, 50), Color(255, 24, 32, 24), Color(255, 112, 132, 86) },   // 香草厨房
    { Color(255, 32, 96, 92), Color(255, 12, 40, 46), Color(255, 86, 168, 158) },   // 碧水
    { Color(255, 16, 62, 36), Color(255, 4, 20, 12), Color(255, 36, 124, 70) },     // 雨林
    { Color(255, 178, 92, 54), Color(255, 52, 34, 48), Color(255, 244, 162, 96) },  // 落日
    { Color(255, 116, 168, 220), Color(255, 40, 88, 136), Color(255, 214, 232, 250) }, // 晴空
    { Color(255, 186, 112, 122), Color(255, 88, 52, 70), Color(255, 244, 190, 188) },  // 蜜桃
};

void DrawCountdownBg(Graphics& g, const St& s, int w, int h, const Color& fontCol) {
    const int bi = max(0, min(5, s.cdBg));
    const CdPreset& p = kCdPresets[bi];
    LinearGradientBrush lg(PointF(0, 0), PointF((float)w * 0.6f, (float)h), p.c1, p.c2);
    g.FillRectangle(&lg, 0, 0, w, h);
    // 柔光斑块 + 弧线，模拟照片质感
    DrawGlow(g, (float)w * 0.22f, (float)h * 0.18f, (float)max(w, h) * 0.42f, Color(120, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
    DrawGlow(g, (float)w * 0.82f, (float)h * 0.86f, (float)max(w, h) * 0.45f, Color(98, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
    if (bi == 2 || bi == 0) {
        // 叶片形状
        SolidBrush leaf(Color(70, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
        for (int i = 0; i < 6; ++i) {
            const float lx = (float)w * (0.10f + 0.15f * (i % 3)), ly = (float)h * (0.25f + 0.5f * (i / 3));
            g.FillEllipse(&leaf, lx, ly, (float)w * 0.16f, (float)h * 0.09f);
            g.FillEllipse(&leaf, lx + (float)w * 0.08f, ly - (float)h * 0.05f, (float)w * 0.12f, (float)h * 0.07f);
        }
    } else if (bi == 1) {
        Pen wave(Color(56, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()), max(2.0f, (float)h * 0.02f));
        for (int i = 0; i < 5; ++i) {
            const float yy = (float)h * (0.2f + 0.16f * i);
            g.DrawBezier(&wave, 0.0f, yy, (float)w * 0.3f, yy - (float)h * 0.12f, (float)w * 0.6f, yy + (float)h * 0.12f, (float)w, yy - (float)h * 0.04f);
        }
    } else if (bi == 3) {
        // 落日地平线
        SolidBrush sun(Color(150, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
        g.FillEllipse(&sun, (float)w * 0.30f, (float)h * 0.22f, (float)h * 0.32f, (float)h * 0.32f);
    } else if (bi >= 4) {
        SolidBrush cl(Color(54, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
        g.FillEllipse(&cl, (float)w * 0.1f, (float)h * 0.1f, (float)w * 0.34f, (float)h * 0.2f);
        g.FillEllipse(&cl, (float)w * 0.5f, (float)h * 0.5f, (float)w * 0.4f, (float)h * 0.24f);
    }
    // 自定义图片
    if (!s.cdCustomBg.empty()) {
        Gdiplus::Image img(s.cdCustomBg.c_str());
        if (img.GetLastStatus() == Ok && img.GetWidth() > 0) {
            const float iw = (float)img.GetWidth(), ih = (float)img.GetHeight();
            const float sc = max((float)w / iw, (float)h / ih);
            const float dw = iw * sc, dh = ih * sc;
            g.DrawImage(&img, ((float)w - dw) * 0.5f, ((float)h - dh) * 0.5f, dw, dh);
        }
    }
    // 遮罩
    if (s.cdMask > 0) {
        SolidBrush mk(Color((BYTE)(s.cdMask * 255 / 100), 0, 0, 0));
        g.FillRectangle(&mk, 0, 0, w, h);
    }
    (void)fontCol;
}

void DrawCountdownRoundBg(Graphics& g, const St& s, int w, int h, float rad) {
    GraphicsPath clipP;
    RoundPath(clipP, 0, 0, (float)w, (float)h, rad);
    Region oldRgn;
    g.GetClip(&oldRgn);
    g.SetClip(&clipP);
    DrawCountdownBg(g, s, w, h, Color(255, 255, 255, 255));
    g.SetClip(&oldRgn);
    GraphicsPath border;
    RoundPath(border, 0.5f, 0.5f, (float)w - 1.0f, (float)h - 1.0f, rad);
    Pen bd(Color(70, 20, 24, 28), 1.0f);
    g.DrawPath(&bd, &border);
}

void DrawGreenPlus(Graphics& g, float cx, float cy, float r, bool hot, bool pr) {
    LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                          pr ? Color(255, 36, 168, 92) : (hot ? Color(255, 86, 220, 132) : Color(255, 66, 204, 118)),
                          Color(255, 42, 186, 100));
    g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
    Pen pen(Color(255, 255, 255, 255), 2.0f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawLine(&pen, cx - r * 0.42f, cy, cx + r * 0.42f, cy);
    g.DrawLine(&pen, cx, cy - r * 0.42f, cx, cy + r * 0.42f);
}

void PaintCountdownView(Graphics& g, St& s, int lv, int w, int h, bool preview) {
    const int days = CountdownRemain(s);
    wchar_t nbuf[16];
    swprintf(nbuf, 16, L"%d", days);
    const std::wstring num = nbuf;
    const std::wstring dateStr = CountdownDateStr(s);
    DrawCountdownRoundBg(g, s, w, h, lv == 0 ? 16.0f : 16.0f);

    if (lv == 0) {
        // 小：210×90（内容垂直居中偏移 15）
        std::wstring title = s.cdTitle;
        if (MeasureW(g, title, 10.5f, 0) > (float)w - 40.0f) {
            while (title.size() > 1 && MeasureW(g, title + L"…", 10.5f, 0) > (float)w - 40.0f) title.pop_back();
            title += L"…";
        }
        TextIn(g, title, RectF(10.0f, 19.0f, (float)w - 20.0f, 16.0f), 10.5f, Color(235, 255, 255, 255), 0, 1, 0);
        // 还有 [N] 天
        const float preW = MeasureW(g, L"还有 ", 11.5f, 0);
        const float numW = MeasureW(g, num, 13.5f, 1);
        const float sufW = MeasureW(g, L" 天", 11.5f, 0);
        const float badgeW = max(19.0f, numW + 8.0f), badgeH = 19.0f;
        const float total = preW + badgeW + sufW;
        const float x = ((float)w - total) * 0.5f;
        TextIn(g, Tr(L"还有", L"in"), RectF(x, 35.0f, preW, 19.0f), 11.5f, Color(245, 255, 255, 255), 0, 0, 1);
        const float bx = x + preW;
        FillRoundGrad(g, bx, 35.0f, badgeW, badgeH, 5.0f, Color(255, 228, 96, 34), Color(255, 190, 70, 22));
        TextIn(g, num, RectF(bx, 34.0f, badgeW, badgeH), 13.5f, Color(255, 255, 255, 255), 1, 1, 1);
        TextIn(g, Tr(L"天", L"days"), RectF(bx + badgeW, 35.0f, sufW + 4.0f, 19.0f), 11.5f, Color(245, 255, 255, 255), 0, 0, 1);
        TextIn(g, dateStr, RectF(8.0f, 56.0f, (float)w - 16.0f, 16.0f), 11.5f, Color(240, 255, 255, 255), 0, 1, 0);
        if (!preview) {
            // 悬停提示可忽略
        }
        return;
    }
    if (lv == 1) {
        // 中：180×180
        if (!preview) DrawGreenPlus(g, 17.0f, 17.0f, 11.0f, s.hotKey == 0, s.pressKey == 0);
        std::wstring title = s.cdTitle;
        if (MeasureW(g, title, 13.0f, 0) > (float)w - 60.0f) {
            while (title.size() > 1 && MeasureW(g, title + L"…", 13.0f, 0) > (float)w - 60.0f) title.pop_back();
            title += L"…";
        }
        TextIn(g, title, RectF(30.0f, 20.0f, (float)w - 60.0f, 20.0f), 13.0f, Color(245, 255, 255, 255), 0, 1, 0);
        TextIn(g, Tr(L"倒计时", L"Countdown"), RectF(30.0f, 38.0f, (float)w - 60.0f, 20.0f), 12.5f, Color(235, 255, 255, 255), 0, 1, 0);
        const float fs = 60.0f;
        const float nw = MeasureW(g, num, fs, 1);
        const float preW = MeasureW(g, L"还有", 13.0f, 0);
        const float sufW = MeasureW(g, L"天", 13.0f, 0);
        const float gap = 8.0f;
        const float total = preW + gap + nw + gap + sufW;
        const float x = ((float)w - total) * 0.5f;
        const float baseY = 66.0f;
        TextIn(g, Tr(L"还有", L"in"), RectF(x, baseY + 38.0f, preW + 4.0f, 20.0f), 13.0f, Color(245, 255, 255, 255), 0, 0, 0);
        TextIn(g, num, RectF(x + preW + gap - 4.0f, baseY, nw + 12.0f, 78.0f), fs, Color(255, 255, 255, 255), 1, 0, 0);
        TextIn(g, Tr(L"天", L"days"), RectF(x + preW + gap + nw + gap - 4.0f, baseY + 38.0f, sufW + 6.0f, 20.0f), 13.0f, Color(245, 255, 255, 255), 0, 0, 0);
        TextIn(g, dateStr, RectF(8.0f, (float)h - 26.0f, (float)w - 16.0f, 20.0f), 12.5f, Color(240, 255, 255, 255), 0, 1, 0);
        return;
    }
    // 大：420×180
    if (!preview) DrawGreenPlus(g, 17.0f, 17.0f, 11.0f, s.hotKey == 0, s.pressKey == 0);
    std::wstring title = s.cdTitle;
    if (MeasureW(g, title, 14.0f, 0) > 170.0f) {
        while (title.size() > 1 && MeasureW(g, title + L"…", 14.0f, 0) > 170.0f) title.pop_back();
        title += L"…";
    }
    TextIn(g, title, RectF(38.0f, 26.0f, 180.0f, 22.0f), 14.0f, Color(245, 255, 255, 255), 0, 0, 0);
    TextIn(g, Tr(L"倒计时", L"Countdown"), RectF(38.0f, 47.0f, 180.0f, 20.0f), 13.0f, Color(232, 255, 255, 255), 0, 0, 0);
    const float fs = 72.0f;
    const float nw = MeasureW(g, num, fs, 1);
    TextIn(g, num, RectF(90.0f, 70.0f, nw + 20.0f, 96.0f), fs, Color(255, 255, 255, 255), 1, 0, 0);
    TextIn(g, Tr(L"还有", L"in"), RectF(36.0f, 138.0f, 52.0f, 22.0f), 13.5f, Color(245, 255, 255, 255), 0, 0, 0);
    TextIn(g, Tr(L"天", L"days"), RectF(90.0f + nw + 8.0f, 138.0f, 30.0f, 22.0f), 13.5f, Color(245, 255, 255, 255), 0, 0, 0);
    TextIn(g, dateStr, RectF((float)w - 160.0f, (float)h - 32.0f, 136.0f, 22.0f), 13.0f, Color(242, 255, 255, 255), 0, 2, 0);
}

void PaintCountdown(Graphics& g, St& s, int w, int h) {
    LoadCountdown(s);
    if (s.sizeLevel != 3) {
        PaintCountdownView(g, s, s.sizeLevel, w, h, false);
        return;
    }
    // ---------------- 展开设置面板
    DrawPanelBase(g, w, h, Color(255, 252, 252, 253), Color(255, 246, 246, 248), Color(255, 228, 230, 236), 18.0f, 250, 248);
    TextIn(g, Tr(L"倒计时", L"Countdown"), RectF(0, 13.0f, (float)w, 24.0f), 16.0f, Color(255, 48, 52, 60), 1, 1, 1);
    {
        const float cx = (float)w - 24.0f, cy = 24.0f, r = 10.0f;
        const bool hot = s.hotKey == 0, pr = s.pressKey == 0;
        LinearGradientBrush b(PointF(cx, cy - r), PointF(cx, cy + r),
                              pr ? Color(255, 236, 120, 60) : (hot ? Color(255, 255, 158, 84) : Color(255, 255, 142, 62)),
                              pr ? Color(255, 214, 86, 36) : Color(255, 248, 106, 34));
        g.FillEllipse(&b, cx - r, cy - r, r * 2.0f, r * 2.0f);
        Pen xp(Color(255, 255, 255, 255), 2.2f);
        xp.SetStartCap(LineCapRound);
        xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, cx - 3.8f, cy - 3.8f, cx + 3.8f, cy + 3.8f);
        g.DrawLine(&xp, cx + 3.8f, cy - 3.8f, cx - 3.8f, cy + 3.8f);
    }
    Separator(g, 0.0f, (float)w, 47.5f);
    // 左侧设置栏
    const float sw = 394.0f;
    SolidBrush sb(Color(255, 251, 251, 252));
    FillRectF(g, &sb, 0, 48.0f, sw, (float)h - 48.0f);
    Pen vsep(Color(255, 228, 228, 233), 1.0f);
    g.DrawLine(&vsep, sw + 0.5f, 48.0f, sw + 0.5f, (float)h);
    // 标题 + 日期输入框
    {
        const float bx = 24.0f, by = 64.0f, bw = sw - 48.0f, bh = 40.0f;
        FillRound(g, bx, by, bw, bh, 8.0f, Color(255, 238, 238, 241));
        if (s.cdFocus == 1) StrokeRound(g, bx + 0.5f, by + 0.5f, bw - 1.0f, bh - 1.0f, 8.0f, Color(150, 64, 124, 232));
        // 标题
        std::wstring tt = s.cdTitle + (s.cdFocus == 1 ? L"|" : L"");
        if (MeasureW(g, tt, 15.0f, 0) > 170.0f) tt = tt.substr(0, 12) + L"…";
        TextIn(g, tt, RectF(bx + 12.0f, by - 1.0f, 180.0f, bh), 15.0f, Color(255, 48, 52, 60), 0, 0, 1);
        // 日期
        wchar_t db[32];
        if (s.cdFocus == 2) {
            std::wstring d = s.cdDateBuf.empty() ? std::wstring(L"") : s.cdDateBuf;
            TextIn(g, d + L"|", RectF(bx + 176.0f, by - 1.0f, 128.0f, bh), 13.0f, Color(255, 60, 64, 74), 0, 2, 1);
        } else {
            swprintf(db, 32, L"%d/%02d/%02d", s.cdYear, s.cdMonth, s.cdDay);
            TextIn(g, db, RectF(bx + 176.0f, by - 1.0f, 128.0f, bh), 13.0f, Color(255, 120, 124, 132), 0, 2, 1);
        }
        // 日历小图标
        const bool calHot = s.hotKey == 3;
        Pen cp(calHot ? Color(255, 64, 124, 232) : Color(255, 70, 130, 232), 1.6f);
        g.DrawRectangle(&cp, bx + bw - 32.0f, by + 12.0f, 15.0f, 15.0f);
        g.DrawLine(&cp, bx + bw - 32.0f, by + 17.0f, bx + bw - 17.0f, by + 17.0f);
        g.DrawLine(&cp, bx + bw - 28.0f, by + 9.0f, bx + bw - 28.0f, by + 13.0f);
        g.DrawLine(&cp, bx + bw - 21.0f, by + 9.0f, bx + bw - 21.0f, by + 13.0f);
    }
    // 重复
    {
        TextIn(g, Tr(L"重复", L"Repeat"), RectF(30.0f, 122.0f, 80.0f, 22.0f), 13.5f, Color(255, 48, 52, 60), 0, 0, 0);
        const bool hot = s.hotKey == 4;
        if (hot) FillRound(g, sw - 122.0f, 119.0f, 94.0f, 26.0f, 6.0f, Color(255, 238, 240, 246));
        TextIn(g, CdRepeatName(s.cdRepeat), RectF(sw - 118.0f, 122.0f, 76.0f, 22.0f), 13.5f, hot ? Color(255, 36, 88, 220) : Color(255, 60, 64, 74), 0, 2, 0);
        TextIn(g, L"▾", RectF(sw - 40.0f, 120.0f, 16.0f, 22.0f), 12.0f, Color(255, 90, 94, 102), 0, 1, 0);
    }
    // 字体颜色
    {
        TextIn(g, Tr(L"字体颜色", L"Text Color"), RectF(30.0f, 158.0f, 120.0f, 20.0f), 13.5f, Color(255, 48, 52, 60), 0, 0, 0);
        const Color cols[8] = { Color(255, 255, 255, 255), Color(255, 28, 28, 32), Color(255, 58, 60, 66),
                                Color(255, 124, 126, 134), Color(255, 184, 186, 192), Color(255, 255, 255, 255),
                                Color(255, 240, 240, 244), Color(255, 0, 0, 0) };
        for (int i = 0; i < 8; ++i) {
            const float cx = 38.0f + i * 31.0f, cy = 193.0f, r = 8.0f;
            if (s.cdColor == i) {
                Pen ring(Color(255, 66, 128, 236), 1.8f);
                g.DrawEllipse(&ring, cx - r - 4.0f, cy - r - 4.0f, (r + 4.0f) * 2.0f, (r + 4.0f) * 2.0f);
            }
            if (i == 7) {
                // 彩虹
                LinearGradientBrush rb(PointF(cx - r, cy - r), PointF(cx + r, cy + r), Color(255, 255, 70, 70), Color(255, 70, 140, 255));
                Color mc[5] = { Color(255, 255, 70, 70), Color(255, 255, 200, 60), Color(255, 80, 210, 110), Color(255, 70, 150, 250), Color(255, 170, 90, 240) };
                REAL pos[5] = { 0.0f, 0.25f, 0.5f, 0.75f, 1.0f };
                rb.SetInterpolationColors(mc, pos, 5);
                g.FillEllipse(&rb, cx - r, cy - r, r * 2.0f, r * 2.0f);
            } else {
                SolidBrush br(cols[i]);
                g.FillEllipse(&br, cx - r, cy - r, r * 2.0f, r * 2.0f);
                if (i >= 4) { Pen bp(Color(80, 150, 152, 160), 1.0f); g.DrawEllipse(&bp, cx - r, cy - r, r * 2.0f, r * 2.0f); }
            }
        }
    }
    // 背景
    {
        TextIn(g, Tr(L"背景", L"Background"), RectF(30.0f, 224.0f, 80.0f, 20.0f), 13.5f, Color(255, 48, 52, 60), 0, 0, 0);
        const float tx = 24.0f, ty = 250.0f, tw = sw - 48.0f, th = 30.0f;
        FillRound(g, tx, ty, tw, th, 8.0f, Color(255, 216, 216, 220));
        // 图片 / 颜色 选项卡
        const float half = (tw - 6.0f) * 0.5f;
        const int selTab = s.cdColorTab ? 1 : 0;
        for (int i = 0; i < 2; ++i) {
            const float x = tx + 3.0f + i * half;
            if (i == selTab) {
                FillRound(g, x, ty + 3.0f, half, th - 6.0f, 6.0f, Color(255, 255, 255, 255));
                StrokeRound(g, x + 0.5f, ty + 3.5f, half - 1.0f, th - 7.0f, 6.0f, Color(50, 190, 194, 202));
            }
            TextIn(g, i == 0 ? Tr(L"图片", L"Image") : Tr(L"颜色", L"Color"), RectF(x, ty - 1.0f, half, th), 13.5f, Color(255, 48, 52, 60), i == selTab, 1, 1);
        }
        if (!s.cdColorTab) {
            // 缩略图：+ 与 5 个预设
            const float ty0 = 294.0f, tw2 = 46.0f, th2 = 54.0f;
            for (int i = 0; i <= 5; ++i) {
                const float x = 24.0f + i * 56.0f;
                const bool sel = (i == s.cdBg + 1) && s.cdCustomBg.empty();
                const bool hot = s.hotKey == (i == 0 ? 22 : 30 + i - 1);
                if (i == 0) {
                    FillRound(g, x, ty0, tw2, th2, 8.0f, Color(255, 238, 238, 241));
                    TextIn(g, L"+", RectF(x, ty0 - 2.0f, tw2, th2), 24.0f, Color(255, 70, 130, 232), 0, 1, 1);
                } else {
                    const CdPreset& p = kCdPresets[i - 1];
                    GraphicsPath cp;
                    RoundPath(cp, x, ty0, tw2, th2, 8.0f);
                    Region oldRgn;
                    g.GetClip(&oldRgn);
                    g.SetClip(&cp);
                    LinearGradientBrush lg(PointF(x, ty0), PointF(x + tw2, ty0 + th2), p.c1, p.c2);
                    g.FillRectangle(&lg, x, ty0, tw2, th2);
                    DrawGlow(g, x + 12.0f, ty0 + 14.0f, 34.0f, Color(160, p.c3.GetR(), p.c3.GetG(), p.c3.GetB()));
                    g.SetClip(&oldRgn);
                    if (sel || hot) StrokeRound(g, x + 1.0f, ty0 + 1.0f, tw2 - 2.0f, th2 - 2.0f, 8.0f, sel ? Color(255, 66, 128, 236) : Color(180, 150, 152, 160), sel ? 2.0f : 1.2f);
                }
            }
        } else {
            // 颜色背景选项：6 个纯色卡片
            const Color bgs[6] = { Color(255, 46, 112, 226), Color(255, 32, 34, 40), Color(255, 64, 168, 126), Color(255, 242, 146, 52), Color(255, 168, 92, 168), Color(255, 120, 132, 148) };
            for (int i = 0; i < 6; ++i) {
                const float x = 24.0f + i * 56.0f, y = 294.0f;
                const bool sel = (s.cdBg == i);
                const bool hot = s.hotKey == 40 + i;
                FillRound(g, x, y, 46.0f, 54.0f, 8.0f, bgs[i]);
                if (sel || hot) StrokeRound(g, x + 1.0f, y + 1.0f, 44.0f, 52.0f, 8.0f, sel ? Color(255, 66, 128, 236) : Color(170, 255, 255, 255), sel ? 2.0f : 1.2f);
            }
        }
    }
    // 遮罩滑杆
    {
        TextIn(g, Tr(L"遮罩", L"Overlay"), RectF(30.0f, 370.0f, 60.0f, 20.0f), 13.5f, Color(255, 48, 52, 60), 0, 0, 0);
        const float sx = 98.0f, ex = 286.0f, sy = 382.0f;
        Pen track(Color(255, 208, 208, 214), 3.0f);
        track.SetStartCap(LineCapRound);
        track.SetEndCap(LineCapRound);
        g.DrawLine(&track, sx, sy, ex, sy);
        const float kx = sx + (ex - sx) * (float)s.cdMask / 100.0f;
        Pen fill(Color(255, 48, 52, 60), 3.0f);
        fill.SetStartCap(LineCapRound);
        fill.SetEndCap(LineCapRound);
        g.DrawLine(&fill, sx, sy, kx, sy);
        FillCircle(g, kx, sy, 7.0f, Color(255, 255, 255, 255));
        Pen knob(Color(255, 52, 56, 64), 2.0f);
        g.DrawEllipse(&knob, kx - 7.0f, sy - 7.0f, 14.0f, 14.0f);
        FillRound(g, 326.0f, 366.0f, 44.0f, 28.0f, 6.0f, Color(255, 236, 236, 240));
        wchar_t mb[16];
        swprintf(mb, 16, L"%d %%", s.cdMask);
        TextIn(g, mb, RectF(326.0f, 366.0f, 44.0f, 28.0f), 12.0f, Color(255, 70, 74, 84), 0, 1, 1);
    }
    // 完成按钮
    {
        const float bx = 24.0f, bw = sw - 48.0f, bh = 36.0f, by = (float)h - 54.0f;
        const bool hot = s.hotKey == 50, pr = s.pressKey == 50;
        FillRoundGrad(g, bx, by, bw, bh, 8.0f, pr ? Color(255, 52, 100, 214) : (hot ? Color(255, 86, 140, 246) : Color(255, 68, 128, 238)), Color(255, 52, 108, 222));
        TextIn(g, Tr(L"完成", L"Done"), RectF(bx, by - 1.0f, bw, bh), 15.0f, Color(255, 255, 255, 255), 1, 1, 1);
    }
    // 右侧预览区
    {
        const float rx = sw + 1.0f, rw = (float)w - rx, rcx = rx + rw * 0.5f;
        // 小 / 中 / 大 分段
        const float sw2 = 240.0f, sh2 = 26.0f, sx = rcx - sw2 * 0.5f, sy = 78.0f;
        FillRound(g, sx, sy, sw2, sh2, sh2 * 0.5f, Color(255, 214, 214, 219));
        static const wchar_t* kSeg[3] = { L"小", L"中", L"大" };
        for (int i = 0; i < 3; ++i) {
            const float cw3 = sw2 / 3.0f;
            const float x = sx + cw3 * i + 2.0f;
            const bool cur = (i == s.cdPreview);
            if (cur) {
                FillRound(g, x, sy + 2.0f, cw3 - 4.0f, sh2 - 4.0f, (sh2 - 4.0f) * 0.5f, Color(255, 255, 255, 255));
                StrokeRound(g, x + 0.5f, sy + 2.5f, cw3 - 5.0f, sh2 - 5.0f, (sh2 - 4.0f) * 0.5f, Color(50, 190, 194, 202));
            }
            TextIn(g, kSeg[i], RectF(x, sy - 1.0f, cw3 - 4.0f, sh2), 13.0f, cur ? Color(255, 48, 52, 60) : Color(255, 104, 108, 116), cur, 1, 1);
        }
        TextIn(g, Tr(L"预览 · 1x2", L"Preview · 1x2"), RectF(rcx - 100.0f, 122.0f, 200.0f, 20.0f), 12.5f, Color(255, 132, 136, 144), 0, 1, 0);
        // 预览卡片
        const int plv = max(0, min(2, s.cdPreview));
        int pw = 180, ph = 60;
        LevelDims(kCountdown, plv, pw, ph);
        const float py = 322.0f;
        GraphicsState gs = g.Save();
        g.TranslateTransform(rcx - pw * 0.5f, py - ph * 0.5f);
        // 预览时使用 300 宽缩小的“小”卡观感（与桌面上真实尺寸一致）
        PaintCountdownView(g, s, plv, pw, ph, true);
        g.Restore(gs);
    }
}

// ---------------------------------------------------------------- 网址导航（小 / 中 / 大；展开 = 弹出主程序的网址导航面板）
struct NavTileDef { const wchar_t* glyph; const wchar_t* name; const wchar_t* url; Color c1; Color c2; };
static const NavTileDef kNavSitesZh[8] = {
    { L"百", L"百度", L"https://www.baidu.com",    Color(255, 78, 136, 255), Color(255, 44, 98, 236) },
    { L"淘", L"淘宝", L"https://www.taobao.com",   Color(255, 255, 154, 64), Color(255, 244, 104, 34) },
    { L"京", L"京东", L"https://www.jd.com",       Color(255, 248, 90, 92),  Color(255, 224, 50, 54) },
    { L"哔", L"哔哩", L"https://www.bilibili.com", Color(255, 255, 118, 172), Color(255, 236, 70, 134) },
    { L"知", L"知乎", L"https://www.zhihu.com",    Color(255, 64, 152, 255), Color(255, 34, 110, 236) },
    { L"微", L"微博", L"https://weibo.com",        Color(255, 255, 150, 76), Color(255, 232, 92, 48) },
    { L"抖", L"抖音", L"https://www.douyin.com",   Color(255, 62, 66, 80),   Color(255, 24, 26, 34) },
    { L"邮", L"邮箱", L"https://mail.qq.com",      Color(255, 54, 198, 178), Color(255, 22, 158, 142) },
};
// 英文界面推荐：英文常用网址（Google / YouTube / Gmail / Wikipedia / Reddit / X / Amazon / Netflix）
static const NavTileDef kNavSitesEn[8] = {
    { L"G",  L"Google",  L"https://www.google.com",   Color(255, 86, 142, 255), Color(255, 48, 104, 236) },
    { L"YT", L"YouTube", L"https://www.youtube.com",  Color(255, 255, 82, 82),  Color(255, 226, 30, 34) },
    { L"M",  L"Gmail",   L"https://mail.google.com",  Color(255, 248, 98, 92),  Color(255, 214, 48, 44) },
    { L"W",  L"Wiki",    L"https://www.wikipedia.org", Color(255, 110, 116, 128), Color(255, 62, 66, 78) },
    { L"R",  L"Reddit",  L"https://www.reddit.com",   Color(255, 255, 112, 62), Color(255, 240, 72, 24) },
    { L"X",  L"X",       L"https://x.com",            Color(255, 72, 76, 88),   Color(255, 20, 22, 28) },
    { L"A",  L"Amazon",  L"https://www.amazon.com",   Color(255, 255, 168, 62), Color(255, 240, 128, 24) },
    { L"N",  L"Netflix", L"https://www.netflix.com",  Color(255, 244, 60, 72),  Color(255, 196, 18, 28) },
};
static const NavTileDef* NavSites() { return UiIsEN() ? kNavSitesEn : kNavSitesZh; }

void DrawNavAppIcon(Graphics& g, float x, float y, float sz, float rad) {
    LinearGradientBrush b(PointF(x, y), PointF(x + sz, y + sz), Color(255, 98, 146, 255), Color(255, 42, 94, 232));
    GraphicsPath p;
    RoundPath(p, x, y, sz, sz, rad);
    g.FillPath(&b, &p);
    // 九宫格导航意象：3×3 白色小方块，中心一颗橙色圆点
    const float cell = sz * 0.145f, gap = sz * 0.128f;
    const float total = cell * 3.0f + gap * 2.0f;
    const float ox = x + (sz - total) * 0.5f, oy = y + (sz - total) * 0.5f;
    SolidBrush wb(Color(238, 255, 255, 255));
    SolidBrush ob(Color(255, 255, 198, 86));
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 3; ++c) {
            const float gx = ox + (float)c * (cell + gap), gy = oy + (float)r * (cell + gap);
            if (r == 1 && c == 1) {
                g.FillEllipse(&ob, gx - cell * 0.1f, gy - cell * 0.1f, cell * 1.2f, cell * 1.2f);
            } else {
                GraphicsPath cp;
                RoundPath(cp, gx, gy, cell, cell, cell * 0.28f);
                g.FillPath(&wb, &cp);
            }
        }
    }
}

void PaintNavWidget(Graphics& g, St& s, int w, int h) {
    const int lv = s.sizeLevel;
    const Color ink(255, 20, 28, 46);
    const Color sub(255, 84, 94, 114);
    const Color acc(255, 64, 120, 246);
    DrawCardBase(g, w, h, Color(255, 255, 255, 255), Color(255, 230, 240, 255), Color(255, 110, 166, 252), 16.0f);

    const NavTileDef* sites = NavSites();   // 中/大卡片上的站点可直接点击打开对应网址（见 HitKey / OnKey；随界面语言切换）
    const int hotIdx = (s.hotKey >= 300 && s.hotKey < 308) ? s.hotKey - 300 : -1;
    const int prsIdx = (s.pressKey >= 300 && s.pressKey < 308) ? s.pressKey - 300 : -1;
    auto drawTile = [&](int idx, float cx, float cy, float sz, float fs) {
        const NavTileDef& t = sites[idx];
        LinearGradientBrush b(PointF(cx - sz * 0.5f, cy - sz * 0.5f), PointF(cx + sz * 0.5f, cy + sz * 0.5f), t.c1, t.c2);
        GraphicsPath p;
        RoundPath(p, cx - sz * 0.5f, cy - sz * 0.5f, sz, sz, sz * 0.27f);
        g.FillPath(&b, &p);
        TextIn(g, t.glyph, RectF(cx - sz * 0.5f, cy - sz * 0.5f - 1.0f, sz, sz), fs, Color(255, 255, 255, 255), 1, 1, 1);
    };

    if (lv == 0) {
        // 小：210×90 胶囊（内容居中偏移 15,15）
        DrawNavAppIcon(g, 26.0f, 27.0f, 36.0f, 10.0f);
        TextIn(g, Tr(L"网址导航", L"Quick Links"), RectF(71.0f, 21.0f, 130.0f, 24.0f), 15.5f, ink, 1, 0, 0);
        TextIn(g, Tr(L"常用网址 一键直达", L"Your favorite sites"), RectF(71.0f, 44.0f, 130.0f, 20.0f), 11.5f, sub, 0, 0, 0);
        return;
    }

    if (lv == 1) {
        // 中：180×180 方形，4×2 站点九宫格
        DrawNavAppIcon(g, 14.0f, 12.0f, 26.0f, 8.0f);
        const bool en = UiIsEN();
        TextIn(g, Tr(L"网址导航", L"Quick Links"), RectF(48.0f, 12.0f, 110.0f, 26.0f), en ? 13.5f : 16.0f, ink, 1, 0, 0);
        TextIn(g, Tr(L"8 个站点", L"8 sites"), en ? RectF((float)w - 48.0f, 16.0f, 40.0f, 18.0f) : RectF((float)w - 74.0f, 16.0f, 62.0f, 18.0f), 10.5f, sub, 0, 2, 0);
        const float cw = ((float)w - 16.0f) / 4.0f;
        const float rowCy[2] = { 62.0f, 114.0f };
        for (int i = 0; i < 8; ++i) {
            const int r = i / 4, c = i % 4;
            const float cx = 8.0f + cw * ((float)c + 0.5f);
            const bool hot = (i == hotIdx), prs = (i == prsIdx);
            if (hot || prs) {
                // 悬停/按下高亮底（提示站点可点击）
                GraphicsPath hp;
                RoundPath(hp, 8.0f + cw * (float)c + 2.0f, rowCy[r] - 20.0f, cw - 4.0f, 53.0f, 10.0f);
                SolidBrush hb(prs ? Color(58, 64, 120, 246) : Color(28, 64, 120, 246));
                g.FillPath(&hb, &hp);
            }
            drawTile(i, cx, rowCy[r], hot ? 32.5f : 30.0f, hot ? 14.0f : 13.0f);
            TextIn(g, sites[i].name, en ? RectF(cx - 20.5f, rowCy[r] + 17.0f, 41.0f, 16.0f) : RectF(cx - 24.0f, rowCy[r] + 17.0f, 48.0f, 16.0f),
                   en ? (hot ? 9.0f : 8.5f) : (hot ? 11.0f : 10.5f), Color(255, 52, 60, 78), 0, 1, 0);
        }
        TextIn(g, Tr(L"单击站点直达 · 双击打开导航", L"Click a site · Double-click for all"), RectF(0.0f, 153.0f, (float)w, 18.0f), 10.0f, Color(255, 116, 126, 144), 0, 1, 1);
        return;
    }

    // 大：420×180 横版，左侧信息卡 + 右侧 4×2 站点
    FillRound(g, 10.0f, 10.0f, 140.0f, 160.0f, 14.0f, Color(135, 255, 255, 255));
    StrokeRound(g, 10.5f, 10.5f, 139.0f, 159.0f, 14.0f, Color(60, 90, 110, 140));
    DrawNavAppIcon(g, 24.0f, 22.0f, 42.0f, 12.0f);
    TextIn(g, Tr(L"网址导航", L"Quick Links"), RectF(24.0f, 72.0f, 116.0f, 30.0f), UiIsEN() ? 17.0f : 20.0f, ink, 1, 0, 0);
    TextIn(g, Tr(L"常用网址 一键直达", L"One-click favorites"), RectF(24.0f, 103.0f, 120.0f, 20.0f), 12.0f, sub, 0, 0, 0);
    FillRound(g, 24.0f, 130.0f, 100.0f, 26.0f, 13.0f, Color(34, acc.GetR(), acc.GetG(), acc.GetB()));
    TextIn(g, Tr(L"双击打开完整导航", L"Full navigator"), RectF(24.0f, 130.0f, 100.0f, 25.0f), 10.5f, acc, 1, 1, 1);
    const float gx0 = 166.0f, cellW = ((float)w - gx0 - 10.0f) / 4.0f;
    const float rowCy[2] = { 52.0f, 116.0f };
    for (int i = 0; i < 8; ++i) {
        const int r = i / 4, c = i % 4;
        const float cx = gx0 + cellW * ((float)c + 0.5f);
        const bool hot = (i == hotIdx), prs = (i == prsIdx);
        if (hot || prs) {
            GraphicsPath hp;
            RoundPath(hp, gx0 + cellW * (float)c + 3.0f, rowCy[r] - 25.0f, cellW - 6.0f, 64.0f, 12.0f);
            SolidBrush hb(prs ? Color(58, 64, 120, 246) : Color(28, 64, 120, 246));
            g.FillPath(&hb, &hp);
        }
        drawTile(i, cx, rowCy[r], hot ? 41.0f : 38.0f, hot ? 17.2f : 16.0f);
        TextIn(g, sites[i].name, RectF(cx - 30.0f, rowCy[r] + 21.0f, 60.0f, 18.0f), hot ? 12.6f : 12.0f, Color(255, 48, 56, 76), 0, 1, 0);
    }
}

// ---------------------------------------------------------------- 系统状态（CPU / 内存 / 电池）
static ULONGLONG FileTimeU64(const FILETIME& ft) {
    ULARGE_INTEGER u;
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return u.QuadPart;
}

static HQUERY s_gpuQuery = nullptr;
static HCOUNTER s_gpuCounter = nullptr;
static bool s_gpuQueryInit = false;

void PollGpuUsage(St& s) {
    if (!s_gpuQueryInit) {
        s_gpuQueryInit = true;
        if (PdhOpenQueryW(nullptr, 0, &s_gpuQuery) == ERROR_SUCCESS &&
            PdhAddEnglishCounterW(s_gpuQuery, L"\\GPU Engine(*)\\Utilization Percentage", 0, &s_gpuCounter) == ERROR_SUCCESS) {
            PdhCollectQueryData(s_gpuQuery);   // 首次采样只用于建立基线
        } else {
            if (s_gpuQuery) { PdhCloseQuery(s_gpuQuery); s_gpuQuery = nullptr; }
            s_gpuCounter = nullptr;
        }
        return;
    }
    if (!s_gpuQuery || !s_gpuCounter) return;
    if (PdhCollectQueryData(s_gpuQuery) != ERROR_SUCCESS) return;
    DWORD bufSize = 0, itemCount = 0;
    PDH_STATUS st = PdhGetFormattedCounterArrayW(s_gpuCounter, PDH_FMT_DOUBLE, &bufSize, &itemCount, nullptr);
    const PDH_STATUS pdhMore = (PDH_STATUS)0x800007D2L;   // PDH_MORE_DATA
    if (st != pdhMore || bufSize == 0) return;
    std::vector<BYTE> buf(bufSize);
    PDH_FMT_COUNTERVALUE_ITEM_W* items = (PDH_FMT_COUNTERVALUE_ITEM_W*)buf.data();
    if (PdhGetFormattedCounterArrayW(s_gpuCounter, PDH_FMT_DOUBLE, &bufSize, &itemCount, items) != ERROR_SUCCESS) return;
    double sum = 0.0;
    for (DWORD i = 0; i < itemCount; ++i) {
        const DWORD cs = items[i].FmtValue.CStatus;
        if (cs == 0 || cs == 1)   // PDH_CSTATUS_VALID_DATA / PDH_CSTATUS_NEW_DATA
            sum += items[i].FmtValue.doubleValue;
    }
    s.sysGpu = (float)max(0.0, min(100.0, sum));
    s.sysGpuOk = true;
}

static IWbemServices* WmiOpenNamespace(const wchar_t* ns) {
    IWbemLocator* loc = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WbemLocator, nullptr, CLSCTX_INPROC_SERVER, IID_IWbemLocator, (void**)&loc)) || !loc) return nullptr;
    BSTR bns = SysAllocString(ns);
    IWbemServices* svc = nullptr;
    const HRESULT hr = loc->ConnectServer(bns, nullptr, nullptr, nullptr, 0, nullptr, nullptr, &svc);
    SysFreeString(bns);
    loc->Release();
    if (FAILED(hr) || !svc) return nullptr;
    CoSetProxyBlanket(svc, RPC_C_AUTHN_WINNT, RPC_C_AUTHZ_NONE, nullptr, RPC_C_AUTHN_LEVEL_CALL, RPC_C_IMP_LEVEL_IMPERSONATE, nullptr, EOAC_NONE);
    return svc;
}

// CPU 温度：优先 ACPI 热区（MSAcpi_ThermalZoneTemperature，单位 0.1K）；其次读取正在运行的 LibreHardwareMonitor / OpenHardwareMonitor 的温度传感器
static bool ReadCpuTempWmi(float& out) {
    out = 0.0f;
    {
        IWbemServices* svc = WmiOpenNamespace(L"ROOT\\WMI");
        if (svc) {
            IEnumWbemClassObject* en = nullptr;
            BSTR lang = SysAllocString(L"WQL");
            BSTR q = SysAllocString(L"SELECT CurrentTemperature FROM MSAcpi_ThermalZoneTemperature");
            const HRESULT hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
            SysFreeString(lang); SysFreeString(q);
            double best = 0.0;
            if (SUCCEEDED(hr) && en) {
                for (;;) {
                    IWbemClassObject* obj = nullptr;
                    ULONG ret = 0;
                    if (en->Next(1500, 1, &obj, &ret) != S_OK || ret != 1 || !obj) break;
                    VARIANT v; VariantInit(&v);
                    if (SUCCEEDED(obj->Get(L"CurrentTemperature", 0, &v, nullptr, nullptr))) {
                        double raw = 0.0;
                        if (v.vt == VT_I4) raw = (double)v.lVal;
                        else if (v.vt == VT_UI4) raw = (double)v.ulVal;
                        else if (v.vt == VT_R8) raw = v.dblVal;
                        VariantClear(&v);
                        const double c = raw / 10.0 - 273.15;
                        if (c > 1.0 && c < 125.0 && c > best) best = c;
                    }
                    obj->Release();
                }
                en->Release();
            }
            svc->Release();
            if (best > 0.0) { out = (float)best; return true; }
        }
    }
    const wchar_t* namespaces[] = { L"root\\LibreHardwareMonitor", L"root\\OpenHardwareMonitor" };
    for (const wchar_t* ns : namespaces) {
        IWbemServices* svc = WmiOpenNamespace(ns);
        if (!svc) continue;
        IEnumWbemClassObject* en = nullptr;
        BSTR lang = SysAllocString(L"WQL");
        BSTR q = SysAllocString(L"SELECT Name, Value FROM Sensor");
        const HRESULT hr = svc->ExecQuery(lang, q, WBEM_FLAG_FORWARD_ONLY | WBEM_FLAG_RETURN_IMMEDIATELY, nullptr, &en);
        SysFreeString(lang); SysFreeString(q);
        double best = 0.0;
        if (SUCCEEDED(hr) && en) {
            for (;;) {
                IWbemClassObject* obj = nullptr;
                ULONG ret = 0;
                if (en->Next(1000, 1, &obj, &ret) != S_OK || ret != 1 || !obj) break;
                VARIANT vn, vv; VariantInit(&vn); VariantInit(&vv);
                std::wstring sname;
                double val = 0.0; bool haveVal = false;
                if (SUCCEEDED(obj->Get(L"Name", 0, &vn, nullptr, nullptr)) && vn.vt == VT_BSTR && vn.bstrVal) sname = vn.bstrVal;
                if (SUCCEEDED(obj->Get(L"Value", 0, &vv, nullptr, nullptr))) {
                    if (vv.vt == VT_R4) { val = vv.fltVal; haveVal = true; }
                    else if (vv.vt == VT_R8) { val = vv.dblVal; haveVal = true; }
                    else if (vv.vt == VT_I4) { val = (double)vv.lVal; haveVal = true; }
                }
                if (haveVal && val > 1.0 && val < 125.0) {
                    std::wstring low = sname;
                    for (wchar_t& c : low) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
                    const bool isCpu = (low.find(L"cpu") != std::wstring::npos || low.find(L"tctl") != std::wstring::npos ||
                                         low.find(L"tdie") != std::wstring::npos || low.find(L"package") != std::wstring::npos);
                    const bool bad = (low.find(L"gpu") != std::wstring::npos || low.find(L"vrm") != std::wstring::npos || low.find(L"ssd") != std::wstring::npos);
                    if (isCpu && !bad && val > best) best = val;
                }
                VariantClear(&vn); VariantClear(&vv);
                obj->Release();
            }
            en->Release();
        }
        svc->Release();
        if (best > 0.0) { out = (float)best; return true; }
    }
    return false;
}

// CPU 温度辅助程序：随程序分发的 WmCpuTemp.exe（LibreHardwareMonitor + WinRing0 内核驱动）
// 首次运行注册一次开机自启的 R0WmCpuTemp 驱动服务，之后以普通权限直接读取 CPU 封装温度。
// 采用常驻 --serve 模式：驱动只加载一次，每秒输出一行温度，避免每 4 秒重复安装/卸载驱动和反复提权。
static HANDLE g_cpuHelperProc = nullptr;
static HANDLE g_cpuHelperPipe = nullptr;
static std::string g_cpuHelperBuf;
static float g_cpuHelperLast = 0.0f;
static ULONGLONG g_cpuHelperLastTick = 0;

static void CloseCpuTempHelper() {
    if (g_cpuHelperPipe) { CloseHandle(g_cpuHelperPipe); g_cpuHelperPipe = nullptr; }
    if (g_cpuHelperProc) { CloseHandle(g_cpuHelperProc); g_cpuHelperProc = nullptr; }
    g_cpuHelperBuf.clear();
    g_cpuHelperLast = 0.0f;
    g_cpuHelperLastTick = 0;
}

static bool StartCpuTempHelper() {
    wchar_t exe[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    wchar_t* slash = wcsrchr(exe, L'\\');
    if (!slash) return false;
    *(slash + 1) = 0;
    const std::wstring helper = std::wstring(exe) + L"WmCpuTemp.exe";
    if (GetFileAttributesW(helper.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = wr;
    si.hStdError = wr;
    wchar_t cmd[600] = {};
    swprintf(cmd, 600, L"\"%ls\" --serve --parent %lu", helper.c_str(), (unsigned long)GetCurrentProcessId());
    std::vector<wchar_t> cmdbuf(cmd, cmd + wcslen(cmd) + 1);
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(helper.c_str(), cmdbuf.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return false; }
    CloseHandle(pi.hThread);
    g_cpuHelperProc = pi.hProcess;
    g_cpuHelperPipe = rd;
    g_cpuHelperBuf.clear();
    g_cpuHelperLast = 0.0f;
    g_cpuHelperLastTick = 0;
    return true;
}

// 非阻塞读取管道中的最新温度；首次启动最多等待几秒拿到第一个采样
static bool DrainCpuTempHelper(ULONGLONG maxWaitMs, float& out) {
    out = 0.0f;
    const ULONGLONG start = GetTickCount64();
    for (;;) {
        DWORD avail = 0;
        if (g_cpuHelperPipe && PeekNamedPipe(g_cpuHelperPipe, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            char tmp[512];
            DWORD want = (DWORD)min((size_t)sizeof(tmp), (size_t)avail);
            DWORD got = 0;
            if (ReadFile(g_cpuHelperPipe, tmp, want, &got, nullptr) && got > 0) {
                g_cpuHelperBuf.append(tmp, got);
                if (g_cpuHelperBuf.size() > 4096) g_cpuHelperBuf.erase(0, g_cpuHelperBuf.size() - 2048);
            }
        }
        size_t nl = 0;
        while ((nl = g_cpuHelperBuf.find('\n')) != std::string::npos) {
            std::string line = g_cpuHelperBuf.substr(0, nl);
            g_cpuHelperBuf.erase(0, nl + 1);
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.pop_back();
            if (line.empty()) continue;
            char* endp = nullptr;
            const double v = strtod(line.c_str(), &endp);
            if (endp && endp != line.c_str() && v > 1.0 && v < 130.0) {
                g_cpuHelperLast = (float)v;
                g_cpuHelperLastTick = GetTickCount64();
            }
        }
        if (g_cpuHelperLastTick && GetTickCount64() - g_cpuHelperLastTick <= 15000) { out = g_cpuHelperLast; return true; }
        if (GetTickCount64() - start >= maxWaitMs) break;
        Sleep(40);
    }
    return false;
}

static bool ReadCpuTempHelper(float& out) {
    out = 0.0f;
    if (g_cpuHelperProc && WaitForSingleObject(g_cpuHelperProc, 0) != WAIT_TIMEOUT) CloseCpuTempHelper();
    const bool startedNow = (g_cpuHelperProc == nullptr);
    if (startedNow && !StartCpuTempHelper()) return false;
    // 已有常驻进程时立刻取最新值；刚启动时等首拍（含首次安装驱动服务的短暂提权）
    return DrainCpuTempHelper(startedNow ? 6000 : 0, out);
}

// GPU 温度：调用系统自带 nvidia-smi（NVIDIA 显卡驱动附带），无窗口、带超时
static bool ReadNvidiaGpuTemp(float& out) {
    out = 0.0f;
    wchar_t sys[MAX_PATH] = {};
    const UINT n = GetSystemDirectoryW(sys, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    const std::wstring exe = std::wstring(sys) + L"\\nvidia-smi.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    SECURITY_ATTRIBUTES sa = { sizeof(sa), nullptr, TRUE };
    HANDLE rd = nullptr, wr = nullptr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = wr;
    si.hStdError = wr;
    PROCESS_INFORMATION pi = {};
    wchar_t cmd[] = L"nvidia-smi.exe --query-gpu=temperature.gpu --format=csv,noheader,nounits";
    const BOOL ok = CreateProcessW(exe.c_str(), cmd, nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return false; }
    bool got = false;
    if (WaitForSingleObject(pi.hProcess, 1600) == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
    } else {
        DWORD avail = 0;
        char buf[256] = {};
        if (PeekNamedPipe(rd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0) {
            DWORD rdBytes = 0;
            if (ReadFile(rd, buf, min((DWORD)(sizeof(buf) - 1), avail), &rdBytes, nullptr) && rdBytes > 0) {
                const int v = atoi(buf);
                if (v > 0 && v < 130) { out = (float)v; got = true; }
            }
        }
    }
    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return got;
}

static volatile LONG g_tempBusy = 0;
static ULONGLONG g_lastTempPoll = 0;
static float g_cpuTempCached = 0.0f, g_gpuTempCached = 0.0f;
static bool g_cpuTempOkCached = false, g_gpuTempOkCached = false;

static DWORD WINAPI TempPollThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    float ct = 0.0f, gt = 0.0f;
    bool cok = ReadCpuTempHelper(ct);
    if (!cok) cok = ReadCpuTempWmi(ct);
    const bool gok = ReadNvidiaGpuTemp(gt);
    g_cpuTempCached = ct; g_cpuTempOkCached = cok;
    g_gpuTempCached = gt; g_gpuTempOkCached = gok;
    CoUninitialize();
    InterlockedExchange(&g_tempBusy, 0);
    return 0;
}

void UpdateSystemStatus(St& s) {
    FILETIME fi = {}, fk = {}, fu = {};
    if (GetSystemTimes(&fi, &fk, &fu)) {
        const ULONGLONG idle = FileTimeU64(fi), kern = FileTimeU64(fk), user = FileTimeU64(fu);
        if (s.sysInit && kern > s.sysLastKernel && user > s.sysLastUser) {
            const double dIdle = (double)(idle - s.sysLastIdle);
            const double dKern = (double)(kern - s.sysLastKernel);
            const double dUser = (double)(user - s.sysLastUser);
            const double total = dKern + dUser;   // kernel 时间包含 idle
            if (total > 0.0) {
                float cpu = (float)((1.0 - dIdle / total) * 100.0);
                cpu = max(0.0f, min(100.0f, cpu));
                s.sysCpu = (s.sysHistCount == 0) ? cpu : (s.sysCpu * 0.55f + cpu * 0.45f);
                s.sysHist[s.sysHistPos] = s.sysCpu;
                s.sysHistPos = (s.sysHistPos + 1) % 40;
                if (s.sysHistCount < 40) ++s.sysHistCount;
            }
        }
        s.sysLastIdle = idle; s.sysLastKernel = kern; s.sysLastUser = user;
        s.sysInit = true;
    }
    MEMORYSTATUSEX ms = {};
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms) && ms.ullTotalPhys > 0) {
        s.sysMemTotalGB = (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0);
        s.sysMemAvailGB = (double)ms.ullAvailPhys / (1024.0 * 1024.0 * 1024.0);
        float pct = (float)((1.0 - (double)ms.ullAvailPhys / (double)ms.ullTotalPhys) * 100.0);
        s.sysMemPct = max(0.0f, min(100.0f, pct));
    }
    PollGpuUsage(s);
    // CPU / GPU 温度：后台线程读取，避免阻塞 UI；每 4 秒刷新一次
    const ULONGLONG nowTick = GetTickCount64();
    if (nowTick - g_lastTempPoll >= 4000) {
        if (InterlockedCompareExchange(&g_tempBusy, 1, 0) == 0) {
            g_lastTempPoll = nowTick;
            HANDLE th = CreateThread(nullptr, 0, TempPollThread, nullptr, 0, nullptr);
            if (th) CloseHandle(th);
            else InterlockedExchange(&g_tempBusy, 0);
        }
    }
    s.sysCpuTempOk = g_cpuTempOkCached;
    s.sysCpuTemp = g_cpuTempCached;
    s.sysGpuTempOk = g_gpuTempOkCached;
    s.sysGpuTemp = g_gpuTempCached;
}

std::wstring SysTempText(bool ok, float v) {
    if (!ok || v <= 0.0f) return L"--°C";
    wchar_t b[20] = {};
    swprintf(b, 20, L"%.0f°C", v);
    return b;
}

Color SysTempColor(bool ok, float v, float warn, float hot) {
    if (!ok || v <= 0.0f) return Color(255, 136, 140, 148);
    if (v >= hot) return Color(255, 255, 104, 104);
    if (v >= warn) return Color(255, 255, 190, 86);
    return Color(255, 118, 226, 190);
}

std::wstring SysGb(double v, int dec) {
    wchar_t b[32] = {};
    swprintf(b, 32, L"%.*fGB", dec, v);
    return b;
}

std::wstring SysMemoryText(const St& s) {
    wchar_t b[64] = {};
    swprintf(b, 64, L"%ls: %ls", Tr(L"内存", L"RAM"), SysGb(s.sysMemTotalGB, s.sysMemTotalGB >= 9.5 ? 0 : 1).c_str());
    return b;
}

Color SysGpuColor(const St& s) {
    if (!s.sysGpuOk) return Color(255, 150, 154, 160);
    if (s.sysGpu >= 85.0f) return Color(255, 255, 104, 104);
    if (s.sysGpu >= 50.0f) return Color(255, 255, 190, 86);
    return Color(255, 156, 132, 250);
}

void DrawSysPanel(Graphics& g, float x, float y, float w, float h, float r, bool inner) {
    LinearGradientBrush b(PointF(x, y), PointF(x, y + h),
                          inner ? Color(255, 62, 64, 68) : Color(244, 38, 40, 44),
                          inner ? Color(255, 49, 51, 55) : Color(244, 27, 29, 33));
    GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    g.FillPath(&b, &p);
    Pen pen(inner ? Color(46, 255, 255, 255) : Color(74, 255, 255, 255), 1.0f);
    g.DrawPath(&pen, &p);
}

void DrawSysCpuIcon(Graphics& g, float x, float y, float sz, const Color& c) {
    const float lw = max(1.0f, sz * 0.075f);
    Pen pen(c, lw);
    const float pad = sz * 0.24f;
    GraphicsPath p;
    RoundPath(p, x + pad, y + pad, sz - pad * 2.0f, sz - pad * 2.0f, sz * 0.12f);
    g.DrawPath(&pen, &p);
    GraphicsPath p2;
    RoundPath(p2, x + sz * 0.39f, y + sz * 0.39f, sz * 0.22f, sz * 0.22f, sz * 0.04f);
    g.DrawPath(&pen, &p2);
    for (int i = 0; i < 3; ++i) {
        const float o = x + sz * (0.30f + 0.20f * i);
        g.DrawLine(&pen, o, y + sz * 0.05f, o, y + pad);
        g.DrawLine(&pen, o, y + sz - pad, o, y + sz * 0.95f);
        const float v = y + sz * (0.30f + 0.20f * i);
        g.DrawLine(&pen, x + sz * 0.05f, v, x + pad, v);
        g.DrawLine(&pen, x + sz - pad, v, x + sz * 0.95f, v);
    }
}

void DrawSysMemIcon(Graphics& g, float x, float y, float sz, const Color& c) {
    const float lw = max(1.0f, sz * 0.085f);
    Pen pen(c, lw);
    GraphicsPath p;
    RoundPath(p, x + 1.0f, y + sz * 0.18f, sz - 2.0f, sz * 0.56f, sz * 0.10f);
    g.DrawPath(&pen, &p);
    for (int i = 0; i < 4; ++i) {
        const float o = x + sz * (0.22f + 0.19f * i);
        g.DrawLine(&pen, o, y + sz * 0.74f, o, y + sz * 0.92f);
    }
}

void DrawSysGpuIcon(Graphics& g, float x, float y, float sz, const Color& c) {
    const float lw = max(1.0f, sz * 0.075f);
    Pen pen(c, lw);
    // 显卡外框
    GraphicsPath p;
    RoundPath(p, x + 1.0f, y + sz * 0.18f, sz - 2.0f, sz * 0.56f, sz * 0.12f);
    g.DrawPath(&pen, &p);
    // 左侧风扇
    const float fr = sz * 0.16f;
    const float fx = x + sz * 0.32f, fy = y + sz * 0.46f;
    g.DrawEllipse(&pen, fx - fr, fy - fr, fr * 2.0f, fr * 2.0f);
    SolidBrush dot(c);
    g.FillEllipse(&dot, fx - fr * 0.34f, fy - fr * 0.34f, fr * 0.68f, fr * 0.68f);
    // 右侧散热鳍片
    for (int i = 0; i < 3; ++i) {
        const float lx = x + sz * (0.62f + 0.10f * i);
        g.DrawLine(&pen, lx, y + sz * 0.32f, lx, y + sz * 0.58f);
    }
    // 底部金手指
    g.DrawLine(&pen, x + sz * 0.38f, y + sz * 0.74f, x + sz * 0.38f, y + sz * 0.90f);
    g.DrawLine(&pen, x + sz * 0.62f, y + sz * 0.74f, x + sz * 0.62f, y + sz * 0.90f);
}

void DrawSysBar(Graphics& g, float x, float y, float w, float h, float pct, const Color& fill) {
    FillRound(g, x, y, w, h, h * 0.5f, Color(255, 24, 26, 30));
    const float frac = max(0.0f, min(1.0f, pct / 100.0f));
    if (frac > 0.005f) {
        float fw = w * frac;
        fw = max(fw, min(w, h * 2.2f));
        FillRound(g, x, y, fw, h, h * 0.5f, fill);
    }
}

void DrawSysSpark(Graphics& g, const St& s, float x, float y, float w, float h, const Color& col) {
    if (s.sysHistCount <= 0 || h <= 2.0f) return;
    float maxV = 0.0f;
    for (int i = 0; i < s.sysHistCount; ++i) maxV = max(maxV, s.sysHist[i]);
    const float range = max(20.0f, maxV * 1.15f);
    const int start = (s.sysHistPos - s.sysHistCount + 40) % 40;
    std::vector<PointF> pts;
    pts.reserve(s.sysHistCount);
    for (int i = 0; i < s.sysHistCount; ++i) {
        const float v = s.sysHist[(start + i) % 40];
        const float px = x + (s.sysHistCount <= 1 ? 0.0f : w * (float)i / (float)(s.sysHistCount - 1));
        float py = y + h - (max(0.0f, min(100.0f, v)) / range) * h;
        py = max(y, min(y + h, py));
        pts.push_back(PointF(px, py));
    }
    Pen pen(col, 1.8f);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    if (pts.size() == 1) {
        SolidBrush b(col);
        g.FillEllipse(&b, pts[0].X - 1.3f, pts[0].Y - 1.3f, 2.6f, 2.6f);
    } else if (pts.size() == 2) {
        g.DrawLine(&pen, pts[0], pts[1]);
    } else {
        g.DrawCurve(&pen, pts.data(), (INT)pts.size(), 0.5f);
    }
}

void PaintSysCpuCard(Graphics& g, const St& s, float x, float y, float w, float h, float fs) {
    const Color ink(255, 246, 247, 249);
    DrawSysPanel(g, x, y, w, h, 10.0f, true);
    const float iconSz = max(11.0f, fs * 1.12f);
    const float hy = y + 6.0f;
    DrawSysCpuIcon(g, x + 10.0f, hy, iconSz, ink);
    TextIn(g, L"CPU", RectF(x + 12.0f + iconSz, hy, 38.0f, 20.0f), fs, ink, 1, 0, 1);
    TextIn(g, SysTempText(s.sysCpuTempOk, s.sysCpuTemp), RectF(x + 12.0f + iconSz + 36.0f, hy - 0.5f, 56.0f, 20.0f), max(9.5f, fs - 1.0f),
           SysTempColor(s.sysCpuTempOk, s.sysCpuTemp, 70.0f, 85.0f), 1, 0, 1);
    wchar_t pct[24] = {};
    swprintf(pct, 24, L"%.1f%%", s.sysCpu);
    TextIn(g, pct, RectF(x + w - 78.0f, hy, 68.0f, 20.0f), fs, ink, 0, 2, 1);
    const float barY = hy + max(18.0f, fs + 7.0f);
    DrawSysBar(g, x + 12.0f, barY, w - 24.0f, 4.0f, s.sysCpu, Color(255, 248, 249, 250));
    const float chartY = barY + 10.0f;
    const float chartBottom = y + h - 9.0f;
    if (chartBottom - chartY > 6.0f)
        DrawSysSpark(g, s, x + 12.0f, chartY, w - 24.0f, chartBottom - chartY, Color(255, 86, 182, 240));
}

void PaintSysMemCard(Graphics& g, const St& s, float x, float y, float w, float h, float fs) {
    const Color ink(255, 246, 247, 249);
    DrawSysPanel(g, x, y, w, h, 10.0f, true);
    const float iconSz = max(11.0f, fs * 1.05f);
    const float hy = y + 5.5f;
    DrawSysMemIcon(g, x + 10.0f, hy, iconSz, ink);
    TextIn(g, SysMemoryText(s), RectF(x + 12.0f + iconSz, hy, w - iconSz - 82.0f, 20.0f), fs, ink, 1, 0, 1);
    wchar_t pct[24] = {};
    swprintf(pct, 24, L"%.1f%%", s.sysMemPct);
    TextIn(g, pct, RectF(x + w - 76.0f, hy, 66.0f, 20.0f), fs, ink, 0, 2, 1);
    const float barY = hy + max(18.0f, fs + 6.5f);
    DrawSysBar(g, x + 12.0f, barY, w - 24.0f, 4.0f, s.sysMemPct, Color(255, 84, 226, 246));
    if (h >= 40.0f) {
        const std::wstring avail = std::wstring(Tr(L"可用: ", L"Available: ")) + SysGb(s.sysMemAvailGB, 2);
        TextIn(g, avail, RectF(x + 12.0f, barY + 5.0f, w - 24.0f, 17.0f), max(9.0f, fs - 1.5f),
               Color(255, 168, 172, 178), 0, 0, 0);
    }
}

void PaintSysGpuCard(Graphics& g, const St& s, float x, float y, float w, float h, float fs) {
    const Color ink(255, 246, 247, 249);
    DrawSysPanel(g, x, y, w, h, 10.0f, true);
    const float iconSz = max(13.0f, fs * 1.35f);
    const float hy = y + (h >= 54.0f ? 6.0f : 3.5f);
    const Color gc = SysGpuColor(s);
    DrawSysGpuIcon(g, x + 10.0f, hy, iconSz, ink);
    TextIn(g, L"GPU", RectF(x + 14.0f + iconSz, hy, 38.0f, 20.0f), fs, ink, 1, 0, 1);
    TextIn(g, SysTempText(s.sysGpuTempOk, s.sysGpuTemp), RectF(x + 14.0f + iconSz + 36.0f, hy - 0.5f, 52.0f, 20.0f), max(9.0f, fs - 1.2f),
           SysTempColor(s.sysGpuTempOk, s.sysGpuTemp, 65.0f, 80.0f), 1, 0, 1);
    wchar_t pct[24] = {};
    if (s.sysGpuOk) swprintf(pct, 24, L"%.1f%%", s.sysGpu);
    else lstrcpyW(pct, L"--");
    TextIn(g, pct, RectF(x + w - 76.0f, hy, 66.0f, 20.0f), fs, ink, 0, 2, 1);
    const float barY = (h >= 54.0f) ? (y + h - 17.0f) : (y + h - 10.0f);
    DrawSysBar(g, x + 12.0f, barY, w - 24.0f, 4.0f, s.sysGpuOk ? s.sysGpu : 0.0f, gc);
}

void PaintSystemStatus(Graphics& g, St& s, int w, int h) {
    const float W = (float)w, H = (float)h;
    const Color ink(255, 246, 247, 249);

    if (s.sizeLevel == 0) {
        // 小：210×90，深色卡片 + 三个迷你指标（CPU / 内存 / GPU）
        const float cardH = H;
        DrawSysPanel(g, 0.0f, 0.0f, W, cardH, 14.0f, false);
        const float pad = 6.0f, gap = 5.0f;
        const float cw = (W - pad * 2.0f - gap * 2.0f) / 3.0f;
        const float ch = cardH - pad * 2.0f;
        for (int i = 0; i < 3; ++i) DrawSysPanel(g, pad + i * (cw + gap), pad, cw, ch, 8.0f, true);
        const float x0 = pad, x1 = pad + cw + gap, x2 = pad + 2.0f * (cw + gap);
        const float y0 = pad;
        // CPU
        DrawSysCpuIcon(g, x0 + 5.0f, y0 + 6.0f, 11.0f, ink);
        TextIn(g, L"CPU", RectF(x0 + 19.0f, y0 + 3.0f, cw - 22.0f, 16.0f), 9.5f, ink, 1, 0, 1);
        wchar_t cpuT[24] = {};
        swprintf(cpuT, 24, L"%.1f%%", s.sysCpu);
        TextIn(g, cpuT, RectF(x0 + 4.0f, y0 + 19.0f, cw - 8.0f, 18.0f), 12.0f, ink, 1, 0, 0);
        TextIn(g, SysTempText(s.sysCpuTempOk, s.sysCpuTemp), RectF(x0 + 4.0f, y0 + 36.0f, cw - 8.0f, 15.0f), 9.8f,
               SysTempColor(s.sysCpuTempOk, s.sysCpuTemp, 70.0f, 85.0f), 1, 0, 0);
        DrawSysSpark(g, s, x0 + 5.0f, y0 + 52.0f, cw - 10.0f, max(4.0f, ch - 55.0f), Color(255, 86, 182, 240));
        // 内存
        DrawSysMemIcon(g, x1 + 5.0f, y0 + 6.0f, 11.0f, ink);
        TextIn(g, Tr(L"内存", L"RAM"), RectF(x1 + 19.0f, y0 + 3.0f, cw - 21.0f, 16.0f), 9.5f, ink, 1, 0, 1);
        wchar_t memT[24] = {};
        swprintf(memT, 24, L"%.1f%%", s.sysMemPct);
        TextIn(g, memT, RectF(x1 + 4.0f, y0 + 20.0f, cw - 8.0f, 18.0f), 12.0f, ink, 1, 0, 0);
        DrawSysBar(g, x1 + 5.0f, y0 + ch - 15.0f, cw - 10.0f, 3.5f, s.sysMemPct, Color(255, 84, 226, 246));
        // GPU
        DrawSysGpuIcon(g, x2 + 4.0f, y0 + 5.0f, 12.0f, ink);
        TextIn(g, L"GPU", RectF(x2 + 19.0f, y0 + 3.0f, cw - 21.0f, 16.0f), 9.5f, ink, 1, 0, 1);
        wchar_t gpuT[24] = {};
        if (s.sysGpuOk) swprintf(gpuT, 24, L"%.1f%%", s.sysGpu); else lstrcpyW(gpuT, L"--");
        TextIn(g, gpuT, RectF(x2 + 4.0f, y0 + 19.0f, cw - 8.0f, 18.0f), 12.0f, ink, 1, 0, 0);
        TextIn(g, SysTempText(s.sysGpuTempOk, s.sysGpuTemp), RectF(x2 + 4.0f, y0 + 36.0f, cw - 8.0f, 15.0f), 9.8f,
               SysTempColor(s.sysGpuTempOk, s.sysGpuTemp, 65.0f, 80.0f), 1, 0, 0);
        DrawSysBar(g, x2 + 5.0f, y0 + ch - 15.0f, cw - 10.0f, 3.5f, s.sysGpuOk ? s.sysGpu : 0.0f, SysGpuColor(s));
        return;
    }

    if (s.sizeLevel == 1) {
        // 中：210×180，纵向堆叠 CPU / 内存 / GPU
        const float cardH = H;
        DrawSysPanel(g, 0.0f, 0.0f, W, cardH, 16.0f, false);
        const float pad = 7.0f, gap = 6.0f;
        const float innerH = cardH - pad * 2.0f;
        const float avail = innerH - gap * 2.0f;
        const float cpuH = avail * 0.42f, memH = avail * 0.32f, gpuH = avail - cpuH - memH;
        PaintSysCpuCard(g, s, pad, pad, W - pad * 2.0f, cpuH, 11.5f);
        PaintSysMemCard(g, s, pad, pad + cpuH + gap, W - pad * 2.0f, memH, 11.5f);
        PaintSysGpuCard(g, s, pad, pad + cpuH + gap + memH + gap, W - pad * 2.0f, gpuH, 11.5f);
        return;
    }

    if (s.sizeLevel == 2) {
        // 大：420×180，左 CPU 图表，右内存 + GPU
        const float cardH = H;
        DrawSysPanel(g, 0.0f, 0.0f, W, cardH, 16.0f, false);
        const float pad = 8.0f, gap = 8.0f;
        const float leftW = (W - pad * 2.0f - gap) * 0.455f;
        const float rx = pad + leftW + gap, rw = W - rx - pad;
        const float innerH = cardH - pad * 2.0f;
        const float memH = (innerH - gap) * 0.485f;
        const float gpuH = innerH - memH - gap;
        PaintSysCpuCard(g, s, pad, pad, leftW, innerH, 13.5f);
        PaintSysMemCard(g, s, rx, pad, rw, memH, 12.5f);
        PaintSysGpuCard(g, s, rx, pad + memH + gap, rw, gpuH, 12.5f);
        return;
    }

    // 展开：1024×640 监控面板
    DrawSysPanel(g, 0.0f, 0.0f, W, H, 18.0f, false);
    TextIn(g, Tr(L"系统状态", L"System Status"), RectF(36.0f, 24.0f, 360.0f, 40.0f), 26.0f, ink, 1, 0, 1);
    TextIn(g, Tr(L"实时监控 · 每秒自动刷新", L"Live monitor · updates every second"),
           RectF(38.0f, 62.0f, 420.0f, 22.0f), 13.0f, Color(255, 164, 168, 176), 0, 0, 0);
    // 关闭按钮
    {
        const float cx = W - 40.0f, cy = 36.0f;
        FillCircle(g, cx, cy, 16.0f, Color(60, 255, 255, 255));
        Pen xp(Color(230, 244, 246, 250), 2.0f);
        xp.SetStartCap(LineCapRound);
        xp.SetEndCap(LineCapRound);
        g.DrawLine(&xp, cx - 5.5f, cy - 5.5f, cx + 5.5f, cy + 5.5f);
        g.DrawLine(&xp, cx + 5.5f, cy - 5.5f, cx - 5.5f, cy + 5.5f);
    }
    // CPU 大卡
    {
        const float x = 36.0f, y = 100.0f, cw = 460.0f, ch = 500.0f;
        DrawSysPanel(g, x, y, cw, ch, 14.0f, true);
        DrawSysCpuIcon(g, x + 24.0f, y + 22.0f, 26.0f, ink);
        TextIn(g, L"CPU", RectF(x + 62.0f, y + 18.0f, 80.0f, 36.0f), 22.0f, ink, 1, 0, 1);
        TextIn(g, SysTempText(s.sysCpuTempOk, s.sysCpuTemp), RectF(x + 142.0f, y + 18.0f, 130.0f, 36.0f), 22.0f,
               SysTempColor(s.sysCpuTempOk, s.sysCpuTemp, 70.0f, 85.0f), 1, 0, 1);
        wchar_t pct[24] = {};
        swprintf(pct, 24, L"%.1f%%", s.sysCpu);
        TextIn(g, pct, RectF(x + cw - 190.0f, y + 14.0f, 164.0f, 44.0f), 32.0f, ink, 1, 2, 1);
        DrawSysBar(g, x + 24.0f, y + 74.0f, cw - 48.0f, 8.0f, s.sysCpu, Color(255, 248, 249, 250));
        DrawSysSpark(g, s, x + 28.0f, y + 112.0f, cw - 56.0f, 300.0f, Color(255, 86, 182, 240));
        TextIn(g, Tr(L"最近 40 秒 CPU 占用", L"CPU usage · last 40 seconds"),
               RectF(x + 26.0f, y + ch - 42.0f, cw - 52.0f, 22.0f), 12.5f, Color(255, 154, 158, 166), 0, 0, 0);
    }
    // 内存大卡
    {
        const float x = 520.0f, y = 100.0f, cw = 468.0f, ch = 232.0f;
        DrawSysPanel(g, x, y, cw, ch, 14.0f, true);
        DrawSysMemIcon(g, x + 24.0f, y + 24.0f, 22.0f, ink);
        TextIn(g, SysMemoryText(s), RectF(x + 58.0f, y + 20.0f, cw - 220.0f, 32.0f), 20.0f, ink, 1, 0, 1);
        wchar_t pct[24] = {};
        swprintf(pct, 24, L"%.1f%%", s.sysMemPct);
        TextIn(g, pct, RectF(x + cw - 160.0f, y + 16.0f, 136.0f, 40.0f), 28.0f, ink, 1, 2, 1);
        DrawSysBar(g, x + 24.0f, y + 76.0f, cw - 48.0f, 8.0f, s.sysMemPct, Color(255, 84, 226, 246));
        const std::wstring avail = std::wstring(Tr(L"可用: ", L"Available: ")) + SysGb(s.sysMemAvailGB, 2);
        TextIn(g, avail, RectF(x + 24.0f, y + 98.0f, cw - 48.0f, 24.0f), 15.0f, Color(255, 170, 174, 180), 0, 0, 0);
        const double usedGB = max(0.0, s.sysMemTotalGB - s.sysMemAvailGB);
        const std::wstring used = std::wstring(Tr(L"已用: ", L"Used: ")) + SysGb(usedGB, 2);
        TextIn(g, used, RectF(x + 24.0f, y + 128.0f, cw - 48.0f, 24.0f), 15.0f, Color(255, 170, 174, 180), 0, 0, 0);
    }
    // GPU 大卡
    {
        const float x = 520.0f, y = 352.0f, cw = 468.0f, ch = 248.0f;
        DrawSysPanel(g, x, y, cw, ch, 14.0f, true);
        const Color gc = SysGpuColor(s);
        DrawSysGpuIcon(g, x + 24.0f, y + 24.0f, 26.0f, ink);
        TextIn(g, L"GPU", RectF(x + 64.0f, y + 20.0f, 78.0f, 34.0f), 21.0f, ink, 1, 0, 1);
        TextIn(g, SysTempText(s.sysGpuTempOk, s.sysGpuTemp), RectF(x + 142.0f, y + 20.0f, 130.0f, 34.0f), 20.0f,
               SysTempColor(s.sysGpuTempOk, s.sysGpuTemp, 65.0f, 80.0f), 1, 0, 1);
        wchar_t pct[24] = {};
        if (s.sysGpuOk) swprintf(pct, 24, L"%.1f%%", s.sysGpu); else lstrcpyW(pct, L"--");
        TextIn(g, pct, RectF(x + cw - 160.0f, y + 16.0f, 136.0f, 42.0f), 30.0f, ink, 1, 2, 1);
        DrawSysBar(g, x + 24.0f, y + 86.0f, cw - 48.0f, 9.0f, s.sysGpuOk ? s.sysGpu : 0.0f, gc);
        TextIn(g, s.sysGpuOk ? Tr(L"实时 GPU 使用率", L"Live GPU utilization") : Tr(L"正在读取 GPU 数据…", L"Reading GPU usage..."),
               RectF(x + 24.0f, y + 112.0f, cw - 48.0f, 24.0f), 15.0f, Color(255, 170, 174, 180), 0, 0, 0);
        TextIn(g, Tr(L"数据来自 Windows GPU 性能计数器", L"Data from Windows GPU performance counters"),
               RectF(x + 24.0f, y + 146.0f, cw - 48.0f, 22.0f), 12.5f, Color(255, 136, 140, 148), 0, 0, 0);
    }
}

#include "widget_extra.inc"

void PaintWidget(Graphics& g, St& s, int lw, int lh) {
    if (s.id == kWeather) PaintWeather(g, s, lw, lh);
    else if (s.id == kCalendar) PaintCalendar(g, s, lw, lh);
    else if (s.id == kNote) PaintTodo(g, s, lw, lh);
    else if (s.id == kShot) PaintShot(g, s, lw, lh);
    else if (s.id == kCountdown) PaintCountdown(g, s, lw, lh);
    else if (s.id == kNav) PaintNavWidget(g, s, lw, lh);
    else if (s.id == kTranslate) PaintTranslate(g, s, lw, lh);
    else if (s.id == kChecklist) PaintChecklist(g, s, lw, lh);
    else if (s.id == kStatus) PaintSystemStatus(g, s, lw, lh);
    else if (s.id == kAnni) PaintAnni(g, s, lw, lh);
    else if (s.id == kFestival) PaintFestival(g, s, lw, lh);
    else if (s.id == kStock) PaintStock(g, s, lw, lh);
    else if (s.id == kForex) PaintForex(g, s, lw, lh);
    else if (s.id == kHabit) PaintHabit(g, s, lw, lh);
    else if (s.id == kMuyu) PaintMuyu(g, s, lw, lh);
    else if (s.id == kBook) PaintBook(g, s, lw, lh);
    else if (s.id == kPomo) PaintPomo(g, s, lw, lh);
    else if (s.id == kMusic) PaintMusic(g, s, lw, lh);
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
    if (id == kNav) return 180;
    return 300;
}

bool InGrip(const St& s, int x, int y) {
    return x >= s.w - 18 && x < s.w && y >= s.h - 18 && y < s.h;
}

// 展开面板里的按键命中
int HitKeyExpanded(const St& s, int px, int py) {
    const float fx = (float)px, fy = (float)py;
    if (s.id == kWeather) {
        if (InRect(fx, fy, (float)s.w - 44.0f, 4.0f, 40.0f, 38.0f)) return 0;   // 右上角 ×
        return -1;
    }
    if (s.id == kCalendar) {
        if (!UiIsEN()) {
            // 右上角 ×：收起（仅此一个关闭按钮）
            if (InRect(fx, fy, (float)s.w - 44.0f, 4.0f, 40.0f, 38.0f)) return 0;
            if (InRect(fx, fy, 516.0f, 56.0f, 42.0f, 40.0f)) return 3;   // « 上一年
            if (InRect(fx, fy, 554.0f, 56.0f, 42.0f, 40.0f)) return 1;   // ‹ 上一月
            if (InRect(fx, fy, 746.0f, 56.0f, 42.0f, 40.0f)) return 2;   // › 下一月
            if (InRect(fx, fy, 784.0f, 56.0f, 42.0f, 40.0f)) return 4;   // » 下一年
            if (InRect(fx, fy, 828.0f, 56.0f, 74.0f, 40.0f)) return 5;   // 今天
            if (InRect(fx, fy, kCalExpGridX + 100.0f, 578.0f, 124.0f, 36.0f)) return 6;   // 周日起始/周一起始
            for (int idx = 0; idx < 42; ++idx) {
                const int r = idx / 7, c = idx % 7;
                if (InRect(fx, fy, kCalExpGridX + kCalExpColW * (float)c + 2.0f,
                           kCalExpGridY + kCalExpRowH * (float)r + 2.0f, kCalExpColW - 4.0f, kCalExpRowH - 4.0f))
                    return 20 + idx;
            }
            return -1;
        }
        if (InRect(fx, fy, (float)s.w - 44.0f, 4.0f, 40.0f, 38.0f)) return 0;   // 右上角 ×
        const float cx = (float)s.w * 0.5f;
        if (InRect(fx, fy, cx - 94.0f, 6.0f, 30.0f, 36.0f)) return 1;  // 上一年
        if (InRect(fx, fy, cx + 64.0f, 6.0f, 30.0f, 36.0f)) return 2;  // 下一年
        for (int i = 0; i < 12; ++i)
            if (InRect(fx, fy, 16.0f, 60.0f + 44.0f * i, 68.0f, 32.0f)) return 10 + i;
        return -1;
    }
    if (s.id == kCalculator) {
        if (InRect(fx, fy, (float)s.w - 42.0f, 6.0f, 38.0f, 36.0f)) return 900;   // 右上角 ×
        // 侧栏（可滚动）
        if (fx >= 0.0f && fx < kCvSideW && fy >= 49.0f) {
            for (int i = 0; i < kConvToolCount; ++i) {
                const float y = kCvSideTop + kCvSideItemH * (float)i - (float)s.convSideScroll;
                if (InRect(fx, fy, 8.0f, y + 4.0f, 220.0f, kCvSideItemH - 8.0f)) return 1000 + i;
            }
            return -1;
        }
        const float cx0 = CvCx(s);
        if (fx < kCvSideW) return -1;
        if (s.convTool == kToolBasic) {
            const float px = cx0 - 260.0f, py = 52.0f, kw = (520.0f - 40.0f - 3.0f * 10.0f) / 4.0f, kh = 54.0f, gap = 10.0f;
            for (int r = 0; r < 5; ++r)
                for (int c = 0; c < 4; ++c)
                    if (InRect(fx, fy, px + 20.0f + c * (kw + gap), py + 242.0f + r * (kh + gap), kw, kh)) return r * 4 + c;
        } else if (s.convTool == kToolSci) {
            for (int idx = 0; idx < 36; ++idx) {
                SciKeyRect kr = {};
                if (GetSciKeyRect(idx, (int)cx0, kr) && InRect(fx, fy, kr.x, kr.y, kr.w, kr.h)) return 2000 + idx;
            }
        } else if (s.convTool == kToolFunc) {
            const float px = cx0 - 360.0f, py = 74.0f;
            if (InRect(fx, fy, px + 24.0f, py + 86.0f, 360.0f, 50.0f)) return 2100;
            if (InRect(fx, fy, px + 24.0f, py + 170.0f, 150.0f, 44.0f)) return 2101;
            if (InRect(fx, fy, px + 190.0f, py + 170.0f, 194.0f, 44.0f)) return 2102;
            if (InRect(fx, fy, px + 318.0f, py + 58.0f, 66.0f, 26.0f)) return 2103;
            for (int i = 0; i < 12; ++i) {
                const int col = i % 6, row = i / 6;
                if (InRect(fx, fy, px + 24.0f + col * 60.0f, py + 352.0f + row * 38.0f, 54.0f, 30.0f)) return 2110 + i;
            }
        } else if (s.convTool == kToolLoan) {
            const float px = cx0 - 300.0f, py = 64.0f, pw = 600.0f;
            for (int t = 0; t < 3; ++t)
                if (InRect(fx, fy, px + t * 200.0f, py, 200.0f, 40.0f)) return 430 + t;
            const int nf = LoanFieldCount(s);
            for (int i = 0; i < nf; ++i)
                if (InRect(fx, fy, px, py + 58.0f + i * 54.0f, pw, 44.0f)) return 440 + i;
            const float methodY = py + 58.0f + nf * 54.0f + 2.0f;
            if (InRect(fx, fy, px, methodY, pw, 34.0f)) return 433;
            if (InRect(fx, fy, px, methodY + 40.0f, pw, 46.0f)) return 434;
        } else if (s.convTool == kToolTax) {
            const float px = cx0 - 300.0f, py = 64.0f, pw = 600.0f;
            for (int t = 0; t < 3; ++t)
                if (InRect(fx, fy, px + t * 200.0f, py, 200.0f, 40.0f)) return 450 + t;
            if (InRect(fx, fy, px + pw - 190.0f, py + 46.0f, 190.0f, 36.0f)) return 453;
            for (int i = 0; i < 3; ++i)
                if (InRect(fx, fy, px, py + 92.0f + i * 50.0f, pw, 42.0f)) return 460 + i;
        } else if (s.convTool == kToolRadix) {
            const float px = cx0 - 190.0f, py = 70.0f, pw = 380.0f;
            for (int i = 0; i < 4; ++i)
                if (InRect(fx, fy, px, py + i * 50.0f, pw, 42.0f)) return 500 + i;
            for (int i = 0; i < 4; ++i)
                if (InRect(fx, fy, px + i * (pw * 0.25f), py + 206.0f, pw * 0.25f, 36.0f)) return 500 + i;
            const float kx = px + 19.0f, ky = py + 254.0f;
            for (int idx = 0; idx < 16; ++idx) {
                const int col = idx % 4, row = idx / 4;
                if (InRect(fx, fy, kx + col * 70.0f, ky + row * 66.0f, 62.0f, 58.0f)) return 510 + idx;
            }
            if (InRect(fx, fy, kx + 4 * 70.0f, ky, 62.0f, 58.0f)) return 526;
            if (InRect(fx, fy, kx + 4 * 70.0f, ky + 66.0f, 62.0f, 190.0f)) return 527;
        } else {
            const ConvToolDef& td = kConvTools[s.convTool];
            const int base = max(0, min(s.convBase, td.n - 1));
            const float px0 = cx0 - 190.0f, py0 = 70.0f, pw = 380.0f;
            const float viewH = (float)s.h - py0 - 12.0f;
            if (InRect(fx, fy, px0 + 10.0f, py0 + 10.0f, pw - 20.0f, 78.0f)) return 90;
            const float cardTop = py0 + 104.0f, cardBottom = py0 + viewH - 10.0f;
            if (fy < cardTop || fy >= cardBottom) return -1;
            const int rows = (td.n - 1 + 1) / 2;
            const float viewCardsH = cardBottom - cardTop;
            int maxScroll = max(0, (int)(rows * 60.0f - 6.0f - viewCardsH));
            const int sc = max(0, min(s.convScroll, maxScroll));
            const float cw = (pw - 20.0f - 8.0f) * 0.5f, chh = 54.0f;
            int idx = 0;
            for (int i = 0; i < td.n; ++i) {
                if (i == base) continue;
                const int col = idx % 2, row = idx / 2;
                ++idx;
                const float x = px0 + 10.0f + col * (cw + 8.0f);
                const float y = cardTop + row * 60.0f - (float)sc;
                if (InRect(fx, fy, x, y, cw, chh) && fy >= cardTop && fy < cardBottom) return 300 + i;
            }
        }
        return -1;
    }
    if (s.id == kNote) {
        if (InRect(fx, fy, (float)s.w - 44.0f, 4.0f, 40.0f, 38.0f)) return 0;   // 右上角 ×
        if (InRect(fx, fy, 10.0f, 8.0f, 30.0f, 32.0f)) return 60;       // 左上角 ✓
        if (InRect(fx, fy, 14.0f, 54.0f, 287.0f, 40.0f)) return 61;     // 搜索
        if (InRect(fx, fy, 12.0f, 102.0f, 142.0f, 66.0f)) return 66;
        if (InRect(fx, fy, 140.0f, 102.0f, 142.0f, 66.0f)) return 67;
        for (int i = 0; i < (int)s.todoLists.size() && i < 10; ++i)
            if (InRect(fx, fy, 12.0f, 210.0f + 34.0f * i, 291.0f, 32.0f)) {
                if (fx >= 271.0f) return 400 + i;   // 删除列表 ×
                return 70 + i;
            }
        if (InRect(fx, fy, 12.0f, (float)s.h - 50.0f, 38.0f, 36.0f)) return 62;   // +
        if (InRect(fx, fy, 612.0f, 14.0f, 262.0f, 38.0f)) {
            if (fx > 690.0f) return 63;
        }
        if (InRect(fx, fy, (float)s.w - 140.0f, 14.0f, 78.0f, 38.0f)) return 64;  // 显示
        if (InRect(fx, fy, (float)s.w - 206.0f, (float)s.h - 56.0f, 178.0f, 36.0f)) return 68;   // 定时（可选）
        if (InRect(fx, fy, 330.0f, (float)s.h - 60.0f, (float)s.w - 540.0f, 48.0f)) return 65;   // 添加待办
        // 列表行
        const float y0 = 74.0f, rh = 46.0f;
        float y = y0;
        int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
        if (!s.todoLists.empty()) {
            for (int i = 0; i < (int)s.todoLists[li].items.size(); ++i) {
                const TodoItem& it = s.todoLists[li].items[i];
                if (!s.todoShowDone && it.done) continue;
                if (!s.todoSearch.empty() && it.text.find(s.todoSearch) == std::wstring::npos) continue;
                if (y + rh > (float)s.h - 62.0f) break;
                if (InRect(fx, fy, (float)s.w - 170.0f, y, 154.0f, rh)) return 500 + i;   // 行右侧定时标签
                if (InRect(fx, fy, 330.0f, y, (float)s.w - 350.0f, rh)) return 200 + i;
                y += rh;
            }
        }
        return -1;
    }
    if (s.id == kTranslate) {
        if (InRect(fx, fy, 8.0f, 8.0f, 40.0f, 48.0f) || InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        const float sx = (float)s.w - 24.0f - (96.0f * 3 + 8.0f * 2);
        for (int i = 0; i < 3; ++i)
            if (InRect(fx, fy, sx + (96.0f + 8.0f) * i, 52.0f, 96.0f, 42.0f)) return 1 + i;
        if (InRect(fx, fy, 32.0f, 104.0f, (float)s.w - 64.0f, 164.0f)) return 10;
        if (InRect(fx, fy, 32.0f, 280.0f, 176.0f, 48.0f)) return 11;
        if (InRect(fx, fy, 220.0f, 280.0f, 128.0f, 48.0f)) return 12;
        if (InRect(fx, fy, 360.0f, 280.0f, 86.0f, 48.0f)) return 13;
        return -1;
    }
    if (s.id == kChecklist) {
        if (InRect(fx, fy, 8.0f, 8.0f, 40.0f, 48.0f) || InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        if (InRect(fx, fy, 40.0f, 334.0f, 244.0f, 48.0f)) return 63;
        const float lx = 324.0f, ly = 76.0f, lw = (float)s.w - lx - 24.0f, lh = 430.0f;
        const float rowH = 46.0f;
        const int total = (int)s.ckItems.size();
        const int maxRows = (int)((lh - 56.0f) / rowH);
        const int start = total > maxRows ? total - maxRows : 0;
        for (int i = start; i < total && i < start + maxRows; ++i) {
            const float ry = ly + 52.0f + rowH * (float)(i - start);
            if (InRect(fx, fy, lx + 12.0f, ry, lw - 24.0f, rowH - 6.0f)) {
                if (fx >= lx + lw - 76.0f) return 300 + i;
                return 200 + i;
            }
        }
        if (InRect(fx, fy, 324.0f, 520.0f, (float)s.w - 348.0f, 54.0f)) return 65;
        return -1;
    }
    if (s.id == kCountdown) {
        if (InRect(fx, fy, (float)s.w - 42.0f, 6.0f, 38.0f, 36.0f)) return 0;   // 右上角 ×
        if (InRect(fx, fy, 20.0f, 60.0f, 200.0f, 48.0f)) return 1;      // 标题
        if (InRect(fx, fy, 336.0f, 60.0f, 40.0f, 48.0f)) return 2;      // 日历图标（设为今天）
        if (InRect(fx, fy, 220.0f, 60.0f, 116.0f, 48.0f)) return 3;     // 日期
        if (InRect(fx, fy, 300.0f, 114.0f, 90.0f, 34.0f)) return 4;     // 重复
        for (int i = 0; i < 8; ++i)
            if (InRect(fx, fy, 20.0f + i * 31.0f, 176.0f, 30.0f, 34.0f)) return 10 + i;
        if (InRect(fx, fy, 24.0f, 246.0f, 173.0f, 38.0f)) return 20;    // 图片
        if (InRect(fx, fy, 197.0f, 246.0f, 173.0f, 38.0f)) return 21;   // 颜色
        if (!s.cdColorTab) {
            for (int i = 0; i <= 5; ++i)
                if (InRect(fx, fy, 24.0f + i * 56.0f, 290.0f, 48.0f, 62.0f)) return i == 0 ? 22 : 30 + i - 1;
        } else {
            for (int i = 0; i < 6; ++i)
                if (InRect(fx, fy, 24.0f + i * 56.0f, 290.0f, 48.0f, 62.0f)) return 40 + i;
        }
        if (InRect(fx, fy, 86.0f, 364.0f, 214.0f, 34.0f)) return 46;    // 滑杆
        if (InRect(fx, fy, 24.0f, (float)s.h - 60.0f, 346.0f, 48.0f)) return 50;   // 完成
        if (InRect(fx, fy, 556.0f, 72.0f, 306.0f, 38.0f)) {
            const int seg = (int)((fx - 559.0f) / 80.0f);
            if (seg >= 0 && seg <= 2) return 51 + seg;
        }
        (void)fx; (void)fy;
        return -1;
    }
    if (s.id == kStatus) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        return -1;
    }
    if (s.id == kAnni) {
        if (InRect(fx, fy, 36.0f, 14.0f, 36.0f, 40.0f) || InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        if (InRect(fx, fy, 36.0f, 92.0f, 250.0f, 42.0f)) return 201;
        if (InRect(fx, fy, 296.0f, 92.0f, 160.0f, 42.0f)) return 202;
        if (InRect(fx, fy, 466.0f, 92.0f, 106.0f, 42.0f)) return 203;
        if (InRect(fx, fy, 584.0f, 92.0f, 96.0f, 42.0f)) return 204;
        auto ord = ExAnniOrder(s);
        for (size_t r = 0; r < ord.size() && r < 7; ++r) {
            float ry = 176.0f + r * 58.0f;
            if (InRect(fx, fy, (float)s.w - 104.0f, ry + 9.0f, 56.0f, 32.0f)) return 300 + ord[r];
        }
        return -1;
    }
    if (s.id == kFestival) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        return -1;
    }
    if (s.id == kStock) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        if (InRect(fx, fy, (float)s.w - 166.0f, 20.0f, 104.0f, 34.0f)) return 206;
        int shown = min((int)s.stocks.size(), 7);
        for (int i = 0; i < shown; ++i) {
            float ry = 94.0f + i * 60.0f;
            if (InRect(fx, fy, (float)s.w - 100.0f, ry + 10.0f, 52.0f, 32.0f)) return 300 + i;
        }
        if (InRect(fx, fy, 36.0f, 548.0f, 300.0f, 46.0f)) return 205;
        if (InRect(fx, fy, 348.0f, 548.0f, 96.0f, 46.0f)) return 204;
        return -1;
    }
    if (s.id == kForex) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        if (InRect(fx, fy, (float)s.w - 166.0f, 20.0f, 104.0f, 34.0f)) return 204;
        return -1;
    }
    if (s.id == kHabit) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        if (InRect(fx, fy, 36.0f, 84.0f, 500.0f, 44.0f)) return 205;
        if (InRect(fx, fy, 548.0f, 84.0f, 96.0f, 44.0f)) return 204;
        for (size_t i = 0; i < s.habits.size() && i < 7; ++i) {
            float ry = 150.0f + i * 58.0f;
            if (InRect(fx, fy, (float)s.w - 100.0f, ry + 9.0f, 54.0f, 32.0f)) return 300 + (int)i;
            if (InRect(fx, fy, 36.0f, ry, (float)s.w - 72.0f, 50.0f)) return 100 + (int)i;
        }
        return -1;
    }
    if (s.id == kMuyu) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        float cx, cy, r; ExMuyuGeom(3, s.w, s.h, cx, cy, r);
        float dx = fx - cx, dy = fy - cy;
        if (dx * dx + dy * dy <= (r * 1.15f) * (r * 1.15f)) return 500;
        return -1;
    }
    if (s.id == kBook) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        const float nx = (float)s.w - 360.0f;
        if (InRect(fx, fy, nx, 22.0f, 40.0f, 40.0f)) return 207;          // 上一月
        if (InRect(fx, fy, nx + 242.0f, 22.0f, 40.0f, 40.0f)) return 208; // 下一月
        if (InRect(fx, fy, nx + 40.0f, 22.0f, 200.0f, 40.0f)) return 209; // 回到当月
        if (InRect(fx, fy, 36.0f, 176.0f, 86.0f, 42.0f)) return 201;
        if (InRect(fx, fy, 128.0f, 176.0f, 86.0f, 42.0f)) return 202;
        if (InRect(fx, fy, 224.0f, 176.0f, 190.0f, 42.0f)) return 203;
        if (InRect(fx, fy, 424.0f, 176.0f, 96.0f, 42.0f)) return 204;
        for (int i = 0; i < 8; ++i)
            if (InRect(fx, fy, 36.0f + i * 96.0f, 232.0f, 88.0f, 36.0f)) return 210 + i;
        const int viewYm = ExBookYm(s);
        int shown = 0;
        for (int idx = (int)s.books.size() - 1; idx >= 0 && shown < 6; --idx) {
            if (s.books[idx].dayKey / 100 != viewYm) continue;
            float ry = 316.0f + shown * 47.0f;
            if (InRect(fx, fy, (float)s.w - 88.0f, ry + 6.0f, 46.0f, 29.0f)) return 300 + idx;
            ++shown;
        }
        return -1;
    }
    if (s.id == kPomo) {
        if (InRect(fx, fy, (float)s.w - 46.0f, 14.0f, 36.0f, 40.0f)) return 0;
        for (int i = 0; i < 3; ++i) {
            float x = (float)s.w * 0.5f - 186.0f + i * 128.0f;
            if (InRect(fx, fy, x, 94.0f, 116.0f, 36.0f)) return 3 + i;
        }
        if (InRect(fx, fy, (float)s.w * 0.5f - 178.0f, 512.0f, 170.0f, 50.0f)) return 1;
        if (InRect(fx, fy, (float)s.w * 0.5f + 8.0f, 512.0f, 130.0f, 50.0f)) return 2;
        return -1;
    }
    if (s.id == kMusic) {
        if (InRect(fx, fy, (float)s.w - 44.0f, 4.0f, 40.0f, 38.0f)) return 0;
        if (InRect(fx, fy, 70.0f, 324.0f, 690.0f, 64.0f)) return 4;        // 进度条（含下方时间行，便于拖动）
        if (InRect(fx, fy, 270.0f, 420.0f, 72.0f, 54.0f)) return 2;        // 上一首
        if (InRect(fx, fy, 360.0f, 408.0f, 88.0f, 74.0f)) return 1;        // 播放/暂停
        if (InRect(fx, fy, 466.0f, 420.0f, 72.0f, 54.0f)) return 3;        // 下一首
        if (InRect(fx, fy, 140.0f, 550.0f, 36.0f, 36.0f)) return 5;        // 音量 −
        if (InRect(fx, fy, 350.0f, 550.0f, 36.0f, 36.0f)) return 6;        // 音量 +
        if (InRect(fx, fy, 180.0f, 546.0f, 166.0f, 48.0f)) return 14;      // 音量滑杆（可拖动）
        if (InRect(fx, fy, 470.0f, 552.0f, 86.0f, 36.0f)) return 10;      // 顺序播放
        if (InRect(fx, fy, 562.0f, 552.0f, 86.0f, 36.0f)) return 11;      // 单曲循环
        if (InRect(fx, fy, 654.0f, 552.0f, 86.0f, 36.0f)) return 12;      // 列表循环
        if (InRect(fx, fy, (float)s.w - 210.0f, 18.0f, 42.0f, 44.0f)) return 9;   // 顶部：添加文件夹（图标）
        if (InRect(fx, fy, (float)s.w - 158.0f, 18.0f, 42.0f, 44.0f)) return 7;   // 顶部：添加音乐（图标）
        if (InRect(fx, fy, (float)s.w - 106.0f, 18.0f, 42.0f, 44.0f)) return 8;   // 顶部：清空列表（图标）
        if (ExMusicListMaxScroll(s) > 0 && InRect(fx, fy, 974.0f, 162.0f, 16.0f, 440.0f)) return 13;  // 滚动条
        const int start = ExMusicScrollTop(s);
        for (int r = 0; r < kMusicListRows; ++r) {
            const int idx = start + r;
            if (idx >= (int)s.musicList.size()) break;
            if (InRect(fx, fy, 790.0f, 166.0f + r * 48.0f, 184.0f, 42.0f)) return 1000 + idx;
        }
        return -1;
    }
    return -1;
}

int HitKey(const St& s, int px, int py) {
    float fx = (float)px, fy = (float)py;
    float w = (float)s.w;
    if (!HasLevels(s.id)) {
        if (s.id != kNote) {
            float k = (float)s.w / (float)kBaseW;
            if (k <= 0.0f) k = 1.0f;
            fx /= k;
            fy /= k;
            w = (float)kBaseW;
        }
        if (s.id == kShot) {
            if (InRect(fx, fy, 16.0f, 52.0f, w - 32.0f, 60.0f)) return 0;    // 区域截图
            if (InRect(fx, fy, 16.0f, 122.0f, w - 32.0f, 38.0f)) return 1;   // 全屏截图
            return -1;
        }
        return -1;
    }
    if (s.sizeLevel == 3) return HitKeyExpanded(s, px, py);

    if (s.id == kWeather) {
        return -1;   // 天气卡片上不再有可点按钮：切城市/刷新都在右键菜单
    }
    if (s.id == kCalendar) {
        return -1;
    }
    if (s.id == kCalculator) {
        if (s.sizeLevel == 0) return -1;
        const int cols = (s.sizeLevel == 1) ? 2 : 4;
        const float top = (s.sizeLevel == 1) ? 34.0f : 32.0f;
        const float cw = (float)s.w / (float)cols;
        const float chh = ((float)s.h - top) / 2.0f;
        for (int i = 0; i < 8; ++i) {
            const float x = cw * (i % cols), y = top + chh * (i / cols);
            if (InRect(fx, fy, x, y, cw, chh)) return 100 + i;
        }
        return -1;
    }
    if (s.id == kNote) {
        if (s.sizeLevel == 1) {
            if (InRect(fx, fy, 32.0f, 0.0f, (float)s.w - 64.0f, 30.0f)) return 0;   // To do + 挂耳
            for (int i = 0; i < 5; ++i)
                if (InRect(fx, fy, 8.0f, 40.0f + 26.0f * i, (float)s.w - 16.0f, 26.0f)) return 100 + i;
        } else if (s.sizeLevel == 2) {
            if (InRect(fx, fy, 156.0f, 10.0f, 150.0f, 30.0f)) return 0;            // 新建计划
            for (int i = 0; i < 5; ++i)
                if (InRect(fx, fy, 156.0f, 42.0f + 26.0f * i, 252.0f, 26.0f)) return 100 + i;
        }
        return -1;
    }
    if (s.id == kNav) {
        // 中/大卡片：4×2 站点瓦片可点击直达对应网址
        if (s.sizeLevel == 0) return -1;
        if (s.sizeLevel == 1) {
            const float cw = ((float)s.w - 16.0f) / 4.0f;
            const float rowCy[2] = { 62.0f, 114.0f };
            for (int r = 0; r < 2; ++r)
                if (fy >= rowCy[r] - 20.0f && fy < rowCy[r] + 34.0f)
                    for (int c = 0; c < 4; ++c)
                        if (fx >= 8.0f + cw * (float)c && fx < 8.0f + cw * (float)(c + 1)) return 300 + r * 4 + c;
            return -1;
        }
        const float gx0 = 166.0f, cellW = ((float)s.w - gx0 - 10.0f) / 4.0f;
        const float rowCy[2] = { 52.0f, 116.0f };
        for (int r = 0; r < 2; ++r)
            if (fy >= rowCy[r] - 24.0f && fy < rowCy[r] + 42.0f)
                for (int c = 0; c < 4; ++c)
                    if (fx >= gx0 + cellW * (float)c && fx < gx0 + cellW * (float)(c + 1)) return 300 + r * 4 + c;
        return -1;
    }
    if (s.id == kTranslate) return -1;
    if (s.id == kChecklist) {
        if (s.sizeLevel == 1) {
            for (int i = 0; i < (int)s.ckItems.size() && i < 5; ++i)
                if (InRect(fx, fy, 8.0f, 60.0f + 22.0f * i, (float)s.w - 16.0f, 22.0f)) return 100 + i;
        } else if (s.sizeLevel == 2) {
            for (int i = 0; i < (int)s.ckItems.size() && i < 4; ++i)
                if (InRect(fx, fy, 176.0f, 25.0f + 32.0f * i, 228.0f, 28.0f)) return 100 + i;
        }
        return -1;
    }
    if (s.id == kCountdown) {
        if (s.sizeLevel >= 1 && InRect(fx, fy, 4.0f, 4.0f, 28.0f, 28.0f)) return 0;   // 绿色 +
        return -1;
    }
    if (s.id == kHabit) {
        if (s.sizeLevel == 1) {
            for (size_t i = 0; i < s.habits.size() && i < 3; ++i)
                if (InRect(fx, fy, 12.0f, 48.0f + 42.0f * i, (float)s.w - 24.0f, 36.0f)) return 100 + (int)i;
        } else if (s.sizeLevel == 2) {
            for (size_t i = 0; i < s.habits.size() && i < 3; ++i)
                if (InRect(fx, fy, 14.0f, 46.0f + 41.0f * i, (float)s.w - 28.0f, 35.0f)) return 100 + (int)i;
        }
        return -1;
    }
    if (s.id == kMuyu) {
        float cx, cy, r; ExMuyuGeom(s.sizeLevel, s.w, s.h, cx, cy, r);
        float dx = fx - cx, dy = fy - cy;
        if (dx * dx + dy * dy <= (r + 10.0f) * (r + 10.0f)) return 500;
        return -1;
    }
    if (s.id == kPomo) {
        if (s.sizeLevel == 1) {
            if (InRect(fx, fy, (float)s.w - 78.0f, 12.0f, 62.0f, 22.0f)) return 3;
            if (InRect(fx, fy, 40.0f, 140.0f, 96.0f, 30.0f)) return 1;
            if (InRect(fx, fy, 146.0f, 140.0f, 34.0f, 30.0f)) return 2;
        } else if (s.sizeLevel == 2) {
            for (int i = 0; i < 3; ++i)
                if (InRect(fx, fy, 168.0f + i * 76.0f, 24.0f, 68.0f, 30.0f)) return 3 + i;
            if (InRect(fx, fy, 168.0f, 78.0f, 132.0f, 42.0f)) return 1;
            if (InRect(fx, fy, 312.0f, 78.0f, 82.0f, 42.0f)) return 2;
        }
        return -1;
    }
    if (s.id == kMusic) {
        if (s.sizeLevel == 0) {
            if (InRect(fx, fy, (float)s.w - 36.0f, 8.0f, 26.0f, 22.0f)) return 7;     // +
            if (InRect(fx, fy, (float)s.w - 50.0f, 34.0f, 32.0f, 32.0f)) return 1;    // 播放/暂停
            if (InRect(fx, fy, 8.0f, 68.0f, (float)s.w - 16.0f, 16.0f)) return 4;      // 进度条
        } else if (s.sizeLevel == 1) {
            if (InRect(fx, fy, (float)s.w - 40.0f, 4.0f, 34.0f, 34.0f)) return 7;
            if (InRect(fx, fy, 8.0f, 92.0f, (float)s.w - 16.0f, 20.0f)) return 4;
            if (InRect(fx, fy, 18.0f, 124.0f, 52.0f, 46.0f)) return 2;
            if (InRect(fx, fy, 78.0f, 122.0f, 54.0f, 52.0f)) return 1;
            if (InRect(fx, fy, 140.0f, 124.0f, 52.0f, 46.0f)) return 3;
        } else if (s.sizeLevel == 2) {
            if (InRect(fx, fy, (float)s.w - 94.0f, 16.0f, 76.0f, 30.0f)) return 7;
            if (InRect(fx, fy, 150.0f, 96.0f, (float)s.w - 168.0f, 26.0f)) return 4;
            if (InRect(fx, fy, 150.0f, 128.0f, 56.0f, 46.0f)) return 2;
            if (InRect(fx, fy, 214.0f, 122.0f, 60.0f, 54.0f)) return 1;
            if (InRect(fx, fy, 282.0f, 128.0f, 56.0f, 46.0f)) return 3;
        }
        return -1;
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
// 桌面小组件统一网格：单元格 210×90。
// 小 = 1×1 格 (210×90)；中 = 1×2 格 (210×180，正好 2 个小尺寸)；大 = 2×2 格 (420×180，正好 2 个中尺寸)。
const int kWGridW = 210;
const int kWGridH = 90;
RECT WidgetWorkArea(const RECT& rc);
const int kFenceSnapGap = 8;        // 桌面整理格子外侧保留 8px 间距
const int kFenceSnapReach = 22;
const int kWidgetSnapGap = 0;       // 小组件之间边框直接贴齐（视觉缝隙由圆角描边自然形成，保证各处间隙一致）
const int kWidgetSnapReach = 28;    // 小组件贴边吸附感应范围

void FetchFenceRects(std::vector<FenceSnapRect>& out) {
    out.clear();
    if (g_fenceProvider) g_fenceProvider(out);
}

int ClampInt(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
const int kAlignSnap = 8;

struct AlignLines {
    std::vector<int> ex, ey;   // 其它小组件/格子/工作区边线（左上角坐标）
};

// 收集其它可见小组件的当前屏幕矩形（不含自己与展开面板）
void CollectOtherWidgetRects(const St* self, std::vector<RECT>& out) {
    out.clear();
    auto add = [&](const St* o) {
        if (!o || o == self) return;
        if (!o->open || !o->hwnd || !IsWindow(o->hwnd) || !IsWindowVisible(o->hwnd)) return;
        if (o->sizeLevel == 3) return;
        RECT r = {};
        if (!GetWindowRect(o->hwnd, &r)) return;
        if (r.right <= r.left || r.bottom <= r.top) return;
        out.push_back(r);
    };
    for (int i = 0; i < kWidgetCount; ++i) add(&g_w[i]);
    for (St* n : g_notes) add(n);
}
// 收集对齐边线：拖动时只吸附其它小组件/桌面的左、右、上、下边线；不提供网格线与中心线约束
void CollectAlignLines(const St* self, int w, int h, const std::vector<FenceSnapRect>& fs, const RECT& wa, AlignLines& out) {
    out.ex.clear(); out.ey.clear();
    out.ex.push_back((int)wa.left);
    out.ex.push_back((int)wa.right - w);
    out.ey.push_back((int)wa.top);
    out.ey.push_back((int)wa.bottom - h);
    for (const auto& f : fs) {
        const int fw = f.right - f.left, fh = f.bottom - f.top;
        if (fw <= 0 || fh <= 0) continue;
        out.ex.push_back(f.left);
        out.ex.push_back(f.right - w);
        out.ey.push_back(f.top);
        out.ey.push_back(f.bottom - h);
    }
    std::vector<RECT> oth;
    CollectOtherWidgetRects(self, oth);
    for (const RECT& r : oth) {
        const int rx = r.left, ry = r.top, rw = r.right - r.left, rh = r.bottom - r.top;
        out.ex.push_back(rx);
        out.ex.push_back(rx + rw - w);
        out.ey.push_back(ry);
        out.ey.push_back(ry + rh - h);
    }
}

int SnapToLines(int v, const std::vector<int>& lines, int thresh, bool& snapped) {
    int best = v, bd = thresh + 1;
    for (int c : lines) {
        const int d = abs(v - c);
        if (d < bd) { bd = d; best = c; }
    }
    snapped = (bd <= thresh);
    return best;
}

int SnapAxis(int v, const std::vector<int>& lines, bool& snapped) {
    return SnapToLines(v, lines, kAlignSnap, snapped);
}

// 拖动小组件接近桌面整理格子边缘时，吸附到格子外侧 8px，并沿边自动对齐网格/其它组件/格子端点
bool TrySnapWidgetToFence(int w, int h, int x, int y, const std::vector<FenceSnapRect>& fs,
                          const AlignLines& al, int& outX, int& outY, FenceSnapRect& hit, int& hitSide, int& hitOff) {
    RECT rc = { x, y, x + w, y + h };
    RECT wa = WidgetWorkArea(rc);
    auto valid = [&](int nx, int ny) {
        return nx >= wa.left && ny >= wa.top && nx + w <= wa.right && ny + h <= wa.bottom;
    };
    float best = (float)kFenceSnapReach + 0.01f;
    bool found = false;
    for (size_t i = 0; i < fs.size(); ++i) {
        const FenceSnapRect& f = fs[i];
        const int fw = f.right - f.left, fh = f.bottom - f.top;
        if (fw <= 0 || fh <= 0) continue;
        // 左右贴边：组件与格子纵向有重叠
        if (y + h > f.top - 4 && y < f.bottom + 4) {
            const int lo = f.top, hi = std::max(lo, f.bottom - h);
            int sy = ClampInt(y, lo, hi);
            bool snapped = false;
            const int ax = SnapAxis(sy, al.ey, snapped);
            if (snapped) sy = ClampInt(ax, lo, hi);

            const int xr = f.right + kFenceSnapGap;
            if (valid(xr, sy)) {
                const float d = (float)abs(x - xr);
                if (d < best) {
                    best = d; found = true; outX = xr; outY = sy;
                    hit = f; hitSide = 0; hitOff = sy - f.top;
                }
            }
            const int xl = f.left - w - kFenceSnapGap;
            if (valid(xl, sy)) {
                const float d = (float)abs(x - xl);
                if (d < best) {
                    best = d; found = true; outX = xl; outY = sy;
                    hit = f; hitSide = 1; hitOff = sy - f.top;
                }
            }
        }
        // 上下贴边：组件与格子横向有重叠
        if (x + w > f.left - 4 && x < f.right + 4) {
            const int lo = f.left, hi = std::max(lo, f.right - w);
            int sx = ClampInt(x, lo, hi);
            bool snapped = false;
            const int ax = SnapAxis(sx, al.ex, snapped);
            if (snapped) sx = ClampInt(ax, lo, hi);

            const int yb = f.bottom + kFenceSnapGap;
            if (valid(sx, yb)) {
                const float d = (float)abs(y - yb);
                if (d < best) {
                    best = d; found = true; outX = sx; outY = yb;
                    hit = f; hitSide = 2; hitOff = sx - f.left;
                }
            }
            const int yt = f.top - h - kFenceSnapGap;
            if (valid(sx, yt)) {
                const float d = (float)abs(y - yt);
                if (d < best) {
                    best = d; found = true; outX = sx; outY = yt;
                    hit = f; hitSide = 3; hitOff = sx - f.left;
                }
            }
        }
    }
    return found;
}

// 拖动小组件接近其它小组件边缘时，边框贴齐并自动对齐边线（左/右/上/下四边），不再按网格排布
bool TrySnapWidgetToWidgets(int w, int h, int x, int y, const std::vector<RECT>& oth,
                            const AlignLines& al, int& outX, int& outY) {
    RECT rc = { x, y, x + w, y + h };
    RECT wa = WidgetWorkArea(rc);
    auto valid = [&](int nx, int ny) {
        return nx >= wa.left && ny >= wa.top && nx + w <= wa.right && ny + h <= wa.bottom;
    };
    float best = (float)kWidgetSnapReach + 0.01f;
    bool found = false;
    for (const RECT& o : oth) {
        const int ow = o.right - o.left, oh = o.bottom - o.top;
        if (ow <= 0 || oh <= 0) continue;
        // 左右贴边：纵向有重叠
        if (y + h > o.top - 4 && y < o.bottom + 4) {
            const int lo = (int)o.top, hi = std::max(lo, (int)o.bottom - h);
            int sy = ClampInt(y, lo, hi);
            bool snapped = false;
            const int ay = SnapAxis(sy, al.ey, snapped);
            if (snapped) sy = ClampInt(ay, lo, hi);
            const int xl = o.left - w - kWidgetSnapGap;
            if (valid(xl, sy)) {
                const float d = (float)abs(x - xl);
                if (d < best) { best = d; found = true; outX = xl; outY = sy; }
            }
            const int xr = o.right + kWidgetSnapGap;
            if (valid(xr, sy)) {
                const float d = (float)abs(x - xr);
                if (d < best) { best = d; found = true; outX = xr; outY = sy; }
            }
        }
        // 上下贴边：横向有重叠
        if (x + w > o.left - 4 && x < o.right + 4) {
            const int lo = (int)o.left, hi = std::max(lo, (int)o.right - w);
            int sx = ClampInt(x, lo, hi);
            bool snapped = false;
            const int ax = SnapAxis(sx, al.ex, snapped);
            if (snapped) sx = ClampInt(ax, lo, hi);
            const int yt = o.top - h - kWidgetSnapGap;
            if (valid(sx, yt)) {
                const float d = (float)abs(y - yt);
                if (d < best) { best = d; found = true; outX = sx; outY = yt; }
            }
            const int yb = o.bottom + kWidgetSnapGap;
            if (valid(sx, yb)) {
                const float d = (float)abs(y - yb);
                if (d < best) { best = d; found = true; outX = sx; outY = yb; }
            }
        }
    }
    return found;
}
// 根据记录的贴边关系计算组件应处位置（格子移动/缩放/折叠后联动跟随）
void ApplyFenceAttachmentPos(St& s, const FenceSnapRect& f, int& x, int& y) {
    const int w = s.w, h = s.h;
    if (s.attachSide == 0) {
        x = f.right + kFenceSnapGap;
        const int lo = f.top, hi = std::max(lo, f.bottom - h);
        y = ClampInt(f.top + s.attachOff, lo, hi);
        s.attachOff = y - f.top;
    } else if (s.attachSide == 1) {
        x = f.left - w - kFenceSnapGap;
        const int lo = f.top, hi = std::max(lo, f.bottom - h);
        y = ClampInt(f.top + s.attachOff, lo, hi);
        s.attachOff = y - f.top;
    } else if (s.attachSide == 2) {
        y = f.bottom + kFenceSnapGap;
        const int lo = f.left, hi = std::max(lo, f.right - w);
        x = ClampInt(f.left + s.attachOff, lo, hi);
        s.attachOff = x - f.left;
    } else {
        y = f.top - h - kFenceSnapGap;
        const int lo = f.left, hi = std::max(lo, f.right - w);
        x = ClampInt(f.left + s.attachOff, lo, hi);
        s.attachOff = x - f.left;
    }
    RECT wa = WidgetWorkArea({ x, y, x + w, y + h });
    x = ClampInt(x, (int)wa.left, std::max((int)wa.left, (int)wa.right - w));
    y = ClampInt(y, (int)wa.top, std::max((int)wa.top, (int)wa.bottom - h));
}

bool FindFenceByIdName(const std::vector<FenceSnapRect>& fs, int id, const std::wstring& name, FenceSnapRect& out) {
    for (const auto& f : fs) {
        if (f.id == id && f.name == name) { out = f; return true; }
    }
    return false;
}

// 拖动过程中实时吸附：只按边贴靠格子或其它小组件（并沿边对齐边线）；其余位置自由摆放
void SnapWidgetWhileDragging(St& s, int& x, int& y) {
    std::vector<FenceSnapRect> fs;
    FetchFenceRects(fs);
    RECT wa = WidgetWorkArea({ x, y, x + s.w, y + s.h });
    AlignLines al;
    CollectAlignLines(&s, s.w, s.h, fs, wa, al);
    int tx = x, ty = y, side = 0, off = 0;
    FenceSnapRect hit;
    if (TrySnapWidgetToFence(s.w, s.h, x, y, fs, al, tx, ty, hit, side, off)) {
        x = tx; y = ty;
        s.attachFence = hit.id; s.attachSide = side; s.attachOff = off; s.attachFenceName = hit.name;
        s.dragSnapped = true;
        return;
    }
    s.attachFence = -1; s.attachSide = -1; s.attachFenceName.clear();
    // 其次按边贴靠其它小组件（8px 间距），保证并排/上下排列严丝合缝
    std::vector<RECT> oth;
    CollectOtherWidgetRects(&s, oth);
    if (TrySnapWidgetToWidgets(s.w, s.h, x, y, oth, al, tx, ty)) {
        x = tx; y = ty;
        s.dragSnapped = true;
        return;
    }
    bool sx = false, sy = false;
    const int nx = SnapAxis(x, al.ex, sx);
    const int ny = SnapAxis(y, al.ey, sy);
    if (sx) x = nx;
    if (sy) y = ny;
    s.dragSnapped = sx || sy;
}

// 松手：若吸附在格子边上则继续保持联动；已对齐网格/其它组件的保持当前对齐位置；否则兜底吸附回 210×90 网格
void FinishWidgetDrag(St& s, int& x, int& y) {
    std::vector<FenceSnapRect> fs;
    FetchFenceRects(fs);
    if (s.attachFence >= 0) {
        FenceSnapRect f;
        if (FindFenceByIdName(fs, s.attachFence, s.attachFenceName, f)) {
            ApplyFenceAttachmentPos(s, f, x, y);
            return;
        }
        s.attachFence = -1; s.attachSide = -1; s.attachFenceName.clear();
    }
    // 未命中按边吸附时保持松手位置，不再强制落回 210×90 网格
    (void)x; (void)y;
}
// 启动时轻微整理一次：只修正原本就接近贴边/对齐的小组件（偏移或间隙 ≤ 20px），
// 让边框贴齐、间隙一致；相距较远的自由摆放位置保持不动，不做网格重排。
bool TidyWidgetBorders() {
    std::vector<St*> ws;
    for (int i = 0; i < kWidgetCount; ++i) {
        St& s = g_w[i];
        if (s.open && HasLevels(s.id) && s.sizeLevel != 3) ws.push_back(&s);
    }
    if (ws.size() < 2) return false;
    bool any = false;
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    auto clampOne = [&](St* s) {
        s->x = ClampInt(s->x, (int)wa.left, max((int)wa.left, (int)wa.right - s->w));
        s->y = ClampInt(s->y, (int)wa.top, max((int)wa.top, (int)wa.bottom - s->h));
    };
    for (int pass = 0; pass < 8; ++pass) {
        bool ch = false;
        // 1) 顶/底、左/右边线对齐（只处理 12px 内的小偏移）
        for (size_t i = 0; i < ws.size(); ++i) {
            for (size_t j = i + 1; j < ws.size(); ++j) {
                St* a = ws[i]; St* b = ws[j];
                const int hOverlap = min(a->x + a->w, b->x + b->w) - max(a->x, b->x);
                const int hGap = max(a->x, b->x) - min(a->x + a->w, b->x + b->w);
                if (hOverlap > 0 || hGap <= kWidgetSnapReach) {
                    const int dy = abs(a->y - b->y);
                    if (dy > 0 && dy <= 12) {
                        const int ty = min(a->y, b->y);
                        a->y = ty; b->y = ty; clampOne(a); clampOne(b); ch = true; any = true;
                    }
                    const int ab = a->y + a->h, bb = b->y + b->h;
                    const int db = abs(ab - bb);
                    if (db > 0 && db <= 12) {
                        const int tb = min(ab, bb);
                        a->y = tb - a->h; b->y = tb - b->h; clampOne(a); clampOne(b); ch = true; any = true;
                    }
                }
                const int vOverlap = min(a->y + a->h, b->y + b->h) - max(a->y, b->y);
                const int vGap = max(a->y, b->y) - min(a->y + a->h, b->y + b->h);
                if (vOverlap > 0 || vGap <= kWidgetSnapReach) {
                    const int dx = abs(a->x - b->x);
                    if (dx > 0 && dx <= 12) {
                        const int tx = min(a->x, b->x);
                        a->x = tx; b->x = tx; clampOne(a); clampOne(b); ch = true; any = true;
                    }
                    const int ar = a->x + a->w, br = b->x + b->w;
                    const int dr = abs(ar - br);
                    if (dr > 0 && dr <= 12) {
                        const int tr = min(ar, br);
                        a->x = tr - a->w; b->x = tr - b->w; clampOne(a); clampOne(b); ch = true; any = true;
                    }
                }
            }
        }
        if (ch) continue;
        // 2) 关闭上下相邻组件之间 1~20px 的小缝隙，并带动同一行组件一起移动，保持整行对齐
        bool gapDone = false;
        for (size_t i = 0; i < ws.size() && !gapDone; ++i) {
            for (size_t j = 0; j < ws.size() && !gapDone; ++j) {
                if (i == j) continue;
                St* a = ws[i]; St* b = ws[j];
                if (min(a->x + a->w, b->x + b->w) - max(a->x, b->x) <= 30) continue;
                if (b->y < a->y) continue;
                const int gap = b->y - (a->y + a->h);
                if (gap > 0 && gap <= 20) {
                    const int oldY = b->y;
                    for (St* c : ws) {
                        if (c == a) continue;
                        const bool sameRow = abs(c->y - oldY) <= 3;
                        const int hg = max(c->x, b->x) - min(c->x + c->w, b->x + b->w);
                        if (c == b || (sameRow && hg <= kWidgetSnapReach)) {
                            c->y -= gap; clampOne(c);
                        }
                    }
                    ch = true; any = true; gapDone = true;
                }
            }
        }
        if (gapDone) continue;
        // 3) 关闭左右相邻组件之间 1~20px 的小缝隙，并带动同一列组件一起移动
        for (size_t i = 0; i < ws.size() && !gapDone; ++i) {
            for (size_t j = 0; j < ws.size() && !gapDone; ++j) {
                if (i == j) continue;
                St* a = ws[i]; St* b = ws[j];
                if (min(a->y + a->h, b->y + b->h) - max(a->y, b->y) <= 30) continue;
                if (b->x < a->x) continue;
                const int gap = b->x - (a->x + a->w);
                if (gap > 0 && gap <= 20) {
                    const int oldX = b->x;
                    for (St* c : ws) {
                        if (c == a) continue;
                        const bool sameCol = abs(c->x - oldX) <= 3;
                        const int vg = max(c->y, b->y) - min(c->y + c->h, b->y + b->h);
                        if (c == b || (sameCol && vg <= kWidgetSnapReach)) {
                            c->x -= gap; clampOne(c);
                        }
                    }
                    ch = true; any = true; gapDone = true;
                }
            }
        }
        if (!ch) break;
    }
    return any;
}
// 首次/重启后：位置已经紧贴格子边缘则自动识别为已绑定，之后移动格子即可联动
bool DetectFenceAttachmentAt(const St& s, int x, int y, const std::vector<FenceSnapRect>& fs,
                             FenceSnapRect& hit, int& side, int& off) {
    for (const auto& f : fs) {
        const int fw = f.right - f.left, fh = f.bottom - f.top;
        if (fw <= 0 || fh <= 0) continue;
        // 右侧 / 左侧
        const int yLo = f.top, yHi = std::max(yLo, f.bottom - s.h);
        const int yc = ClampInt(y, yLo, yHi);
        if (abs(y - yc) <= 2) {
            if (abs(x - (f.right + kFenceSnapGap)) <= 2) {
                hit = f; side = 0; off = yc - f.top; return true;
            }
            if (abs(x - (f.left - s.w - kFenceSnapGap)) <= 2) {
                hit = f; side = 1; off = yc - f.top; return true;
            }
        }
        // 下方 / 上方
        const int xLo = f.left, xHi = std::max(xLo, f.right - s.w);
        const int xc = ClampInt(x, xLo, xHi);
        if (abs(x - xc) <= 2) {
            if (abs(y - (f.bottom + kFenceSnapGap)) <= 2) {
                hit = f; side = 2; off = xc - f.left; return true;
            }
            if (abs(y - (f.top - s.h - kFenceSnapGap)) <= 2) {
                hit = f; side = 3; off = xc - f.left; return true;
            }
        }
    }
    return false;
}

void SyncFenceAttachmentsImpl() {
    static bool inSync = false;
    if (inSync) return;
    inSync = true;
    std::vector<FenceSnapRect> fs;
    FetchFenceRects(fs);
    auto syncOne = [&](St& s) {
        if (!s.open || !s.hwnd || !IsWindow(s.hwnd) || !IsWindowVisible(s.hwnd)) return;
        if (s.sizeLevel == 3) return;          // 展开面板不参与贴边联动
        if (s.dragPending || s.resizing) return;
        if (s.attachFence >= 0) {
            FenceSnapRect f;
            if (FindFenceByIdName(fs, s.attachFence, s.attachFenceName, f)) {
                int nx = s.x, ny = s.y;
                ApplyFenceAttachmentPos(s, f, nx, ny);
                if (nx != s.x || ny != s.y) {
                    s.x = nx; s.y = ny;
                    SetWindowPos(s.hwnd, nullptr, s.x, s.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
                return;
            }
            s.attachFence = -1; s.attachSide = -1; s.attachFenceName.clear();
        }
        RECT wr = {};
        int wx = s.x, wy = s.y;
        if (GetWindowRect(s.hwnd, &wr)) {
            wx = wr.left; wy = wr.top;
            s.x = wx; s.y = wy;
        }
        FenceSnapRect hit;
        int side = 0, off = 0;
        if (DetectFenceAttachmentAt(s, wx, wy, fs, hit, side, off)) {
            s.attachFence = hit.id; s.attachSide = side; s.attachOff = off; s.attachFenceName = hit.name;
        }
    };
    for (int i = 0; i < kWidgetCount; ++i) syncOne(g_w[i]);
    for (St* n : g_notes) if (n) syncOne(*n);
    inSync = false;
}

RECT WidgetWorkArea(const RECT& rc) {
    HMONITOR mon = MonitorFromRect(&rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = {};
    mi.cbSize = sizeof(mi);
    if (mon && GetMonitorInfoW(mon, &mi)) return mi.rcWork;
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    return wa;
}

// 四级视图尺寸（统一网格 210×90）：小=1×1(210×90) / 中=1×2(210×180)=2小 / 大=2×2(420×180)=2中 / 展开
void LevelDims(int id, int lv, int& w, int& h) {
    if (lv <= 0) { w = 210; h = 90; }
    else if (lv == 1) { w = 210; h = 180; }
    else if (lv == 2) { w = 420; h = 180; }
    else { w = 1024; h = (id == kNote || id == kShot) ? 648 : 640; }
}

void ApplyLevel(St& s, int lv) {
    if (!HasLevels(s.id)) return;
    lv = max(0, min(lv, 3));
    if (s.id == kNav && lv == 3) {
        // 网址导航小组件：展开 = 弹出主程序现有的网址导航面板，卡片本身保持当前尺寸
        nav::Open();
        return;
    }
    if (lv == s.sizeLevel && s.w > 0) return;
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const bool wasExpand = (s.sizeLevel == 3);
    if (lv == 3 && !wasExpand) {
        s.preExpandLevel = s.sizeLevel;
        s.preExpandX = s.x;
        s.preExpandY = s.y;
    }
    int nw = 0, nh = 0;
    LevelDims(s.id, lv, nw, nh);
    if (lv == 3) {
        s.x = (int)wa.left + ((int)(wa.right - wa.left) - nw) / 2;
        s.y = (int)wa.top + ((int)(wa.bottom - wa.top) - nh) / 2;
    } else if (wasExpand) {
        s.x = s.preExpandX;
        s.y = s.preExpandY;
    } else {
        s.x += (s.w - nw) / 2;
        s.y += (s.h - nh) / 2;
    }
    s.sizeLevel = lv;
    s.w = nw;
    s.h = nh;
    s.hotKey = -1;
    s.pressKey = -1;
    s.hotGrip = false;
    s.resizing = false;
    if (!s.hwnd) return;
    if (s.sizeLevel == 3) {
        s.x = max((int)wa.left, min(s.x, (int)wa.right - s.w));
        s.y = max((int)wa.top, min(s.y, (int)wa.bottom - s.h));
    } else {
        // 自由摆放：尺寸变化只围绕原位置调整，不强制吸附回网格（否则点击展开再收起会偏移）
        if (s.x < (int)wa.left) s.x = (int)wa.left;
        if (s.y < (int)wa.top) s.y = (int)wa.top;
        if (s.x + s.w > (int)wa.right) s.x = (int)wa.right - s.w;
        if (s.y + s.h > (int)wa.bottom) s.y = (int)wa.bottom - s.h;
    }
    SetWindowPos(s.hwnd, nullptr, s.x, s.y, s.w, s.h, SWP_NOZORDER | SWP_NOACTIVATE);
    ApplyWindowRegion(s.hwnd, s.w, s.h);
    if (lv == 3) {
        RaiseDesktopLayerWindow(s.hwnd);   // 展开面板必须置于所有桌面小组件上层
        // 展开时不要隐藏其它桌面小组件（保持它们可见，不改变其显示状态）
        for (int i = 0; i < kWidgetCount; ++i) {
            St& o = g_w[i];
            if (&o != &s && o.open && o.hwnd && IsWindow(o.hwnd) && !IsWindowVisible(o.hwnd))
                ShowWindow(o.hwnd, SW_SHOWNA);
        }
        for (St* n : g_notes) {
            if (n && n != &s && n->open && n->hwnd && IsWindow(n->hwnd) && !IsWindowVisible(n->hwnd))
                ShowWindow(n->hwnd, SW_SHOWNA);
        }
    }
    if (s.id == kNote) SyncNoteEdit(s);
    InvalidateRect(s.hwnd, nullptr, TRUE);
    SaveIni();
}

void CollapseExpand(St& s) {
    if (!HasLevels(s.id)) return;
    ApplyLevel(s, s.preExpandLevel >= 0 && s.preExpandLevel < 3 ? s.preExpandLevel : 2);
}

void GotoLevel(St& s, int lv) {
    if (!HasLevels(s.id)) return;
    if (lv == 3) {
        if (s.sizeLevel != 3) ApplyLevel(s, 3);
    } else if (s.sizeLevel == 3) {
        s.preExpandLevel = lv;
        ApplyLevel(s, lv);
    } else {
        ApplyLevel(s, lv);
    }
}

// SetWindowPos 的 hwndInsertAfter 是「排在被移动窗口下面」的参照，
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
    (void)w; (void)h2;
    // 不再用 1 位 HRGN 裁剪窗口（锯齿边会把抗锯齿圆角切出杂色像素）：
    // 分层窗口由 ULW 逐像素 alpha 形成平滑圆角，alpha=0 的区域系统自动穿透点击。
    if (h) SetWindowRgn(h, nullptr, TRUE);
}

void NormalizeSize(St& s) {
    if (HasLevels(s.id)) {
        int nw = 0, nh = 0;
        LevelDims(s.id, s.sizeLevel, nw, nh);
        s.w = nw;
        s.h = nh;
        return;
    }
    if (s.id == kNote) {
        s.w = max(200, min(s.w, 900));
        s.h = max(150, min(s.h, 900));
    } else {
        s.w = max(220, min(s.w, 560));
        s.h = (int)((double)BaseH(s.id) * s.w / (double)kBaseW + 0.5);
    }
}

void ApplySize(St& s, int nw, int nh) {
    if (HasLevels(s.id)) return;   // 小/中/大/展开 固定尺寸，不支持自由拉伸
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
    // 按统一网格给默认位置（右侧三列，从下往上排），保证新放入桌面时自动对齐
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int cols = max(1, (int)((wa.right - wa.left) / kWGridW));
    const int rows = max(1, (int)((wa.bottom - wa.top) / kWGridH));
    const int c1 = cols - 1, c2 = max(0, cols - 2), c3 = max(0, cols - 3);
    auto gx = [&](int col) { return (int)wa.left + max(0, col) * kWGridW; };
    auto gy = [&](int row) { return (int)wa.top + max(0, row) * kWGridH; };
    if (id == kWeather)       { x = gx(c1); y = gy(rows - 2); }
    else if (id == kCalendar) { x = gx(c1); y = gy(rows - 4); }
    else if (id == kCountdown){ x = gx(c1); y = gy(rows - 6); }
    else if (id == kTranslate) { x = gx(c2); y = gy(rows - 2); }
    else if (id == kChecklist) { x = gx(c2); y = gy(rows - 4); }
    else if (id == kNav)      { x = gx(c2); y = gy(rows - 8); }
    else if (id == kNote)     { x = gx(c3); y = gy(rows - 4); }
    else if (id == kShot)     { x = gx(c3); y = gy(rows - 6); }
    else if (id == kStatus)   { x = gx(c2); y = gy(rows - 6); }
    else if (id == kAnni)     { x = gx(c2); y = gy(rows - 8); }
    else if (id == kFestival) { x = gx(c2); y = gy(rows - 10); }
    else if (id == kStock)    { x = gx(c3); y = gy(rows - 8); }
    else if (id == kForex)    { x = gx(c3); y = gy(rows - 10); }
    else if (id == kHabit)    { x = gx(c1); y = gy(rows - 10); }
    else if (id == kMuyu)     { x = gx(c1); y = gy(rows - 12); }
    else if (id == kBook)     { x = gx(c2); y = gy(rows - 12); }
    else if (id == kPomo)     { x = gx(c3); y = gy(rows - 12); }
    else if (id == kMusic)    { x = gx(c2); y = gy(rows - 14); }
    else                      { x = gx(c3); y = gy(rows - 2); }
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
        fprintf(f, "%s=%d|%d|%d|%d|%d|%d\n", key, s.open ? 1 : 0, s.x, s.y, s.w, s.h, s.sizeLevel);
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
    line("todo", g_w[kNote]);
    line("shot", g_w[kShot]);
    line("countdown", g_w[kCountdown]);
    line("nav", g_w[kNav]);
    line("translate", g_w[kTranslate]);
    line("checklist", g_w[kChecklist]);
    line("status", g_w[kStatus]);
    line("anni", g_w[kAnni]);
    line("festival", g_w[kFestival]);
    line("stock", g_w[kStock]);
    line("forex", g_w[kForex]);
    line("habit", g_w[kHabit]);
    line("muyu", g_w[kMuyu]);
    line("book", g_w[kBook]);
    line("pomo", g_w[kPomo]);
    line("music", g_w[kMusic]);
    fprintf(f, "musicvol=%d\n", g_w[kMusic].musicVol);
    fprintf(f, "musicidx=%d\n", g_w[kMusic].musicIdx);
    fprintf(f, "musicloop=%d\n", g_w[kMusic].musicLoop);
    fprintf(f, "opacity=%d\n", g_opacity);
    fclose(f);
    SaveTodoData(g_w[kNote]);
}

void SaveIniAndCountdown() {
    SaveCountdown(g_w[kCountdown]);
    SaveIni();
}

bool g_navInIni = false;   // 配置文件里是否已有 nav 行（没有则视为新版首次运行，默认展示网址导航）

void LoadIni() {
    FILE* f = _wfopen(g_ini.c_str(), L"r");
    if (!f) return;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char* eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        if (!strcmp(line, "opacity")) {
            g_opacity = max(0, min(100, atoi(eq + 1)));
            continue;
        }
        if (!strcmp(line, "musicvol")) {
            g_w[kMusic].musicVol = max(0, min(100, atoi(eq + 1)));
            continue;
        }
        if (!strcmp(line, "musicidx")) {
            g_w[kMusic].musicIdx = atoi(eq + 1);
            continue;
        }
        if (!strcmp(line, "musicloop")) {
            g_w[kMusic].musicLoop = max(0, min(2, atoi(eq + 1)));
            continue;
        }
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
        else if (!strcmp(line, "countdown")) id = kCountdown;
        else if (!strcmp(line, "nav")) { id = kNav; g_navInIni = true; }
        else if (!strcmp(line, "translate")) id = kTranslate;
        else if (!strcmp(line, "checklist")) continue;   // 代办清单与「待办」重复，已取消该小组件
        else if (!strcmp(line, "status")) id = kStatus;
        else if (!strcmp(line, "anni")) id = kAnni;
        else if (!strcmp(line, "festival")) id = kFestival;
        else if (!strcmp(line, "stock")) id = kStock;
        else if (!strcmp(line, "forex")) id = kForex;
        else if (!strcmp(line, "habit")) id = kHabit;
        else if (!strcmp(line, "muyu")) id = kMuyu;
        else if (!strcmp(line, "book")) id = kBook;
        else if (!strcmp(line, "pomo")) id = kPomo;
        else if (!strcmp(line, "music")) id = kMusic;
        else if (!strcmp(line, "todo") || !strcmp(line, "note")) { id = kNote; nidx = 1; }
        else if (!strncmp(line, "note", 4) && line[4] >= '1' && line[4] <= '9') { continue; }   // 旧版多便签：已合并为单个待办
        if (id < 0) continue;
        int en = 0, x = 0, y = 0, wv = 0, hv = 0, lv = -1;
        int got = sscanf(eq + 1, "%d|%d|%d|%d|%d|%d", &en, &x, &y, &wv, &hv, &lv);
        if (got < 1) continue;
        St* s = nullptr;
        s = &g_w[id];
        s->open = (en != 0);
        if (got >= 3 && (x != 0 || y != 0)) { s->x = x; s->y = y; }
        if (HasLevels(id)) {
            // 旧配置没有级别字段：按旧尺寸映射（旧小组件是 300 宽左右，默认归为「大」）
            int level = (got >= 6 && lv >= 0 && lv <= 3) ? lv : 2;
            if (got >= 6 && lv >= 0 && lv <= 3 && (lv == 3 || lv == 0 || lv == 1)) level = lv;
            if (id == kNav && level == 3) level = 2;   // 网址导航没有内嵌展开卡片，展开即弹出导航面板
            s->sizeLevel = level;
            int nw = 0, nh = 0;
            LevelDims(id, level, nw, nh);
            s->w = nw;
            s->h = nh;
        } else if (got >= 5 && wv >= 100 && hv >= 100) {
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
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_DLGMODALFRAME, L"WmCityDlg", Tr(L"手动选择城市", L"Choose City"),
                             WS_POPUP | WS_CAPTION | WS_SYSMENU | WS_VISIBLE, x, y, 348, 178,
                             owner, nullptr, g_inst, nullptr);
    if (!h) { g_cityDlg = nullptr; return false; }
    st.hwnd = h;
    HWND lab = CreateWindowExW(0, L"STATIC", Tr(L"输入城市名称（中文，如：合肥、北京、上海）", L"Enter a city name (e.g. Hefei, Beijing, Shanghai)"), WS_CHILD | WS_VISIBLE,
                               16, 14, 310, 20, h, nullptr, g_inst, nullptr);
    HWND ed = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                              16, 40, 310, 26, h, (HMENU)100, g_inst, nullptr);
    HWND ok = CreateWindowExW(0, L"BUTTON", Tr(L"确定", L"OK"), WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON,
                              162, 82, 80, 28, h, (HMENU)1, g_inst, nullptr);
    HWND ca = CreateWindowExW(0, L"BUTTON", Tr(L"取消", L"Cancel"), WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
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
    AppendMenuW(m, MF_STRING | (s.wManual ? 0 : MF_CHECKED), 1, Tr(L"自动定位（按当前网络位置）", L"Auto Locate (by network)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    const int n = (int)(sizeof(kCityPresets) / sizeof(kCityPresets[0]));
    for (int i = 0; i < n; ++i) {
        const bool cur = s.wManual && s.wCity == kCityPresets[i].name;
        AppendMenuW(m, MF_STRING | (cur ? MF_CHECKED : 0), 100 + i, kCityPresets[i].name);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, Tr(L"自定义城市…", L"Custom City…"));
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
        const std::wstring tip = Tr(L"拖动鼠标框选截图区域   ·   框选后可用工具栏标注、保存、复制   ·   Esc / 右键取消", L"Drag to select a screenshot area   ·   Annotate, save or copy from the toolbar   ·   Esc / right-click to cancel");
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

void TodoCommitInput(St& s) {
    std::wstring t = s.todoInput;
    // 去首尾空格
    while (!t.empty() && (t.front() == L' ' || t.front() == L'\t')) t.erase(t.begin());
    while (!t.empty() && (t.back() == L' ' || t.back() == L'\t')) t.pop_back();
    if (t.empty() || s.todoLists.empty()) return;
    const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
    s.todoLists[li].items.push_back({ t, false, s.todoInputRemindAt, false });
    s.todoInput.clear();
    s.todoInputRemindAt = 0;
    SaveTodoData(s);
}

bool ParseCdDateW(const std::wstring& in, int& y, int& m, int& d) {
    int v[3] = { 0, 0, 0 };
    int part = 0;
    bool has = false;
    for (wchar_t c : in) {
        if (c >= L'0' && c <= L'9') {
            if (part < 3) { v[part] = v[part] * 10 + (c - L'0'); has = true; }
        } else if (c == L'/' || c == L'-' || c == L'.') {
            if (part < 2) ++part;
            else break;
        } else break;
    }
    if (!has) return false;
    if (part == 0) {
        // 只输入了 8 位数字：YYYYMMDD
        if (v[0] < 19000101) return false;
        y = v[0] / 10000; m = (v[0] / 100) % 100; d = v[0] % 100;
    } else { y = v[0]; m = v[1]; d = v[2]; }
    if (y < 1970) y = 1970;
    if (y > 2099) y = 2099;
    if (m < 1 || m > 12 || d < 1) return false;
    const int dim = lunar::DaysInMonth(y, m);
    if (d > dim) d = dim;
    return true;
}

void ApplyConvInput(St& s) {
    if (s.convValueFocus < 0) return;
    const std::wstring b = s.convBuf;
    if (b.empty() || b == L"-" || b == L"." || b == L"-.") {
        if (s.convValueFocus == 0) s.convBaseVal = 0.0;
        else if (s.convValueFocus >= 10 && s.convValueFocus < 10 + LoanFieldCount(s)) LoanSetField(s, s.convValueFocus - 10, 0.0);
        else if (s.convValueFocus >= 20 && s.convValueFocus < 23) TaxSetField(s, s.convValueFocus - 20, 0.0);
        return;
    }
    wchar_t* end = nullptr;
    const double v = wcstod(b.c_str(), &end);
    if (end == b.c_str() || !std::isfinite(v)) return;
    if (s.convValueFocus == 0) {
        s.convBaseVal = v;
    } else if (s.convValueFocus >= 10 && s.convValueFocus < 10 + LoanFieldCount(s)) {
        LoanSetField(s, s.convValueFocus - 10, v);
    } else if (s.convValueFocus >= 20 && s.convValueFocus < 23) {
        TaxSetField(s, s.convValueFocus - 20, v);
    }
}
void OnKey(St& s, int key) {
    if (s.id == kShot) {
        if (key == 0) DoScreenshot(s, false);
        else if (key == 1) DoScreenshot(s, true);
        return;
    }
    if (s.id == kNav) {
        // 中/大卡片上的站点瓦片：单击直接用默认浏览器打开对应网址
        if (key >= 300 && key < 308) {
            ShellExecuteW(s.hwnd, L"open", NavSites()[key - 300].url, nullptr, nullptr, SW_SHOWNORMAL);
        }
        return;
    }
    // ---------------- 展开面板
    if (s.sizeLevel == 3) {
        if (s.id == kWeather) {
            if (key == 0) CollapseExpand(s);
        } else if (s.id == kCalendar) {
            if (key == 0) CollapseExpand(s);
            else if (!UiIsEN()) {
                auto fixYM = [&]() {
                    while (s.calM < 1) { s.calM += 12; --s.calY; }
                    while (s.calM > 12) { s.calM -= 12; ++s.calY; }
                    if (s.calY < 2020) { s.calY = 2020; s.calM = max(s.calM, 1); }
                    if (s.calY > 2045) { s.calY = 2045; s.calM = min(s.calM, 12); }
                };
                if (key == 1) { --s.calM; fixYM(); s.userNavigated = true; }
                else if (key == 2) { ++s.calM; fixYM(); s.userNavigated = true; }
                else if (key == 3) { --s.calY; fixYM(); s.userNavigated = true; }
                else if (key == 4) { ++s.calY; fixYM(); s.userNavigated = true; }
                else if (key == 5) {
                    CalendarInitMonth(s);
                } else if (key == 6) {
                    s.calWeekStart = s.calWeekStart == 0 ? 1 : 0;
                } else if (key >= 20 && key < 62) {
                    const int idx = key - 20;
                    SYSTEMTIME lt; GetLocalTime(&lt);
                    const int vy = s.calY ? s.calY : lt.wYear, vm = s.calM ? s.calM : lt.wMonth;
                    const int firstMon = lunar::WeekdayMon(vy, vm, 1);
                    const int firstCol = (s.calWeekStart == 0) ? ((firstMon + 1) % 7) : firstMon;
                    const long long base = lunar::DaysFromCivil(vy, vm, 1) - firstCol;
                    int cyy = 0, cmm = 0, cdd = 0;
                    lunar::CivilFromDays(base + idx, cyy, cmm, cdd);
                    s.calSelY = cyy; s.calSelM = cmm; s.calSelD = cdd;
                    if (cyy != vy || cmm != vm) {
                        s.calY = cyy; s.calM = cmm; s.userNavigated = true;
                    }
                }
            } else if (key == 1) { --s.calY; s.userNavigated = true; }
            else if (key == 2) { ++s.calY; s.userNavigated = true; }
            else if (key >= 10 && key < 22) {
                s.calM = key - 9;
                s.userNavigated = true;
            }
        } else if (s.id == kCalculator) {
            if (key == 900) { CollapseExpand(s); return; }
            if (key >= 1000 && key < 1000 + kConvToolCount) {
                s.convTool = key - 1000;
                s.convValueFocus = -1;
                s.convBuf.clear();
                s.convBufFresh = false;
                s.convScroll = 0;
                EnsureConvSideVisible(s, s.h);
                return;
            }
            if (key >= 2000 && key < 2036) {
                SciFeedKey(s, key - 2000);
                return;
            }
            if (key >= 2100 && key < 2122) {
                if (key == 2100) { s.fnFocus = 1; }
                else if (key == 2101) { s.fnFocus = 2; }
                else if (key == 2102) { s.fnFocus = 0; FuncEval(s); }
                else if (key == 2103) { s.fnExpr.clear(); s.fnX = L"1"; s.fnResult.clear(); s.fnErr = false; s.fnFocus = 1; }
                else {
                    const int ci = key - 2110;
                    if (ci >= 0 && ci < 12) {
                        if (s.fnExpr.size() + wcslen(kFnChips[ci]) <= 100) s.fnExpr += kFnChips[ci];
                        s.fnFocus = 1;
                        s.fnResult.clear();
                        s.fnErr = false;
                    }
                }
                return;
            }
            if (s.convTool == kToolBasic) {
                if (key >= 0 && key < 20) {
                    if (key == 0) {
                        const float kw = (520.0f - 40.0f - 3.0f * 10.0f) / 4.0f;
                        const float splitX = CvCx(s) - 260.0f + 20.0f + kw * 0.5f;
                        CalcFeed(s, s.pressPt.x < splitX ? L"(" : L")");
                    } else CalcFeed(s, kCalcKeys[key]);
                }
            } else if (s.convTool == kToolLoan) {
                if (key >= 430 && key <= 432) {
                    const int nt = key - 430;
                    if (s.loanType != nt) { s.loanType = nt; s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false; s.loanShowResult = false; }
                } else if (key >= 440 && key <= 444) {
                    const int fi = key - 440;
                    if (fi < LoanFieldCount(s)) {
                        s.convValueFocus = 10 + fi;
                        s.convBuf = LoanFieldDisplay(s, fi);
                        s.convBufFresh = true;
                    }
                } else if (key == 433) {
                    s.loanEqualPrincipal = !s.loanEqualPrincipal;
                } else if (key == 434) {
                    ApplyConvInput(s);
                    s.convValueFocus = -1;
                    s.convBuf.clear();
                    s.convBufFresh = false;
                    s.loanShowResult = true;
                }
            } else if (s.convTool == kToolTax) {
                if (key >= 450 && key <= 452) {
                    const int nt = key - 450;
                    if (s.taxType != nt) { s.taxType = nt; s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false; }
                } else if (key == 453) {
                    const int curM = (s.taxMonth >= 1 && s.taxMonth <= 12) ? s.taxMonth : CurrentMonthNow();
                    s.taxMonth = curM % 12 + 1;
                } else if (key >= 460 && key <= 462) {
                    const int fi = key - 460;
                    s.convValueFocus = 20 + fi;
                    wchar_t b[32] = {};
                    swprintf(b, 32, L"%.0f", TaxFieldValue(s, fi));
                    s.convBuf = b;
                    s.convBufFresh = true;
                }
            } else if (s.convTool == kToolRadix) {
                if (key >= 500 && key <= 503) RadixSelectBase(s, key - 500);
                else if (key >= 510 && key <= 525) RadixPushKey(s, key - 510);
                else if (key == 526) { if (!s.convRadixBuf.empty()) s.convRadixBuf.pop_back(); }
                else if (key == 527) { s.convRadixBuf.clear(); }
            } else if (s.convTool == kToolSci) {
                // 已在上方按 2000+ 处理
            } else if (s.convTool == kToolFunc) {
                // 已在上方按 2100+ 处理
            } else {
                const ConvToolDef& td = kConvTools[s.convTool];
                const int base = max(0, min(s.convBase, td.n - 1));
                if (key == 90) {
                    s.convValueFocus = 0;
                    s.convBuf = ConvValueStr(s.convTool, base, s.convBaseVal, base);
                    s.convBufFresh = true;
                } else if (key >= 300 && key < 300 + td.n) {
                    const int i = key - 300;
                    if (i != base) {
                        const double v = ConvConvert(s.convTool, base, i, s.convBaseVal);
                        s.convBase = i;
                        s.convBaseVal = v;
                        s.convValueFocus = -1;
                        s.convBuf.clear();
                        s.convBufFresh = false;
                        s.convScroll = 0;
                    }
                }
            }
        } else if (s.id == kNote) {
            TodoEnsure(s);
            if (key == 0 || key == 60) {
                s.todoInputFocus = false;
                s.todoSearchFocus = false;
                SaveTodoData(s);
                CollapseExpand(s);
            } else if (key == 61) {
                s.todoSearchFocus = true;
                s.todoInputFocus = false;
            } else if (key == 65) {
                s.todoInputFocus = true;
                s.todoSearchFocus = false;
            } else if (key == 62) {
                s.todoLists.push_back({ Tr(L"新建列表 ", L"New List ") + std::to_wstring(s.todoLists.size() + 1), {} });
                s.todoList = (int)s.todoLists.size() - 1;
                s.todoInput.clear();
                s.todoInputRemindAt = 0;
                SaveTodoData(s);
                if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
            } else if (key == 68) {
                long long out = s.todoInputRemindAt;
                if (PromptTodoRemind(s.hwnd, s.todoInputRemindAt, out)) {
                    s.todoInputRemindAt = out;
                    if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
                }
            } else if (key >= 400 && key < 410) {
                const int li = key - 400;
                if (li >= 0 && li < (int)s.todoLists.size()) {
                    bool doDel = true;
                    if (!s.todoLists[li].items.empty()) {
                        const std::wstring msg = Tr(L"确定删除列表「", L"Delete list \"") + s.todoLists[li].name + Tr(L"」？\n其中 ", L"\"?\nIts ") +
                                                 std::to_wstring(s.todoLists[li].items.size()) + Tr(L" 条待办也会一并删除。", L" to-do(s) will also be deleted.");
                        doDel = (MessageBoxW(s.hwnd, msg.c_str(), Tr(L"删除列表", L"Delete List"),
                                             MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) == IDYES);
                    }
                    if (doDel) {
                        s.todoLists.erase(s.todoLists.begin() + li);
                        if (s.todoList >= (int)s.todoLists.size()) s.todoList = max(0, (int)s.todoLists.size() - 1);
                        s.todoSearch.clear();
                        s.todoInput.clear();
                        s.todoInputRemindAt = 0;
                        SaveTodoData(s);
                        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
                    }
                }
            } else if (key == 63) {
                const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
                if (!s.todoLists.empty()) {
                    auto& items = s.todoLists[li].items;
                    items.erase(std::remove_if(items.begin(), items.end(), [](const TodoItem& it) { return it.done; }), items.end());
                    SaveTodoData(s);
                }
            } else if (key == 64) {
                s.todoShowDone = !s.todoShowDone;
            } else if (key >= 70 && key < 80) {
                const int li = key - 70;
                if (li < (int)s.todoLists.size()) {
                    s.todoList = li;
                    s.todoSearch.clear();
                    s.todoInput.clear();
                    s.todoInputRemindAt = 0;
                }
            } else if (key >= 500 && key < 600) {
                const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
                if (!s.todoLists.empty()) {
                    const int i = key - 500;
                    if (i < (int)s.todoLists[li].items.size()) {
                        long long out = s.todoLists[li].items[i].remindAt;
                        if (PromptTodoRemind(s.hwnd, s.todoLists[li].items[i].remindAt, out)) {
                            s.todoLists[li].items[i].remindAt = out;
                            s.todoLists[li].items[i].reminded = false;
                            SaveTodoData(s);
                            if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
                        }
                    }
                }
            } else if (key == 66) {
                if (!s.todoLists.empty()) s.todoList = 0;
            } else if (key == 67) {
                if (!s.todoLists.empty()) s.todoList = (s.todoList + 1) % (int)s.todoLists.size();
            } else if (key >= 200 && key < 300) {
                const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
                if (!s.todoLists.empty()) {
                    const int i = key - 200;
                    if (i < (int)s.todoLists[li].items.size()) {
                        s.todoLists[li].items[i].done = !s.todoLists[li].items[i].done;
                        SaveTodoData(s);
                    }
                }
            }
        } else if (s.id == kTranslate) {
            if (key == 0) {
                s.trFocus = false;
                CollapseExpand(s);
            } else if (key >= 1 && key <= 3) {
                s.trDir = key - 1;
            } else if (key == 10) {
                s.trFocus = true;
            } else if (key == 11) {
                StartTranslate(s);
            } else if (key == 12) {
                CopyTextToClipboard(s.hwnd, s.trResult);
            } else if (key == 13) {
                s.trInput.clear();
                s.trResult.clear();
                s.trErr.clear();
                s.trGen++;
                s.trBusy = false;
                s.trFocus = true;
            }
        } else if (s.id == kChecklist) {
            LoadChecklist(s);
            if (key == 0) {
                s.ckInputFocus = false;
                SaveChecklist(s);
                CollapseExpand(s);
            } else if (key == 63) {
                ChecklistClearDone(s);
            } else if (key == 65) {
                s.ckInputFocus = true;
            } else if (key >= 200 && key < 300) {
                const int i = key - 200;
                if (i < (int)s.ckItems.size()) {
                    s.ckItems[i].done = !s.ckItems[i].done;
                    SaveChecklist(s);
                }
            } else if (key >= 300 && key < 400) {
                const int i = key - 300;
                if (i < (int)s.ckItems.size()) {
                    s.ckItems.erase(s.ckItems.begin() + i);
                    SaveChecklist(s);
                }
            }
        } else if (s.id == kCountdown) {
            LoadCountdown(s);
            if (key == 0) {
                s.cdFocus = 0;
                SaveCountdown(s);
                CollapseExpand(s);
            } else if (key == 1) {
                s.cdFocus = (s.cdFocus == 1) ? 0 : 1;
            } else if (key == 3) {
                if (s.cdFocus == 2) s.cdFocus = 0;
                else {
                    s.cdFocus = 2;
                    wchar_t b[32];
                    swprintf(b, 32, L"%d/%02d/%02d", s.cdYear, s.cdMonth, s.cdDay);
                    s.cdDateBuf = b;
                }
            } else if (key == 2) {
                SYSTEMTIME lt;
                GetLocalTime(&lt);
                s.cdYear = lt.wYear; s.cdMonth = lt.wMonth; s.cdDay = lt.wDay;
                s.cdFocus = 0;
                SaveCountdown(s);
            } else if (key == 4) {
                s.cdRepeat = (s.cdRepeat + 1) % 5;
                SaveCountdown(s);
            } else if (key >= 10 && key < 18) {
                s.cdColor = key - 10;
            } else if (key == 20) {
                s.cdColorTab = false;
            } else if (key == 21) {
                s.cdColorTab = true;
                s.cdCustomBg.clear();
                SaveCountdown(s);
            } else if (key == 22) {
                // 选择自定义图片
                wchar_t file[1024] = {};
                OPENFILENAMEW ofn = {};
                ofn.lStructSize = sizeof(ofn);
                ofn.hwndOwner = s.hwnd;
                ofn.lpstrFilter = L"图片 (*.jpg;*.jpeg;*.png;*.bmp;*.webp)\0*.jpg;*.jpeg;*.png;*.bmp;*.webp\0所有文件\0*.*\0";
                ofn.lpstrFile = file;
                ofn.nMaxFile = 1023;
                ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
                if (GetOpenFileNameW(&ofn)) {
                    s.cdCustomBg = file;
                    s.cdColorTab = false;
                    SaveCountdown(s);
                }
            } else if (key >= 30 && key < 36) {
                s.cdBg = key - 30;
                s.cdCustomBg.clear();
                SaveCountdown(s);
            } else if (key >= 40 && key < 46) {
                s.cdColorTab = true;
                s.cdBg = key - 40;
                SaveCountdown(s);
            } else if (key == 46) {
                if (s.w > 0) {
                    const float fx = (float)s.pressPt.x;
                    const int pct = max(0, min(80, (int)((fx - 98.0f) / 188.0f * 100.0f + 0.5f)));
                    s.cdMask = pct;
                }
            } else if (key >= 51 && key <= 53) {
                s.cdPreview = key - 51;
            } else if (key == 50) {
                s.cdFocus = 0;
                SaveCountdown(s);
                CollapseExpand(s);
            }
        } else if (s.id == kStatus) {
            if (key == 0) CollapseExpand(s);
        } else if (s.id == kAnni) {
            if (key == 0) {
                s.anniFocus = 0;
                CollapseExpand(s);
            } else if (key == 201) {
                s.anniFocus = 1;
            } else if (key == 202) {
                s.anniFocus = 2;
            } else if (key == 203) {
                s.anniAnnual = !s.anniAnnual;
            } else if (key == 204) {
                ExAddAnni(s);
            } else if (key >= 300 && key < 400) {
                ExDelAnni(s, key - 300);
            }
        } else if (s.id == kFestival) {
            if (key == 0) CollapseExpand(s);
        } else if (s.id == kStock) {
            if (key == 0) {
                CollapseExpand(s);
            } else if (key == 204) {
                ExAddStock(s);
            } else if (key == 206) {
                s.stockLastTry = GetTickCount();
                ExStartStockFetch(s);
            } else if (key >= 300 && key < 400) {
                ExDelStock(s, key - 300);
            }
        } else if (s.id == kForex) {
            if (key == 0) CollapseExpand(s);
            else if (key == 204) {
                s.forexLastTry = GetTickCount();
                ExStartForexFetch(s);
            }
        } else if (s.id == kHabit) {
            if (key == 0) {
                s.habitFocus = false;
                CollapseExpand(s);
            } else if (key == 204) {
                ExAddHabit(s);
            } else if (key == 205) {
                s.habitFocus = true;
            } else if (key >= 100 && key < 200) {
                ExToggleHabit(s, key - 100);
            } else if (key >= 300 && key < 400) {
                ExDelHabit(s, key - 300);
            }
        } else if (s.id == kMuyu) {
            if (key == 0) CollapseExpand(s);
            else if (key == 500) ExMuyuHit(s);
        } else if (s.id == kBook) {
            if (key == 0) {
                s.bookFocus = false;
                CollapseExpand(s);
            } else if (key == 207) {
                s.bookFocus = false;
                ExBookShiftMonth(s, -1);
            } else if (key == 208) {
                s.bookFocus = false;
                ExBookShiftMonth(s, 1);
            } else if (key == 209) {
                s.bookFocus = false;
                s.bookYM = ExBookCurYm();
            } else if (key == 201) {
                s.bookIncome = false;
            } else if (key == 202) {
                s.bookIncome = true;
            } else if (key == 203) {
                s.bookFocus = true;
            } else if (key == 204) {
                ExAddBook(s);
            } else if (key >= 210 && key < 218) {
                s.bookCat = key - 210;
            } else if (key >= 300 && key < 400) {
                ExDelBook(s, key - 300);
            }
        } else if (s.id == kPomo) {
            if (key == 0) CollapseExpand(s);
            else if (key == 1) ExPomoToggle(s);
            else if (key == 2) ExPomoReset(s);
            else if (key >= 3 && key <= 5) ExPomoSetMode(s, key - 3);
        } else if (s.id == kMusic) {
            if (key == 0) CollapseExpand(s);
            else if (key == 1) ExMusicToggle(s);
            else if (key == 2) ExMusicStep(s, -1);
            else if (key == 3) ExMusicStep(s, 1);
            else if (key == 4) ExMusicSeekAt(s, s.pressPt.x);
            else if (key == 5) ExMusicSetVolume(s, s.musicVol - 5);
            else if (key == 6) ExMusicSetVolume(s, s.musicVol + 5);
            else if (key == 7) ExMusicAddFiles(s);
            else if (key == 8) ExMusicClear(s);
            else if (key == 9) ExMusicAddFolder(s);
            else if (key >= 10 && key <= 12) ExMusicSetLoop(s, key - 10);
            else if (key >= 1000 && key < 1000 + (int)s.musicList.size()) ExMusicOpen(s, key - 1000, true);
        }
        return;
    }

    // ---------------- 紧凑卡片（小 / 中 / 大）
    if (s.id == kWeather) {
        return;
    }
    if (s.id == kCalendar) {
        return;
    }
    if (s.id == kCalculator) {
        if (s.sizeLevel == 0) return;
        if (key >= 100 && key < 108) {
            s.convTool = kConvGridTools[key - 100];
            s.convBase = 0;
            s.convBaseVal = 1.0;
            GotoLevel(s, 3);
        }
        return;
    }
    if (s.id == kNote) {
        TodoEnsure(s);
        if (s.sizeLevel == 1 || s.sizeLevel == 2) {
            if (key == 0) {
                s.todoInputFocus = true;
                s.todoSearchFocus = false;
                GotoLevel(s, 3);
            } else if (key >= 100 && key < 105) {
                const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
                if (!s.todoLists.empty()) {
                    int shown = 0, idx = -1;
                    for (int i = 0; i < (int)s.todoLists[li].items.size(); ++i) {
                        const TodoItem& it = s.todoLists[li].items[i];
                        if (!s.todoShowDone && it.done) continue;
                        if (shown == key - 100) { idx = i; break; }
                        ++shown;
                    }
                    if (idx >= 0) {
                        s.todoLists[li].items[idx].done = !s.todoLists[li].items[idx].done;
                        SaveTodoData(s);
                    }
                }
            }
        }
        return;
    }
    if (s.id == kTranslate) {
        return;
    }
    if (s.id == kChecklist) {
        LoadChecklist(s);
        if (s.sizeLevel == 1 || s.sizeLevel == 2) {
            const int maxN = (s.sizeLevel == 1) ? 5 : 4;
            if (key >= 100 && key < 100 + maxN) {
                const int i = key - 100;
                if (i < (int)s.ckItems.size()) {
                    s.ckItems[i].done = !s.ckItems[i].done;
                    SaveChecklist(s);
                }
            }
        }
        return;
    }
    if (s.id == kCountdown) {
        if (key == 0) {
            // 绿色 + 打开设置面板
            s.cdPreview = min(2, s.sizeLevel);
            GotoLevel(s, 3);
        }
        return;
    }
    if (s.id == kHabit) {
        if (key >= 100 && key < 120) ExToggleHabit(s, key - 100);
        return;
    }
    if (s.id == kMuyu) {
        if (key == 500) ExMuyuHit(s);
        return;
    }
    if (s.id == kPomo) {
        if (key == 1) ExPomoToggle(s);
        else if (key == 2) ExPomoReset(s);
        else if (s.sizeLevel == 1 && key == 3) ExPomoSetMode(s, (s.pomoMode + 1) % 3);
        else if (s.sizeLevel == 2 && key >= 3 && key <= 5) ExPomoSetMode(s, key - 3);
        return;
    }
    if (s.id == kMusic) {
        if (key == 1) ExMusicToggle(s);
        else if (key == 2) ExMusicStep(s, -1);
        else if (key == 3) ExMusicStep(s, 1);
        else if (key == 4) ExMusicSeekAt(s, s.pressPt.x);
        else if (key == 7) { if (s.musicList.empty()) ExMusicAddFiles(s); else ExMusicAddFiles(s); }
        return;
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
    if (s.id == kWeather) lstrcpyW(title, Tr(L"桌面小组件 · 天气", L"Desktop Widget · Weather"));
    else if (s.id == kCalendar) lstrcpyW(title, Tr(L"桌面小组件 · 日历", L"Desktop Widget · Calendar"));
    else if (s.id == kNote) lstrcpyW(title, Tr(L"桌面小组件 · 待办", L"Desktop Widget · To-Do"));
    else if (s.id == kShot) lstrcpyW(title, Tr(L"桌面小组件 · 截图", L"Desktop Widget · Screenshot"));
    else if (s.id == kCountdown) lstrcpyW(title, Tr(L"桌面小组件 · 倒计时", L"Desktop Widget · Countdown"));
    else if (s.id == kNav) lstrcpyW(title, Tr(L"桌面小组件 · 网址导航", L"Desktop Widget · Quick Links"));
    else if (s.id == kTranslate) lstrcpyW(title, Tr(L"桌面小组件 · AI 翻译", L"Desktop Widget · AI Translate"));
    else if (s.id == kChecklist) lstrcpyW(title, Tr(L"桌面小组件 · 代办清单", L"Desktop Widget · Checklist"));
    else if (s.id == kStatus) lstrcpyW(title, Tr(L"桌面小组件 · 系统状态", L"Desktop Widget · System Status"));
    else if (s.id == kAnni) lstrcpyW(title, Tr(L"桌面小组件 · 纪念日", L"Desktop Widget · Anniversary"));
    else if (s.id == kFestival) lstrcpyW(title, Tr(L"桌面小组件 · 节日", L"Desktop Widget · Festivals"));
    else if (s.id == kStock) lstrcpyW(title, Tr(L"桌面小组件 · 股票", L"Desktop Widget · Stocks"));
    else if (s.id == kForex) lstrcpyW(title, Tr(L"桌面小组件 · 汇率", L"Desktop Widget · Exchange Rate"));
    else if (s.id == kHabit) lstrcpyW(title, Tr(L"桌面小组件 · 习惯养成", L"Desktop Widget · Habits"));
    else if (s.id == kMuyu) lstrcpyW(title, Tr(L"桌面小组件 · 赛博木鱼", L"Desktop Widget · Cyber Muyu"));
    else if (s.id == kBook) lstrcpyW(title, Tr(L"桌面小组件 · 记账", L"Desktop Widget · Expenses"));
    else if (s.id == kPomo) lstrcpyW(title, Tr(L"桌面小组件 · 番茄时钟", L"Desktop Widget · Pomodoro"));
    else if (s.id == kMusic) lstrcpyW(title, Tr(L"桌面小组件 · 音乐播放", L"Desktop Widget · Music Player"));
    else lstrcpyW(title, Tr(L"桌面小组件 · 换算器", L"Desktop Widget · Converter"));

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
        LoadTodoData(s);
        s.todoInputFocus = false;
        s.todoSearchFocus = false;
        SetTimer(h, kTimerTodo, 1000, nullptr);
        TodoCheckReminders(s);
    } else if (s.id == kCountdown) {
        LoadCountdown(s);
    } else if (s.id == kTranslate) {
        s.trFocus = false;
        s.trBusy = false;
        s.trErr.clear();
    } else if (s.id == kChecklist) {
        LoadChecklist(s);
        s.ckInputFocus = false;
    } else if (s.id == kShot) {
        s.shotMsg.clear();
        s.shotMsgUntil = 0;
    } else if (s.id == kStatus) {
        s.sysInit = false;
        UpdateSystemStatus(s);
        SetTimer(h, kTimerStatus, 1000, nullptr);
    } else if (s.id == kAnni) {
        ExLoadAnniv(s);
        s.anniFocus = 0;
    } else if (s.id == kFestival) {
        // 无需初始化，按当前日期实时计算
    } else if (s.id == kStock) {
        ExLoadStocks(s);
        s.stockInput.clear();
        s.stockFailed = false;
        s.stockLastTry = GetTickCount();
        ExStartStockFetch(s);
        SetTimer(h, kTimerStock, 15000, nullptr);
    } else if (s.id == kForex) {
        ExLoadForex(s);
        s.forexLastTry = GetTickCount();
        ExStartForexFetch(s);
        SetTimer(h, kTimerForex, 1800000, nullptr);
    } else if (s.id == kHabit) {
        ExLoadHabits(s);
        s.habitFocus = false;
    } else if (s.id == kMuyu) {
        ExLoadMuyu(s);
        s.muyuAnim = 0.0f;
    } else if (s.id == kBook) {
        ExLoadBooks(s);
        s.bookFocus = false;
    } else if (s.id == kPomo) {
        ExLoadPomo(s);
        SetTimer(h, kTimerPomo, 250, nullptr);
    } else if (s.id == kMusic) {
        ExMusicLoad(s);
        if (s.musicIdx >= 0 && s.musicIdx < (int)s.musicList.size()) {
            ExMusicLoadLyrics(s, s.musicList[s.musicIdx]);
            ExMusicLoadArt(s, s.musicList[s.musicIdx]);
            ExMusicEnsureVisible(s, s.musicIdx);
            // 预加载当前曲目（不自动播放），让暂停状态也能显示总时长并支持拖动进度条
            if (!g_musicMciOpen) ExMusicOpen(s, s.musicIdx, false);
        }
        SetTimer(h, kTimerMusic, 500, nullptr);
        SetTimer(h, kTimerMusicSpin, 40, nullptr);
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
    if (s.sizeLevel == 3) RaiseDesktopLayerWindow(h);
    if (s.id == kNote) SyncNoteEdit(s);
    InvalidateRect(h, nullptr, TRUE);
}

void CloseWidget(St& s) {
    s.open = false;
    if (s.id == kNote && s.hwnd && s.todoLoaded) SaveTodoData(s);
    if (s.id == kCountdown && s.cdLoaded) SaveCountdown(s);
    if (s.id == kChecklist && s.ckLoaded) SaveChecklist(s);
    if (s.id == kAnni && s.anniLoaded) ExSaveAnniv(s);
    if (s.id == kHabit && s.habitLoaded) ExSaveHabits(s);
    if (s.id == kMuyu && s.muyuLoaded) ExSaveMuyu(s);
    if (s.id == kBook && s.bookLoaded) ExSaveBooks(s);
    if (s.id == kPomo && s.pomoLoaded) ExSavePomo(s);
    if (s.id == kStock && s.stockLoaded) ExSaveStocks(s);
    if (s.id == kMusic) { ExMusicCloseMci(); s.musicPlaying = false; }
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
    const bool lv = HasLevels(s.id);
    if (lv) {
        static const wchar_t* kLvName[4] = { L"小尺寸", L"中尺寸", L"大尺寸", L"展开面板" };
        static const wchar_t* kLvNameEn[4] = { L"Small", L"Medium", L"Large", L"Expanded Panel" };
        for (int i = 0; i < 4; ++i) {
            const wchar_t* lbl = (s.id == kNav && i == 3) ? Tr(L"打开网址导航", L"Open Quick Links") : Tr(kLvName[i], kLvNameEn[i]);
            const bool checked = (s.sizeLevel == i);
            AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : 0), 11 + i, lbl);
        }
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    }
    if (s.id == kWeather) {
        AppendMenuW(m, MF_STRING, 6, Tr(L"刷新天气", L"Refresh Weather"));
        HMENU cityMenu = CreatePopupMenu();
        AppendMenuW(cityMenu, MF_STRING | (s.wManual ? 0 : MF_CHECKED), 200, Tr(L"自动定位（按当前网络位置）", L"Auto Locate (by network)"));
        AppendMenuW(cityMenu, MF_SEPARATOR, 0, nullptr);
        const int cn = (int)(sizeof(kCityPresets) / sizeof(kCityPresets[0]));
        for (int i = 0; i < cn; ++i) {
            const bool cur = s.wManual && s.wCity == kCityPresets[i].name;
            AppendMenuW(cityMenu, MF_STRING | (cur ? MF_CHECKED : 0), 210 + i, kCityPresets[i].name);
        }
        AppendMenuW(cityMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(cityMenu, MF_STRING, 201, Tr(L"自定义城市…", L"Custom City…"));
        AppendMenuW(m, MF_POPUP, (UINT_PTR)cityMenu, Tr(L"切换城市", L"Change City"));
    }
    if (s.id == kCalendar) AppendMenuW(m, MF_STRING, 7, Tr(L"回到今天", L"Go to Today"));
    if (s.id == kNote) AppendMenuW(m, MF_STRING, 8, Tr(L"清理已完成待办", L"Clear Completed To-Dos"));
    if (s.id == kChecklist) AppendMenuW(m, MF_STRING, 9, Tr(L"清空已完成事项", L"Clear Completed Items"));
    if (s.id == kStock || s.id == kForex) AppendMenuW(m, MF_STRING, 15, Tr(L"立即刷新数据", L"Refresh Data Now"));
    if (s.id == kMuyu) AppendMenuW(m, MF_STRING | (s.muyuSound ? MF_CHECKED : 0), 16, Tr(L"木鱼音效", L"Wooden Fish Sound"));
    if (s.id == kPomo) AppendMenuW(m, MF_STRING, 17, Tr(L"重置番茄计时", L"Reset Pomodoro Timer"));
    if (s.id == kMusic) {
        HMENU loopMenu = CreatePopupMenu();
        AppendMenuW(loopMenu, MF_STRING | (s.musicLoop == 0 ? MF_CHECKED : 0), 21, Tr(L"顺序播放", L"Sequential Play"));
        AppendMenuW(loopMenu, MF_STRING | (s.musicLoop == 1 ? MF_CHECKED : 0), 22, Tr(L"单曲循环", L"Repeat One"));
        AppendMenuW(loopMenu, MF_STRING | (s.musicLoop == 2 ? MF_CHECKED : 0), 23, Tr(L"列表循环", L"Repeat All"));
        AppendMenuW(m, MF_POPUP, (UINT_PTR)loopMenu, Tr(L"播放模式", L"Play Mode"));
        AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(m, MF_STRING, 18, Tr(L"添加音乐…", L"Add Music…"));
        AppendMenuW(m, MF_STRING, 20, Tr(L"添加音乐文件夹…", L"Add Music Folder…"));
        AppendMenuW(m, MF_STRING, 19, Tr(L"清空播放列表", L"Clear Playlist"));
    }
    AppendMenuW(m, MF_STRING, 1, Tr(L"移到默认位置", L"Move to Default Position"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 2, Tr(L"移除小组件", L"Remove Widget"));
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
        SaveIni();
    } else if (cmd >= 11 && cmd <= 14 && lv) {
        GotoLevel(s, cmd - 11);
    } else if (cmd == 6) {
        FetchWeather(s);
    } else if (cmd == 200) {
        ApplyWeatherCity(s, false, L"", 0, 0);
    } else if (cmd == 201) {
        std::wstring name;
        if (PromptCityName(s.hwnd, name)) ApplyWeatherCity(s, true, name, 0, 0);
    } else if (cmd >= 210 && cmd < 210 + (int)(sizeof(kCityPresets) / sizeof(kCityPresets[0]))) {
        const CityPreset& c = kCityPresets[cmd - 210];
        ApplyWeatherCity(s, true, c.name, c.lat, c.lon);
    } else if (cmd == 7) {
        CalendarInitMonth(s);
        s.userNavigated = false;
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    } else if (cmd == 8) {
        TodoEnsure(s);
        if (!s.todoLists.empty()) {
            const int li = max(0, min(s.todoList, (int)s.todoLists.size() - 1));
            auto& items = s.todoLists[li].items;
            items.erase(std::remove_if(items.begin(), items.end(), [](const TodoItem& it) { return it.done; }), items.end());
            SaveTodoData(s);
            if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        }
    } else if (cmd == 2) {
        SetEnabled(s.id, false);
    } else if (cmd == 15) {
        if (s.id == kStock) { s.stockLastTry = GetTickCount(); ExStartStockFetch(s); }
        else if (s.id == kForex) { s.forexLastTry = GetTickCount(); ExStartForexFetch(s); }
    } else if (cmd == 16) {
        s.muyuSound = !s.muyuSound;
    } else if (cmd == 17) {
        ExPomoReset(s);
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
    } else if (cmd == 18) {
        ExMusicAddFiles(s);
    } else if (cmd == 19) {
        ExMusicClear(s);
    } else if (cmd == 20) {
        ExMusicAddFolder(s);
    } else if (cmd == 21) {
        ExMusicSetLoop(s, 0);
    } else if (cmd == 22) {
        ExMusicSetLoop(s, 1);
    } else if (cmd == 23) {
        ExMusicSetLoop(s, 2);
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

// 抗锯齿圆角收边：对 32bpp 预乘 BGRA 位图的四个圆角按 4×4 超采样覆盖率乘 alpha。
// 分层窗口(ULW)直接用逐像素 alpha 合成，这样圆角边缘平滑无锯齿，圆角外严格透明；
// 不再依赖 GDI+ 的非抗锯齿裁剪或 1 位 HRGN（那两者都会在圆弧处切出锯齿）。
void ApplyRoundedAlphaMask(void* bits, int w, int h, float rad) {
    if (!bits || w <= 0 || h <= 0 || rad <= 0.0f) return;
    const int R = (int)ceil(rad);
    if (R <= 0 || R * 2 > w || R * 2 > h) return;
    BYTE* base = (BYTE*)bits;
    const int stride = w * 4;
    const float r2 = rad * rad;
    const int SS = 4;
    for (int cy = 0; cy < 2; ++cy) {
        for (int cx = 0; cx < 2; ++cx) {
            for (int y = 0; y < R; ++y) {
                for (int x = 0; x < R; ++x) {
                    int inside = 0;
                    for (int sy = 0; sy < SS; ++sy) {
                        for (int sx = 0; sx < SS; ++sx) {
                            const float px = (float)x + ((float)sx + 0.5f) / (float)SS;
                            const float py = (float)y + ((float)sy + 0.5f) / (float)SS;
                            if (px >= rad || py >= rad) { ++inside; continue; }
                            const float dx = px - rad, dy = py - rad;
                            if (dx * dx + dy * dy <= r2) ++inside;
                        }
                    }
                    if (inside == SS * SS) continue;
                    const int px = cx ? (w - 1 - x) : x;
                    const int py = cy ? (h - 1 - y) : y;
                    BYTE* p = base + py * stride + px * 4;
                    if (inside == 0) {
                        p[0] = p[1] = p[2] = p[3] = 0;
                    } else {
                        const int cov = (inside * 255 + (SS * SS) / 2) / (SS * SS);
                        p[0] = (BYTE)((p[0] * cov + 127) / 255);
                        p[1] = (BYTE)((p[1] * cov + 127) / 255);
                        p[2] = (BYTE)((p[2] * cov + 127) / 255);
                        p[3] = (BYTE)((p[3] * cov + 127) / 255);
                    }
                }
            }
        }
    }
}

// 整窗透明度：ULW 使用预乘 alpha，按比例同时缩放 B/G/R/A 四个通道即可整体变通透。
void ApplyWindowOpacity(void* bits, int w, int h, int opacityPct) {
    if (!bits || w <= 0 || h <= 0 || opacityPct >= 100) return;
    const int pct = max(0, min(100, opacityPct));
    BYTE* p = (BYTE*)bits;
    const size_t n = (size_t)w * (size_t)h * 4u;
    for (size_t i = 0; i < n; ++i) p[i] = (BYTE)((p[i] * pct + 50) / 100);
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
            if (HasLevels(s.id)) {
                // 天气/日历/换算器/待办/倒计时：原生像素坐标绘制，不再按 300 基准缩放。
                // 整幅画面正常画完（含展开面板里的通栏顶栏/侧栏），窗口四角交给下方
                // ApplyRoundedAlphaMask 做抗锯齿收边：既不会有直角色块残留，也不会有锯齿。
                PaintWidget(g, s, w, hh);
            } else {
                const float k = (float)w / (float)kBaseW;
                if (k != 1.0f) g.ScaleTransform(k, k);
                PaintWidget(g, s, kBaseW, BaseH(s.id));
                DrawResizeGrip(g, w, hh, s.hotGrip);
            }
            g.ResetTransform();
        }
        float maskRad = 0.0f;
        if (HasLevels(s.id)) maskRad = (s.sizeLevel == 3) ? 18.0f : 16.0f;
        else if (s.id == kShot) maskRad = 8.0f;
        ApplyRoundedAlphaMask(bits, w, hh, maskRad);
        ApplyWindowOpacity(bits, w, hh, g_opacity);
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

bool OtherDesktopWidgetAbove(HWND h) {
    // GW_HWNDPREV = 更靠前/更上层；只往上扫，不能把自身也算进去
    for (HWND w = GetWindow(h, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w)) continue;
        wchar_t cls[64] = {};
        if (GetClassNameW(w, cls, 63) &&
            (!wcscmp(cls, L"WmDesktopWidget") || !wcscmp(cls, L"WmDesktopNav"))) {
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid != GetCurrentProcessId()) continue;
            // 两个同时展开的面板互相看见对方在上层时，若各自定时置顶会每 40ms 来回抢 z 序导致不停闪烁：
            // 对方也是展开状态就视为“同级”，不再触发自动置顶；只有点击/展开瞬间才主动置顶一次。
            St* ow = (St*)GetWindowLongPtrW(w, GWLP_USERDATA);
            if (ow && HasLevels(ow->id) && ow->sizeLevel == 3) continue;
            return true;
        }
    }
    return false;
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
            if (DesktopLayerRaiseActive()) break;   // 正在执行「展开面板置顶」：放行本次 z 序调整
            HWND a = DesktopLayerAnchor(h);
            if (a == h) wpz->flags |= SWP_NOZORDER;
            else wpz->hwndInsertAfter = a;
        }
        break;
    }
    case WM_NCHITTEST: {
        POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ScreenToClient(h, &pt);
        // 四级尺寸小组件：整卡交给客户区，自己处理点击切换/拖动，避免系统移动循环干扰“点一下”
        if (HasLevels(s.id)) return HTCLIENT;
        if (InGrip(s, pt.x, pt.y)) return HTCLIENT;
        return HitKey(s, pt.x, pt.y) >= 0 ? HTCLIENT : HTCAPTION;
    }
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt = {};
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            if (HasLevels(s.id)) {
                // 网址导航中/大卡片的站点瓦片：悬停显示手型光标
                if (s.id == kNav && HitKey(s, pt.x, pt.y) >= 0) {
                    SetCursor(LoadCursorW(nullptr, IDC_HAND));
                    return TRUE;
                }
            } else if (InGrip(s, pt.x, pt.y)) {
                SetCursor(LoadCursorW(nullptr, IDC_SIZENWSE));
                return TRUE;
            }
        }
        break;
    case WM_NCLBUTTONDBLCLK:
        return 0;
    case WM_LBUTTONDBLCLK: {
        // 四级小组件：双击空白处直接进入「展开」，不再单击依次切 小→中→大
        if (!HasLevels(s.id)) break;
        const int mx = GET_X_LPARAM(lp), my = GET_Y_LPARAM(lp);
        const int k = HitKey(s, mx, my);
        if (k >= 0) {
            // 双击落在按钮/按键上：按一次普通点击处理
            s.pressKey = k;
            s.pressPt.x = mx;
            s.pressPt.y = my;
            SetForegroundWindow(h);
            SetFocus(h);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        s.dragPending = false;
        s.dragMoved = false;
        s.pressKey = -1;
        if (s.sizeLevel < 3) GotoLevel(s, 3);
        return 0;
    }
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
        if (s.dragPending) {
            POINT cp = {};
            GetCursorPos(&cp);
            const int dx = cp.x - s.dragStartCursor.x, dy = cp.y - s.dragStartCursor.y;
            if (!s.dragMoved && (abs(dx) > 8 || abs(dy) > 8)) s.dragMoved = true;
            if (s.dragMoved) {
                int nx = s.dragStartPos.x + dx, ny = s.dragStartPos.y + dy;
                SnapWidgetWhileDragging(s, nx, ny);
                s.x = nx;
                s.y = ny;
                SetWindowPos(h, nullptr, s.x, s.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                return 0;
            }
        }
        if (s.cdDraggingMask) {
            const int mx = GET_X_LPARAM(lp);
            const int pct = max(0, min(80, (int)(((float)mx - 98.0f) / 188.0f * 100.0f + 0.5f)));
            if (pct != s.cdMask) { s.cdMask = pct; InvalidateRect(h, nullptr, FALSE); }
            return 0;
        }
        if (s.musicListScrolling && s.id == kMusic) {
            ExMusicScrollToY(s, GET_Y_LPARAM(lp));
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.musicSeeking && s.id == kMusic) {
            const int ms = ExMusicSeekMsAtX(s, GET_X_LPARAM(lp));
            if (ms != s.musicSeekMs) { s.musicSeekMs = ms; InvalidateRect(h, nullptr, FALSE); }
            return 0;
        }
        if (s.musicVolDragging && s.id == kMusic) {
            const float fx = (float)GET_X_LPARAM(lp);
            const int v = max(0, min(100, (int)((fx - 186.0f) / 156.0f * 100.0f + 0.5f)));
            if (v != s.musicVol) { s.musicVol = v; InvalidateRect(h, nullptr, FALSE); }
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
        bool g = HasLevels(s.id) ? false : InGrip(s, mx, my);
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
        if (HasLevels(s.id) && s.sizeLevel == 3 && OtherDesktopWidgetAbove(h)) RaiseDesktopLayerWindow(h);
        if (InGrip(s, mx, my) && !HasLevels(s.id)) {
            s.resizing = true;
            s.rzStartW = s.w;
            s.rzStartH = s.h;
            GetCursorPos(&s.rzStartCursor);
            SetCapture(h);
            SetFocus(h);
            return 0;
        }
        const int k = HitKey(s, mx, my);
        // 点击非输入区时收起文本焦点
        if (s.id == kNote) {
            if (k != 61) s.todoSearchFocus = false;
            if (k != 65) s.todoInputFocus = false;
        }
        if (s.id == kTranslate && k != 10) s.trFocus = false;
        if (s.id == kChecklist && k != 65) s.ckInputFocus = false;
        if (s.id == kCountdown && k != 1 && k != 3) s.cdFocus = 0;
        if (s.id == kAnni && k != 201 && k != 202) s.anniFocus = 0;
        if (s.id == kHabit && k != 205) s.habitFocus = false;
        if (s.id == kBook && k != 203) s.bookFocus = false;
        if (k >= 0) {
            s.pressKey = k;
            s.pressPt.x = mx;
            s.pressPt.y = my;
            SetForegroundWindow(h);
            SetFocus(h);
            if (s.id == kMusic && k == 13 && s.sizeLevel == 3) {
                // 播放列表滚动条：按下即定位并进入拖动
                s.musicListScrolling = true;
                ExMusicScrollToY(s, my);
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
                break;
            }
            if (s.id == kMusic && k == 4 && s.musicLenMs > 0) {
                // 音乐进度条：按下即进入拖动状态，松开时提交 seek
                s.musicSeeking = true;
                s.musicSeekMs = ExMusicSeekMsAtX(s, mx);
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
                break;
            }
            if (s.id == kMusic && k == 14 && s.sizeLevel == 3) {
                // 音量滑杆：按下立即跳到点击位置并进入拖动，松开时应用音量并保存
                s.musicVolDragging = true;
                s.musicVol = max(0, min(100, (int)(((float)mx - 186.0f) / 156.0f * 100.0f + 0.5f)));
                SetCapture(h);
                InvalidateRect(h, nullptr, FALSE);
                break;
            }
            if (k == 46) {
                const int pct = max(0, min(80, (int)(((float)mx - 98.0f) / 188.0f * 100.0f + 0.5f)));
                s.cdMask = pct;
                s.cdDraggingMask = true;
                SetCapture(h);
            }
            InvalidateRect(h, nullptr, FALSE);
        } else if (HasLevels(s.id)) {
            // 整卡可点可拖：按下时先记，移动超 3px 才算拖动，否则松手算“点一下”
            s.dragPending = true;
            s.dragMoved = false;
            s.dragSnapped = false;
            s.dragStartPos.x = s.x;
            s.dragStartPos.y = s.y;
            GetCursorPos(&s.dragStartCursor);
            SetCapture(h);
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
        if (s.cdDraggingMask) {
            s.cdDraggingMask = false;
            if (GetCapture() == h) ReleaseCapture();
            SaveCountdown(s);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.musicListScrolling && s.id == kMusic) {
            s.musicListScrolling = false;
            s.pressKey = -1;
            if (GetCapture() == h) ReleaseCapture();
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.musicSeeking && s.id == kMusic) {
            s.musicSeeking = false;
            s.pressKey = -1;
            if (GetCapture() == h) ReleaseCapture();
            ExMusicCommitSeek(s, s.musicSeekMs);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.musicVolDragging && s.id == kMusic) {
            s.musicVolDragging = false;
            s.pressKey = -1;
            if (GetCapture() == h) ReleaseCapture();
            ExMusicSetVolume(s, s.musicVol);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.pressKey >= 0) {
            int k = HitKey(s, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            int pressed = s.pressKey;
            s.pressKey = -1;
            if (k == pressed) OnKey(s, k);
            InvalidateRect(h, nullptr, FALSE);
        } else if (s.dragPending) {
            const bool moved = s.dragMoved;
            s.dragPending = false;
            s.dragMoved = false;
            if (GetCapture() == h) ReleaseCapture();
            if (!moved) {
                if (s.sizeLevel == 0) {
                    // 小尺寸卡片：单击直接打开（展开面板；网址导航则弹出导航面板）
                    GotoLevel(s, 3);
                } else {
                    // 中/大尺寸：单击不切换，双击空白处展开，小/中/大由右键菜单选择
                    InvalidateRect(h, nullptr, FALSE);
                }
            } else {
                // 松手：贴格子边则保持联动；否则按桌面网格吸附，避免点击手抖把组件留在偏移位置
                int nx = s.x, ny = s.y;
                FinishWidgetDrag(s, nx, ny);
                if (nx != s.x || ny != s.y) {
                    s.x = nx;
                    s.y = ny;
                    SetWindowPos(h, nullptr, s.x, s.y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                }
                SaveIni();
            }
        }
        break;
    }
    case WM_CAPTURECHANGED:
        if (s.resizing) {
            s.resizing = false;
            SaveIni();
        }
        s.dragPending = false;
        s.dragMoved = false;
        s.dragSnapped = false;
        s.cdDraggingMask = false;
        s.musicListScrolling = false;
        if (s.musicSeeking && s.id == kMusic) {
            // 鼠标仍按着时（捕获被其它窗口抢走）继续由 40ms 定时器跟踪并完成拖动；
            // 若已经松开则立即按当前预览位置开始播放
            if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                const int target = s.musicSeekMs;
                s.musicSeeking = false;
                s.pressKey = -1;
                ExMusicCommitSeek(s, target);
            }
        } else {
            s.musicSeeking = false;
        }
        if (s.musicVolDragging && s.id == kMusic) {
            if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                s.musicVolDragging = false;
                s.pressKey = -1;
                ExMusicSetVolume(s, s.musicVol);
            }
        } else {
            s.musicVolDragging = false;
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
    case WM_MOUSEWHEEL: {
        if (s.id == kCalculator && s.sizeLevel == 3) {
            POINT pt = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ScreenToClient(h, &pt);
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (pt.x >= 0 && pt.x < (int)kCvSideW && pt.y >= 48) {
                const int step = delta > 0 ? -48 : 48;
                s.convSideScroll = max(0, min(ConvSideMaxScroll(s.h), s.convSideScroll + step));
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
            if (s.convTool == kToolBasic) {
                const float px = CvCx(s) - 260.0f, pw = 520.0f;
                const int visibleRows = 4;
                const int maxSc = max(0, (int)s.calcHist.size() - visibleRows);
                if (maxSc > 0 && pt.x >= (int)(px + 20.0f) && pt.x <= (int)(px + pw - 20.0f) &&
                    pt.y >= 68 && pt.y <= 208) {
                    s.calcHistScroll = max(0, min(maxSc, s.calcHistScroll + (delta > 0 ? 1 : -1)));
                    InvalidateRect(h, nullptr, FALSE);
                    return 0;
                }
            }
            const int tool = s.convTool;
            if (tool >= kToolLen && tool <= kToolForce && tool != kToolRadix) {
                const ConvToolDef& td = kConvTools[tool];
                const float px = CvCx(s) - 190.0f, pw = 380.0f;
                if (pt.x >= (int)px && pt.x <= (int)(px + pw)) {
                    const float viewH = (float)s.h - 70.0f - 12.0f;
                    const float viewCardsH = viewH - 10.0f - 104.0f;
                    const int rows = (td.n - 1 + 1) / 2;
                    const int maxScroll = max(0, (int)(rows * 60.0f - 6.0f - viewCardsH));
                    if (maxScroll > 0) {
                        s.convScroll = max(0, min(maxScroll, s.convScroll + (delta > 0 ? -60 : 60)));
                        InvalidateRect(h, nullptr, FALSE);
                        return 0;
                    }
                }
            }
        }
        if (s.id == kMusic && s.sizeLevel == 3) {
            const int maxSc = ExMusicListMaxScroll(s);
            if (maxSc > 0) {
                const int delta = GET_WHEEL_DELTA_WPARAM(wp);
                s.musicListScroll = max(0, min(maxSc, s.musicListScroll + (delta > 0 ? -3 : 3)));
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
        }
        break;
    }
    case WM_KEYDOWN:
        if (s.id == kCalculator && s.sizeLevel == 3) {
            const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
            const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (s.convTool == kToolBasic) {
                if (wp == VK_RETURN) { CalcFeed(s, L"="); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_BACK) { CalcFeed(s, L"⌫"); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_ESCAPE) { CalcFeed(s, L"C"); InvalidateRect(h, nullptr, FALSE); return 0; }
            } else if (s.convTool == kToolSci && !ctrl && !alt) {
                if (wp == VK_RETURN) { SciEval(s); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_BACK) { SciBackspace(s); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_ESCAPE) { SciClear(s); InvalidateRect(h, nullptr, FALSE); return 0; }
            } else if (s.convTool == kToolFunc && !ctrl && !alt) {
                if (wp == VK_RETURN) { s.fnFocus = 0; FuncEval(s); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_TAB) { s.fnFocus = (s.fnFocus == 1) ? 2 : 1; InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_BACK) {
                    if (s.fnFocus == 1) { if (!s.fnExpr.empty()) s.fnExpr.pop_back(); }
                    else if (s.fnFocus == 2) { if (!s.fnX.empty()) s.fnX.pop_back(); }
                    else if (!s.fnExpr.empty()) s.fnExpr.pop_back();
                    s.fnErr = false; s.fnResult.clear();
                    InvalidateRect(h, nullptr, FALSE); return 0;
                } else if (wp == VK_ESCAPE) {
                    if (s.fnFocus) s.fnFocus = 0;
                    else { s.fnExpr.clear(); s.fnX = L"1"; s.fnResult.clear(); s.fnErr = false; }
                    InvalidateRect(h, nullptr, FALSE); return 0;
                }
            } else if (s.convTool == kToolRadix && !ctrl && !alt) {
                if (wp == VK_BACK) { if (!s.convRadixBuf.empty()) s.convRadixBuf.pop_back(); InvalidateRect(h, nullptr, FALSE); return 0; }
                else if (wp == VK_DELETE || wp == VK_ESCAPE) { s.convRadixBuf.clear(); InvalidateRect(h, nullptr, FALSE); return 0; }
            } else if (s.convTool == kToolLoan || s.convTool == kToolTax ||
                       (s.convTool >= kToolLen && s.convTool <= kToolForce && s.convTool != kToolRadix)) {
                if (s.convValueFocus >= 0) {
                    if (wp == VK_RETURN) {
                        ApplyConvInput(s); s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false;
                        InvalidateRect(h, nullptr, FALSE); return 0;
                    } else if (wp == VK_ESCAPE) {
                        s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false;
                        InvalidateRect(h, nullptr, FALSE); return 0;
                    }
                }
            }
        }
        if (s.id == kTranslate && s.sizeLevel == 3 && s.trFocus && (GetKeyState(VK_CONTROL) & 0x8000) && wp == 'V') {
            std::wstring clip = ReadClipboardText(h);
            for (wchar_t& ch : clip) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
            if (!clip.empty()) {
                s.trInput = clip.substr(0, 300);
                s.trErr.clear();
                InvalidateRect(h, nullptr, FALSE);
            }
        }
        if (s.id == kChecklist && s.sizeLevel == 3 && s.ckInputFocus && (GetKeyState(VK_CONTROL) & 0x8000) && wp == 'V') {
            std::wstring clip = ReadClipboardText(h);
            for (wchar_t& ch : clip) if (ch == L'\r' || ch == L'\n' || ch == L'\t') ch = L' ';
            if (!clip.empty() && s.ckInput.size() < 60) s.ckInput += clip.substr(0, 60 - s.ckInput.size());
            InvalidateRect(h, nullptr, FALSE);
        }
        break;
    case WM_IME_CHAR: {
        const wchar_t c = (wchar_t)wp;
        if (s.id == kTranslate && s.sizeLevel == 3 && s.trFocus && c >= 32) {
            if (s.trInput.size() < 300) { s.trInput.push_back(c); s.trErr.clear(); }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.id == kChecklist && s.sizeLevel == 3 && s.ckInputFocus && c >= 32) {
            if (s.ckInput.size() < 60) s.ckInput.push_back(c);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.id == kAnni && s.sizeLevel == 3 && s.anniFocus == 1 && c >= 32) {
            if (s.anniName.size() < 20) s.anniName.push_back(c);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (s.id == kHabit && s.sizeLevel == 3 && s.habitFocus && c >= 32) {
            if (s.habitInput.size() < 24) s.habitInput.push_back(c);
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    }
    case WM_CHAR: {
        const wchar_t c = (wchar_t)wp;
        if (s.id == kCalculator && s.sizeLevel == 3) {
            if (s.convTool == kToolBasic) {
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
            } else if (s.convTool == kToolSci) {
                const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
                if (!ctrl && c >= 32 && c != 127) {
                    bool appended = false;
                    if (c == L'=') { SciEval(s); }
                    else if (c == L'×' || c == L'*') { SciAppend(s, L"×"); appended = true; }
                    else if (c == L'÷' || c == L'/') { SciAppend(s, L"÷"); appended = true; }
                    else if (c == L'−' || c == L'-') { SciAppend(s, L"−"); appended = true; }
                    else if (c == L'π') { SciAppend(s, L"π"); appended = true; }
                    else if (c == L'√') { SciAppend(s, L"√("); appended = true; }
                    else if ((c >= L'0' && c <= L'9') || c == L'.' || c == L'+' || c == L'(' || c == L')' ||
                             c == L'^' || c == L'!' || c == L'%' || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) {
                        SciAppend(s, std::wstring(1, c));
                        appended = true;
                    }
                    if (appended || c == L'=') InvalidateRect(h, nullptr, FALSE);
                }
            } else if (s.convTool == kToolFunc) {
                if (s.fnFocus == 1) {
                    if (c >= 32 && c != 127 && s.fnExpr.size() < 90) {
                        const bool okc = (c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') ||
                                         c == L'.' || c == L'(' || c == L')' || c == L'+' || c == L'-' || c == L'*' ||
                                         c == L'/' || c == L'^' || c == L'!' || c == L'%' || c == L'π' || c == L'√' ||
                                         c == L'×' || c == L'÷' || c == L'−';
                        if (okc) {
                            s.fnExpr.push_back(c);
                            s.fnErr = false; s.fnResult.clear();
                            InvalidateRect(h, nullptr, FALSE);
                        }
                    }
                } else if (s.fnFocus == 2) {
                    if (c >= 32 && c != 127 && s.fnX.size() < 14) {
                        if ((c >= L'0' && c <= L'9') || c == L'.' || (c == L'-' && s.fnX.empty())) {
                            s.fnX.push_back(c);
                            s.fnErr = false; s.fnResult.clear();
                            InvalidateRect(h, nullptr, FALSE);
                        }
                    }
                }
            } else if (s.convTool == kToolRadix) {
                int d = -1;
                if (c >= L'0' && c <= L'9') d = c - L'0';
                else if (c >= L'a' && c <= L'f') d = c - L'a' + 10;
                else if (c >= L'A' && c <= L'F') d = c - L'A' + 10;
                if (c == 27) { s.convRadixBuf.clear(); InvalidateRect(h, nullptr, FALSE); }
                else if (d >= 0 && d < RadixBaseVal(s.convRadixBase)) {
                    if (s.convRadixBuf == L"0") s.convRadixBuf.clear();
                    if (s.convRadixBuf.size() < 16) {
                        if (c >= L'a' && c <= L'f') s.convRadixBuf.push_back((wchar_t)(c - L'a' + L'A'));
                        else s.convRadixBuf.push_back(c);
                        InvalidateRect(h, nullptr, FALSE);
                    }
                }
            } else if (s.convValueFocus >= 0) {
                if (c == 27) {
                    s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false;
                    InvalidateRect(h, nullptr, FALSE);
                } else if (c == 8) {
                    if (!s.convBuf.empty()) s.convBuf.pop_back();
                    s.convBufFresh = false;
                    ApplyConvInput(s);
                    InvalidateRect(h, nullptr, FALSE);
                } else if (c == '\r') {
                    ApplyConvInput(s);
                    s.convValueFocus = -1; s.convBuf.clear(); s.convBufFresh = false;
                    InvalidateRect(h, nullptr, FALSE);
                } else if ((c >= L'0' && c <= L'9') || c == L'.' || c == L'-') {
                    if (s.convBufFresh) { s.convBuf.clear(); s.convBufFresh = false; }
                    if (c == L'-') {
                        if (s.convBuf.empty()) s.convBuf.push_back(c);
                    } else if (c == L'.') {
                        if (s.convBuf.find(L'.') == std::wstring::npos) s.convBuf.push_back(c);
                    } else if (s.convBuf.size() < 14) {
                        s.convBuf.push_back(c);
                    }
                    ApplyConvInput(s);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
        } else if (s.id == kNote && s.sizeLevel == 3) {
            TodoEnsure(s);
            if (s.todoInputFocus) {
                if (c == '\r') { TodoCommitInput(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.todoInput.empty()) s.todoInput.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.todoInputFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c >= 32 && s.todoInput.size() < 80) { s.todoInput.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            } else if (s.todoSearchFocus) {
                if (c == '\r' || c == 27) { s.todoSearchFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.todoSearch.empty()) s.todoSearch.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (c >= 32 && s.todoSearch.size() < 30) { s.todoSearch.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            }
        } else if (s.id == kTranslate && s.sizeLevel == 3) {
            if (s.trFocus) {
                if (c == '\r') StartTranslate(s);
                else if (c == 27) { s.trFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.trInput.empty()) { s.trInput.pop_back(); InvalidateRect(h, nullptr, FALSE); } }
                else if (c >= 32 && s.trInput.size() < 300) { s.trInput.push_back(c); s.trErr.clear(); InvalidateRect(h, nullptr, FALSE); }
            }
        } else if (s.id == kChecklist && s.sizeLevel == 3) {
            LoadChecklist(s);
            if (s.ckInputFocus) {
                if (c == '\r') { ChecklistAdd(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.ckInputFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.ckInput.empty()) { s.ckInput.pop_back(); InvalidateRect(h, nullptr, FALSE); } }
                else if (c >= 32 && s.ckInput.size() < 60) { s.ckInput.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            }
        } else if (s.id == kCountdown && s.sizeLevel == 3) {
            LoadCountdown(s);
            if (s.cdFocus == 1) {
                if (c == '\r' || c == 27) { s.cdFocus = 0; SaveCountdown(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.cdTitle.empty()) s.cdTitle.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (c >= 32 && s.cdTitle.size() < 16) { s.cdTitle.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            } else if (s.cdFocus == 2) {
                if (c == '\r' || c == 27 || c == 9) {
                    if (c != 27) {
                        int y = s.cdYear, m = s.cdMonth, d = s.cdDay;
                        if (ParseCdDateW(s.cdDateBuf, y, m, d)) { s.cdYear = y; s.cdMonth = m; s.cdDay = d; SaveCountdown(s); }
                    }
                    s.cdFocus = 0;
                    InvalidateRect(h, nullptr, FALSE);
                } else if (c == 8) {
                    if (!s.cdDateBuf.empty()) s.cdDateBuf.pop_back();
                    InvalidateRect(h, nullptr, FALSE);
                } else if (((c >= L'0' && c <= L'9') || c == L'/') && s.cdDateBuf.size() < 10) {
                    s.cdDateBuf.push_back(c);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
        } else if (s.id == kAnni && s.sizeLevel == 3) {
            if (s.anniFocus == 1) {
                if (c == '\r') { s.anniFocus = 2; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.anniFocus = 0; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.anniName.empty()) s.anniName.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (c >= 32 && s.anniName.size() < 20) { s.anniName.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            } else if (s.anniFocus == 2) {
                if (c == '\r') { ExAddAnni(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.anniFocus = 0; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.anniDate.empty()) s.anniDate.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (((c >= L'0' && c <= L'9') || c == L'-' || c == L'/') && s.anniDate.size() < 10) {
                    s.anniDate.push_back(c); InvalidateRect(h, nullptr, FALSE);
                }
            }
        } else if (s.id == kStock && s.sizeLevel == 3) {
            if (c == '\r') { ExAddStock(s); InvalidateRect(h, nullptr, FALSE); }
            else if (c == 27) { s.stockInput.clear(); InvalidateRect(h, nullptr, FALSE); }
            else if (c == 8) { if (!s.stockInput.empty()) s.stockInput.pop_back(); InvalidateRect(h, nullptr, FALSE); }
            else if (((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z')) && s.stockInput.size() < 10) {
                s.stockInput.push_back((wchar_t)towlower(c)); InvalidateRect(h, nullptr, FALSE);
            }
        } else if (s.id == kHabit && s.sizeLevel == 3) {
            if (s.habitFocus) {
                if (c == '\r') { ExAddHabit(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.habitFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.habitInput.empty()) s.habitInput.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if (c >= 32 && s.habitInput.size() < 24) { s.habitInput.push_back(c); InvalidateRect(h, nullptr, FALSE); }
            }
        } else if (s.id == kBook && s.sizeLevel == 3) {
            if (s.bookFocus) {
                if (c == '\r') { ExAddBook(s); InvalidateRect(h, nullptr, FALSE); }
                else if (c == 27) { s.bookFocus = false; InvalidateRect(h, nullptr, FALSE); }
                else if (c == 8) { if (!s.bookAmount.empty()) s.bookAmount.pop_back(); InvalidateRect(h, nullptr, FALSE); }
                else if ((c >= L'0' && c <= L'9') && s.bookAmount.size() < 10) { s.bookAmount.push_back(c); InvalidateRect(h, nullptr, FALSE); }
                else if (c == L'.' && s.bookAmount.find(L'.') == std::wstring::npos && !s.bookAmount.empty() && s.bookAmount.size() < 10) {
                    s.bookAmount.push_back(c); InvalidateRect(h, nullptr, FALSE);
                }
            }
        }
        break;
    }
    case WM_TIMER:
        if (wp == kTimerWatch) {
            if (g_panelHidden) {
                // 全屏面板打开中：保持隐藏，别被看门狗重新显示/抬到面板上面
                if (IsWindowVisible(h)) ShowWindow(h, SW_HIDE);
                if (s.editHost && IsWindow(s.editHost) && IsWindowVisible(s.editHost)) ShowWindow(s.editHost, SW_HIDE);
                break;
            }
            // 看门狗：录屏里能看到小组件偶尔整块消失 ~130ms 再自己回来（被桌面壳/壁纸瞬盖或误隐藏）。
            // 这里 40ms 级自检一次：被隐藏就立即显示，被桌面壳 / 自家壁纸压住就立即重新插回桌面壳正上方。
            if (!IsWindowVisible(h)) {
                ShowWindow(h, SW_SHOWNA);
                InvalidateRect(h, nullptr, FALSE);
            } else if (s.sizeLevel == 3 && OtherDesktopWidgetAbove(h)) {
                // 展开面板必须始终压在其他桌面小组件上面（例如其他组件被点击/重排后）
                RaiseDesktopLayerWindow(h);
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
            if (GetTickCount() - s.wLastTry >= kWeatherRefreshMs) FetchWeather(s);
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
        } else if (s.id == kStatus && wp == kTimerStatus) {
            UpdateSystemStatus(s);
            InvalidateRect(h, nullptr, FALSE);
        } else if (s.id == kNote && wp == kTimerTodo) {
            TodoCheckReminders(s);
            if (s.sizeLevel == 3) InvalidateRect(h, nullptr, FALSE);
        } else if (s.id == kMuyu && wp == kTimerMuyu) {
            s.muyuAnim = max(0.0f, s.muyuAnim - 0.075f);
            if (s.muyuAnim <= 0.001f) KillTimer(h, kTimerMuyu);
            InvalidateRect(h, nullptr, FALSE);
        } else if (s.id == kPomo && wp == kTimerPomo) {
            ExPomoTick(s);
        } else if (s.id == kMusic && wp == kTimerMusic) {
            ExMusicPoll(s);
            if (s.musicPlaying) InvalidateRect(h, nullptr, FALSE);
        } else if (s.id == kMusic && wp == kTimerMusicSpin) {
            if (s.musicSeeking) {
                // 拖动进度条兜底：即使鼠标捕获丢失，也按真实光标位置实时预览，松开后从该位置播放
                POINT cp = {};
                GetCursorPos(&cp);
                ScreenToClient(h, &cp);
                const int ms = ExMusicSeekMsAtX(s, cp.x);
                if (ms != s.musicSeekMs) { s.musicSeekMs = ms; InvalidateRect(h, nullptr, FALSE); }
                if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                    const int target = s.musicSeekMs;
                    s.musicSeeking = false;
                    s.pressKey = -1;
                    if (GetCapture() == h) ReleaseCapture();
                    ExMusicCommitSeek(s, target);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            if (s.musicVolDragging) {
                // 音量滑块拖动兜底：使用真实光标位置实时更新，松开后应用并保存
                POINT cp = {};
                GetCursorPos(&cp);
                ScreenToClient(h, &cp);
                const int v = max(0, min(100, (int)(((float)cp.x - 186.0f) / 156.0f * 100.0f + 0.5f)));
                if (v != s.musicVol) { s.musicVol = v; InvalidateRect(h, nullptr, FALSE); }
                if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) == 0) {
                    s.musicVolDragging = false;
                    s.pressKey = -1;
                    if (GetCapture() == h) ReleaseCapture();
                    ExMusicSetVolume(s, s.musicVol);
                    InvalidateRect(h, nullptr, FALSE);
                }
            }
            if (s.musicPlaying) {
                s.musicSpin += 6.0f;
                if (s.musicSpin >= 360.0f) s.musicSpin -= 360.0f;
                InvalidateRect(h, nullptr, FALSE);
            }
        } else if (s.id == kStock && wp == kTimerStock) {
            if (!s.stockBusy && GetTickCount() - s.stockLastTry >= 14000) {
                s.stockLastTry = GetTickCount();
                ExStartStockFetch(s);
            }
        } else if (s.id == kForex && wp == kTimerForex) {
            if (!s.forexBusy && GetTickCount() - s.forexLastTry >= 1800000) {
                s.forexLastTry = GetTickCount();
                ExStartForexFetch(s);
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
    case WM_MOVING: {
        // 自由摆放：系统拖动过程不做网格吸附，松手也不再强制拉回网格
        if (s.sizeLevel != 3) return TRUE;
        break;
    }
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
        if (msg == kMsgTranslateDone) {
            TrJob* j = (TrJob*)lp;
            if (!j) return 0;
            if (s.id != kTranslate || j->gen != s.trGen) { delete j; return 0; }
            s.trBusy = false;
            if (!j->err.empty()) {
                s.trErr = j->err;
                s.trResult.clear();
            } else {
                s.trErr.clear();
                s.trResult = j->result;
            }
            delete j;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (msg == kMsgWeatherDone) {
            WeatherData* wd = (WeatherData*)lp;
            if (!wd || wd->gen != s.wGen) { delete wd; return 0; }   // 选了别的城市后旧结果作废
            s.wFetching = false;
            KillTimer(h, kTimerSpin);
            const bool hadData = s.wHave || s.wd.ok;
            if (wd && wd->ok) {
                // 后台静默刷新：可见内容没变就直接丢弃结果，不重绘整张卡片（不闪、不跳）
                if (hadData && WeatherSameDisplay(s.wd, *wd)) {
                    delete wd;
                    return 0;
                }
                s.wHave = true;
                s.wd = *wd;
                s.wErr.clear();
            } else if (hadData) {
                // 已经有上一次的数据：这次刷新失败（断网/城市查询失败）就保留旧数据继续显示，
                // 不把整张卡片切成“获取失败”占位版式再跳回来
                s.wHave = true;
                delete wd;
                return 0;
            } else if (wd && !wd->err.empty()) {
                s.wHave = false;
                s.wd = *wd;
                s.wErr = wd->err;
            } else {
                s.wErr = Tr(L"天气获取失败，点击刷新重试", L"Failed to fetch weather. Tap to retry.");
            }
            delete wd;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        if (msg == kMsgQuoteDone) {
            ExHandleQuoteDone(s, lp);
            return 0;
        }
        break;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

} // namespace

void SetFenceSnapProvider(std::function<void(std::vector<FenceSnapRect>&)> fn) {
    g_fenceProvider = std::move(fn);
}

void SyncFenceAttachments() {
    if (!g_gdi) return;
    SyncFenceAttachmentsImpl();
}

void Init(HINSTANCE inst, const std::wstring& cfgDir) {
    g_inst = inst;
    std::wstring dir = cfgDir;
    if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir += L'\\';
    g_cfgDir = dir;
    g_ini = dir + (g_mode ? L"widgets_mac.ini" : L"widgets.ini");
    if (g_mode == 1) {
        // macOS 桌面第一次使用：从 Windows 小组件配置复制一份作为初始布局，之后两边各自保存互不覆盖
        const std::wstring win = dir + L"widgets.ini";
        if (GetFileAttributesW(g_ini.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(win.c_str()) != INVALID_FILE_ATTRIBUTES)
            CopyFileW(win.c_str(), g_ini.c_str(), FALSE);
    }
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

    for (int i = 0; i < kWidgetCount; ++i) {
        g_w[i].id = i;
        g_w[i].sizeLevel = 1;
        g_w[i].open = false;
        int nw = kBaseW, nh = BaseH(i);
        if (HasLevels(i)) LevelDims(i, g_w[i].sizeLevel, nw, nh);
        g_w[i].w = nw;
        g_w[i].h = nh;
        DefaultPos(i, g_w[i].x, g_w[i].y);
    }
    LoadIni();
    g_w[kChecklist].open = false;
    if (!g_navInIni) g_w[kNav].open = true;   // 新增的网址导航小组件：首次出现时默认显示在桌面
    const bool tidyChanged = TidyWidgetBorders();
    LoadCountdown(g_w[kCountdown]);
    for (int i = 0; i < kWidgetCount; ++i) {
        if (g_w[i].open) {
            g_w[i].open = false;
            OpenWidget(g_w[i]);
        }
    }
    if (tidyChanged) SaveIni();
}

// 切换 Windows / macOS 桌面：保存当前桌面小组件配置，销毁当前窗口，再载入另一套配置并重建窗口。
void SetDesktopMode(bool mac)
{
    const int m = mac ? 1 : 0;
    if (m == g_mode) return;
    if (g_ini.empty() || g_cfgDir.empty()) { g_mode = m; return; }   // Init 之前：只记档位
    SaveIni();                        // 当前桌面：记住开关 / 位置 / 尺寸 / 级别 / 天气城市
    for (int i = 0; i < kWidgetCount; ++i)
        if (g_w[i].hwnd || g_w[i].editHost) CloseWidget(g_w[i]);
    // 清空内存状态，避免另一个桌面没有的字段残留（尺寸 / 天气城市 / 待办缓存等）
    for (int i = 0; i < kWidgetCount; ++i) {
        g_w[i] = St();
        g_w[i].id = i;
        g_w[i].sizeLevel = 1;
        g_w[i].open = false;
        int nw = kBaseW, nh = BaseH(i);
        if (HasLevels(i)) { nw = 0; nh = 0; LevelDims(i, 1, nw, nh); }
        g_w[i].w = nw; g_w[i].h = nh;
        DefaultPos(i, g_w[i].x, g_w[i].y);
    }
    g_mode = m;
    g_navInIni = false;
    g_opacity = 100;
    g_ini = g_cfgDir + (g_mode ? L"widgets_mac.ini" : L"widgets.ini");
    if (g_mode == 1) {
        const std::wstring win = g_cfgDir + L"widgets.ini";
        if (GetFileAttributesW(g_ini.c_str()) == INVALID_FILE_ATTRIBUTES &&
            GetFileAttributesW(win.c_str()) != INVALID_FILE_ATTRIBUTES)
            CopyFileW(win.c_str(), g_ini.c_str(), FALSE);
    }
    LoadIni();
    g_w[kChecklist].open = false;
    if (!g_navInIni) g_w[kNav].open = true;
    const bool tidyChanged = TidyWidgetBorders();
    for (int i = 0; i < kWidgetCount; ++i) {
        if (g_w[i].open) {
            g_w[i].open = false;
            OpenWidget(g_w[i]);
        }
    }
    if (tidyChanged) SaveIni();
    EnsureLayer();
}

void Shutdown() {
    for (int i = 0; i < kWidgetCount; ++i) {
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

void OnLanguageChanged() {
    for (int i = 0; i < kWidgetCount; ++i) {
        St& s = g_w[i];
        if (!s.hwnd || !IsWindow(s.hwnd)) continue;
        const wchar_t* title = L"";
        if (s.id == kWeather) title = Tr(L"桌面小组件 · 天气", L"Desktop Widget · Weather");
        else if (s.id == kCalendar) title = Tr(L"桌面小组件 · 日历", L"Desktop Widget · Calendar");
        else if (s.id == kNote) title = Tr(L"桌面小组件 · 待办", L"Desktop Widget · To-Do");
        else if (s.id == kShot) title = Tr(L"桌面小组件 · 截图", L"Desktop Widget · Screenshot");
        else if (s.id == kCountdown) title = Tr(L"桌面小组件 · 倒计时", L"Desktop Widget · Countdown");
        else if (s.id == kNav) title = Tr(L"桌面小组件 · 网址导航", L"Desktop Widget · Quick Links");
        else if (s.id == kTranslate) title = Tr(L"桌面小组件 · AI 翻译", L"Desktop Widget · AI Translate");
        else if (s.id == kChecklist) title = Tr(L"桌面小组件 · 代办清单", L"Desktop Widget · Checklist");
        else if (s.id == kStatus) title = Tr(L"桌面小组件 · 系统状态", L"Desktop Widget · System Status");
        else if (s.id == kAnni) title = Tr(L"桌面小组件 · 纪念日", L"Desktop Widget · Anniversary");
        else if (s.id == kFestival) title = Tr(L"桌面小组件 · 节日", L"Desktop Widget · Festivals");
        else if (s.id == kStock) title = Tr(L"桌面小组件 · 股票", L"Desktop Widget · Stocks");
        else if (s.id == kForex) title = Tr(L"桌面小组件 · 汇率", L"Desktop Widget · Exchange Rate");
        else if (s.id == kHabit) title = Tr(L"桌面小组件 · 习惯养成", L"Desktop Widget · Habits");
        else if (s.id == kMuyu) title = Tr(L"桌面小组件 · 赛博木鱼", L"Desktop Widget · Cyber Muyu");
        else if (s.id == kBook) title = Tr(L"桌面小组件 · 记账", L"Desktop Widget · Expenses");
        else if (s.id == kPomo) title = Tr(L"桌面小组件 · 番茄时钟", L"Desktop Widget · Pomodoro");
        else if (s.id == kMusic) title = Tr(L"桌面小组件 · 音乐播放", L"Desktop Widget · Music Player");
        else title = Tr(L"桌面小组件 · 换算器", L"Desktop Widget · Converter");
        SetWindowTextW(s.hwnd, title);
        InvalidateRect(s.hwnd, nullptr, FALSE);
    }
}

void EnsureLayer() {
    if (g_panelHidden) return;   // 全屏面板打开中：别把小组件又推回面板上面
    // 桌面刷新 / Explorer 重建 / 点击激活后，把打开着的小组件拉回「桌面壳之上、普通窗口之下」
    for (int i = 0; i < kWidgetCount; ++i)
        if (g_w[i].open && g_w[i].hwnd && IsWindowVisible(g_w[i].hwnd)) PlaceDesktopLayerWindow(g_w[i].hwnd);
}

int Opacity() { return g_opacity; }

void SetOpacity(int percent) {
    percent = max(0, min(100, percent));
    const bool changed = (percent != g_opacity);
    g_opacity = percent;   // 100 = 完全不透明，0 = 完全透明
    if (changed) SaveIni();
    // 即使数值未变也强制重绘一次，避免外部状态/旧配置导致“显示已不透明但仍透明”
    auto repaint = [](St& s) {
        if (s.open && s.hwnd && IsWindow(s.hwnd)) {
            InvalidateRect(s.hwnd, nullptr, FALSE);
            UpdateWindow(s.hwnd);
        }
    };
    for (int i = 0; i < kWidgetCount; ++i) repaint(g_w[i]);
    for (St* n : g_notes) if (n) repaint(*n);
}

void SetPanelHidden(bool hidden) {
    if (g_panelHidden == hidden) return;
    g_panelHidden = hidden;
    auto apply = [&](St& s) {
        if (!s.open || !s.hwnd || !IsWindow(s.hwnd)) return;
        if (hidden) {
            if (s.editHost && IsWindow(s.editHost)) ShowWindow(s.editHost, SW_HIDE);
            ShowWindow(s.hwnd, SW_HIDE);
        } else {
            ShowWindow(s.hwnd, SW_SHOWNA);
            PlaceDesktopLayerWindow(s.hwnd);
            if (s.id == kNote) SyncNoteEdit(s);
            InvalidateRect(s.hwnd, nullptr, FALSE);
        }
    };
    for (int i = 0; i < kWidgetCount; ++i) apply(g_w[i]);
    for (St* n : g_notes) if (n) apply(*n);
}

bool IsEnabled(int id) {
    if (id < 0 || id >= kWidgetCount) return false;
    return g_w[id].open;
}

int GetLevel(int id) {
    if (id < 0 || id >= kWidgetCount || !HasLevels(id)) return -1;
    int lv = g_w[id].sizeLevel;
    if (lv == 3) lv = 2;          // 展开面板：面板里按「大」高亮
    return max(0, min(lv, 2));
}

void SetLevel(int id, int level) {
    if (id < 0 || id >= kWidgetCount || !HasLevels(id)) return;
    level = max(0, min(level, 2));
    St& s = g_w[id];
    if (s.open && s.hwnd) {
        GotoLevel(s, level);      // 立即改尺寸/位置（展开中会先收回展开态）
    } else {
        s.sizeLevel = level;      // 关闭状态：记住选择，下次开启直接按这个尺寸打开
        int nw = 0, nh = 0;
        LevelDims(id, level, nw, nh);
        s.w = nw;
        s.h = nh;
    }
    SaveIni();
}

void SetEnabled(int id, bool on) {
    if (id < 0 || id >= kWidgetCount) return;
    if (id == kChecklist) return;   // 代办清单与「待办」重复，已取消该小组件
    if (id == kNote) {
        if (on) {
            if (!g_gdi) return;
            LoadTodoData(g_w[kNote]);
            OpenWidget(g_w[kNote]);
        } else {
            SaveTodoData(g_w[kNote]);
            CloseWidget(g_w[kNote]);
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
    // 原「新建便签」入口：改为打开「待办」并直接展开到添加待办输入框
    LoadTodoData(g_w[kNote]);
    if (!g_w[kNote].open) SetEnabled(kNote, true);
    g_w[kNote].todoInputFocus = true;
    g_w[kNote].todoSearchFocus = false;
    GotoLevel(g_w[kNote], 3);
    if (g_w[kNote].hwnd) InvalidateRect(g_w[kNote].hwnd, nullptr, FALSE);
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