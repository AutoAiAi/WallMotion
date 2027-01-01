// components.cpp —— 内置小组件工具：屏幕录像 / 软件卸载 / 驱动安装
#include "components.h"
#include "vault.h"
#include "casting.h"
#include <commctrl.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlguid.h>
#include <tlhelp32.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <gdiplus.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <vector>

namespace components {
namespace {

std::wstring SelfExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return buf;
}

bool LaunchSelf(const std::wstring& args) {
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return false;
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok != FALSE;
}

// ================================================================ 公共辅助
std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n' || s[a] == L'"')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n' || s[b - 1] == L'"')) --b;
    return s.substr(a, b - a);
}

std::wstring LowerStr(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}

bool ContainsI(const std::wstring& hay, const std::wstring& needleLower) {
    if (needleLower.empty()) return true;
    return LowerStr(hay).find(needleLower) != std::wstring::npos;
}

bool PathExists(const std::wstring& p) {
    return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

std::wstring FileBaseName(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? p : p.substr(pos + 1);
}

HFONT g_uiFont = nullptr, g_uiBold = nullptr, g_uiTitle = nullptr, g_uiSmall = nullptr, g_uiBig = nullptr;
HFONT g_uiH1 = nullptr, g_uiH2 = nullptr, g_uiBody = nullptr, g_uiH0 = nullptr, g_uiH0N = nullptr;
HBRUSH g_whiteBrush = nullptr;
bool g_standaloneTool = false;   // 独立工具进程（--tool-xxx）：关闭窗口即退出该进程

void EnsureUiFonts() {
    if (g_uiFont) return;
    HDC dc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    auto mk = [&](int pt, int weight) {
        return CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    g_uiFont = mk(9, FW_NORMAL);
    g_uiBold = mk(10, FW_SEMIBOLD);
    g_uiTitle = mk(15, FW_BOLD);
    g_uiSmall = mk(8, FW_NORMAL);
    g_uiBig = mk(22, FW_BOLD);
    g_uiH1 = mk(13, FW_BOLD);
    g_uiH2 = mk(16, FW_BOLD);
    g_uiBody = mk(10, FW_NORMAL);
    g_uiH0 = mk(19, FW_BOLD);
    g_uiH0N = mk(19, FW_NORMAL);
    g_whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
}

void SetFont(HWND h, HFONT f) {
    if (h && f) SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE);
}

// ---- 通用现代控件绘制（自绘按钮 / 圆角卡片 / 渐变背景）
COLORREF BlendColor(COLORREF a, COLORREF b, int i, int n) {
    if (n <= 1) return a;
    return RGB(GetRValue(a) + (GetRValue(b) - GetRValue(a)) * i / (n - 1),
               GetGValue(a) + (GetGValue(b) - GetGValue(a)) * i / (n - 1),
               GetBValue(a) + (GetBValue(b) - GetBValue(a)) * i / (n - 1));
}

void FillRectGradient(HDC dc, const RECT& r, COLORREF top, COLORREF bottom, bool horizontal = false) {
    const int len = horizontal ? std::max(1, (int)(r.right - r.left)) : std::max(1, (int)(r.bottom - r.top));
    const int bands = std::min(64, std::max(8, len));
    for (int i = 0; i < bands; ++i) {
        const COLORREF c = BlendColor(top, bottom, i, bands);
        RECT b = r;
        if (horizontal) {
            b.left = r.left + (int)(r.right - r.left) * i / bands;
            b.right = r.left + (int)(r.right - r.left) * (i + 1) / bands + 1;
        } else {
            b.top = r.top + (int)(r.bottom - r.top) * i / bands;
            b.bottom = r.top + (int)(r.bottom - r.top) * (i + 1) / bands + 1;
        }
        HBRUSH br = CreateSolidBrush(c);
        FillRect(dc, &b, br);
        DeleteObject(br);
    }
}

// ---- GDI+ 抗锯齿绘制基础：GDI 的 Ellipse / RoundRect / 斜线不做抗锯齿，圆角和斜线全是锯齿毛边，
// 工具界面的圆角、圆形图标与线性图标统一改用 GDI+（SmoothingModeAntiAlias）绘制，文字仍走 GDI + ClearType。
bool DGpReady() {
    static int st = -1;
    if (st < 0) {
        Gdiplus::GdiplusStartupInput si;
        ULONG_PTR tok = 0;
        st = (Gdiplus::GdiplusStartup(&tok, &si, nullptr) == Gdiplus::Ok) ? 1 : 0;
    }
    return st == 1;
}

Gdiplus::Color GpColor(COLORREF c) {
    return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

void GpRoundRect(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (w <= 0 || h <= 0) return;
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    if (r < 0.01f) { p.AddRectangle(Gdiplus::RectF(x, y, w, h)); return; }
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180.0f, 90.0f);
    p.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    p.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    p.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}

// GDI+ 折线/多边形（抗锯齿 + 圆头圆角）
void GpPolyline(HDC dc, const Gdiplus::PointF* pts, int n, COLORREF c, float width, bool closed = false) {
    if (!DGpReady() || n < 2) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(c), width);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    if (closed) g.DrawPolygon(&pen, pts, n);
    else g.DrawLines(&pen, pts, n);
}

void FillRoundSolid(HDC dc, const RECT& r, int rad, COLORREF fill) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    if (DGpReady()) {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, (float)r.left, (float)r.top, (float)w, (float)h, (float)rad);
        Gdiplus::SolidBrush b(GpColor(fill));
        g.FillPath(&b, &p);
        return;
    }
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, fill);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

void StrokeRound(HDC dc, const RECT& r, int rad, COLORREF c, int width = 1) {
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    if (DGpReady()) {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        const float lw = (float)width;
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, (float)r.left + lw * 0.5f, (float)r.top + lw * 0.5f, (float)w - lw, (float)h - lw,
                    std::max(0.0f, (float)rad - lw * 0.5f));
        Gdiplus::Pen pen(GpColor(c), lw);
        g.DrawPath(&pen, &p);
        return;
    }
    HPEN pen = CreatePen(PS_SOLID, width, c);
    HPEN op = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen);
}

// 自绘现代圆角按钮：disabled 置灰、pressed 深色；返回 TRUE 表示已处理
BOOL DrawModernButton(const DRAWITEMSTRUCT* di, int style) {
    if (!di) return FALSE;
    // style: 0 普通描边按钮，1 主按钮（蓝），2 危险强调按钮，3 头图上的浅色按钮
    const bool disabled = (di->itemState & ODS_DISABLED) != 0;
    const bool pressed = (di->itemState & ODS_SELECTED) != 0;
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    FillRect(dc, &r, g_whiteBrush ? g_whiteBrush : (HBRUSH)GetStockObject(WHITE_BRUSH));
    RECT b = { r.left + 1, r.top + 1, r.right - 1, r.bottom - 1 };
    COLORREF fill, edge, text;
    if (style == 1) {
        fill = disabled ? RGB(170, 194, 240) : (pressed ? RGB(24, 78, 205) : RGB(37, 108, 235));
        edge = fill; text = RGB(255, 255, 255);
    } else if (style == 2) {
        fill = disabled ? RGB(232, 210, 208) : (pressed ? RGB(246, 222, 220) : RGB(255, 244, 243));
        edge = disabled ? RGB(232, 210, 208) : RGB(244, 190, 184);
        text = disabled ? RGB(170, 160, 160) : RGB(208, 68, 56);
    } else if (style == 3) {
        fill = disabled ? RGB(235, 242, 250) : (pressed ? RGB(218, 231, 247) : RGB(240, 247, 255));
        edge = RGB(255, 255, 255); text = disabled ? RGB(160, 172, 190) : RGB(24, 70, 150);
    } else {
        fill = disabled ? RGB(245, 247, 250) : (pressed ? RGB(230, 237, 248) : RGB(248, 250, 253));
        edge = disabled ? RGB(230, 234, 240) : RGB(210, 220, 235);
        text = disabled ? RGB(160, 168, 180) : RGB(45, 58, 79);
    }
    FillRoundSolid(dc, b, std::min(10, (int)(b.bottom - b.top) / 2), fill);
    StrokeRound(dc, b, std::min(10, (int)(b.bottom - b.top) / 2), edge);
    wchar_t buf[128] = {};
    GetWindowTextW(di->hwndItem, buf, 128);
    HFONT f = g_uiBold ? g_uiBold : g_uiFont;
    HGDIOBJ of = SelectObject(dc, f);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, text);
    DrawTextW(dc, buf, -1, &b, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, of);
    return TRUE;
}

// 给视觉/排版留出卡片内边距的通用双缓冲画布
struct MemPaint {
    HDC dc = nullptr;
    HDC out = nullptr;
    HBITMAP bmp = nullptr;
    HBITMAP oldBmp = nullptr;
    int w = 0, h = 0;
    void Begin(HWND hwnd, PAINTSTRUCT& ps) {
        out = BeginPaint(hwnd, &ps);
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        w = std::max(1, (int)rc.right);
        h = std::max(1, (int)rc.bottom);
        dc = CreateCompatibleDC(out);
        bmp = CreateCompatibleBitmap(out, w, h);
        oldBmp = (HBITMAP)SelectObject(dc, bmp);
    }
    void End() {
        if (dc && out) BitBlt(out, 0, 0, w, h, dc, 0, 0, SRCCOPY);
        if (dc) {
            if (oldBmp) SelectObject(dc, oldBmp);
            if (bmp) DeleteObject(bmp);
            DeleteDC(dc);
        }
        dc = nullptr; out = nullptr; bmp = nullptr; oldBmp = nullptr;
    }
};

void CenterOnWorkArea(HWND h, int w, int hgt) {
    RECT wa = { 0, 0, 1280, 800 };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int x = wa.left + ((wa.right - wa.left) - w) / 2;
    const int y = wa.top + ((wa.bottom - wa.top) - hgt) / 2;
    SetWindowPos(h, nullptr, x, y, w, hgt, SWP_NOZORDER | SWP_NOACTIVATE);
}

bool LaunchElevated(HWND owner, const std::wstring& file, const std::wstring& params) {
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = file.c_str();
    sei.lpParameters = params.empty() ? nullptr : params.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) return true;
    const DWORD err = GetLastError();
    if (err != ERROR_CANCELLED)
        MessageBoxW(owner, L"启动失败：系统未能请求管理员权限，请确认当前账户可以提升权限后重试。",
                    L"3A动态桌面", MB_OK | MB_ICONWARNING);
    return false;
}

bool WriteAnsiBat(const std::wstring& batPath, const std::wstring& text) {
    int len = WideCharToMultiByte(CP_ACP, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return false;
    std::string s((size_t)len, '\0');
    WideCharToMultiByte(CP_ACP, 0, text.c_str(), (int)text.size(), &s[0], len, nullptr, nullptr);
    FILE* f = _wfopen(batPath.c_str(), L"wb");
    if (!f) return false;
    fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    return true;
}

std::wstring TempFilePath(const wchar_t* name) {
    wchar_t tmp[MAX_PATH * 2] = {};
    GetTempPathW(MAX_PATH * 2, tmp);
    return std::wstring(tmp) + name;
}

// Windows 命令行参数加引号（处理参数内引号与结尾反斜杠）
std::wstring WinQuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring o = L"\"";
    for (size_t i = 0; i < a.size(); ++i) {
        size_t bs = 0;
        while (i < a.size() && a[i] == L'\\') { ++bs; ++i; }
        if (i == a.size()) { o.append(bs * 2, L'\\'); break; }
        if (a[i] == L'"') { o.append(bs * 2 + 1, L'\\'); o += L'"'; }
        else { o.append(bs, L'\\'); o += a[i]; }
    }
    o += L"\"";
    return o;
}

// 以管理员身份隐藏运行控制台程序（PowerShell / cmd / pnputil）：
// 不直接用 runas 启动控制台程序（那样会先弹出黑色控制台窗口），而是 runas 启动自身（GUI 子系统，无控制台），
// 由自身的 --elev-run 分支用 CREATE_NO_WINDOW 创建子进程，并把退出码写入 exitFile。
bool RunElevatedHidden(const std::wstring& exe, const std::wstring& params, const std::wstring& exitFile) {
    DeleteFileW(exitFile.c_str());
    const std::wstring self = SelfExePath();
    std::wstring args = L"--elev-run " + WinQuoteArg(exitFile) + L" " + WinQuoteArg(exe);
    if (!params.empty()) args += L" " + params;
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.hwnd = nullptr;
    sei.lpVerb = L"runas";
    sei.lpFile = self.c_str();
    sei.lpParameters = args.c_str();
    sei.nShow = SW_HIDE;
    return ShellExecuteExW(&sei) != FALSE;
}

// ================================================================ 软件卸载（3A 卸载工具）
// 界面参考 HiBit Uninstaller，卸载与关联残留清理流程参考 Bulk Crap Uninstaller（BCU）：
//   顶部工具栏：刷新 / 卸载 / 发送到桌面 / 打开安装目录 / 复制卸载命令 / 导出清单 + 搜索框
//   左侧分类：桌面软件 / 商店应用 / 系统组件 / 残留项 / 全部软件（附说明）
//   右侧表格：勾选 | 软件名称 | 大小 | 版本 | 发行商 | 安装日期 | 类型（可排序、可滚动）
//   底部：安装位置 / 卸载命令 + 共 N 个程序 · 当前显示 M
// 卸载流程：启动自带卸载程序 → 等待卸载器及其临时子进程真正结束 → 扫描关联残留
//   （安装目录、AppData/ProgramData/Program Files、注册表 Software/Classes、
//    开机启动项 Run/RunOnce、系统服务、桌面与开始菜单快捷方式、失效卸载登记）
//   → 自动清理（注册表项删除前自动备份到 uninstall_backups）。
struct UApp {
    std::wstring name, publisher, version, date, sizeText, iconPath;
    std::wstring uninstall, quietUninstall, installLoc;
    std::wstring regSub;          // 相对 regRoot 的完整路径
    HKEY regRoot = nullptr;
    DWORD sizeKb = 0;
    int bits = 64;                // 32 / 64 位
    int cat = 0;                  // 0 桌面软件 1 商店应用 2 系统组件 3 残留项
    bool isMsi = false;
    bool isAppx = false;
    bool checked = false;
    std::wstring appxFull;        // 商店应用 PackageFullName
    HICON hIcon = nullptr;
};

// 后文（驱动工具区）定义的公共脚本辅助，先声明供卸载工具后台扫描使用
bool WriteUtf8Bom(const std::wstring& path, const std::wstring& text);
std::wstring PsEscape(const std::wstring& s);
std::vector<std::wstring> SplitStr(const std::wstring& s, wchar_t sep);
std::wstring WholeFile(const std::wstring& path);
DWORD DRunHidden(const std::wstring& cmdLine, DWORD timeoutMs);
std::wstring DPowerShellExe();

const wchar_t* kUClass = L"WmUninstallerWnd";
HWND g_uHwnd = nullptr;
HWND g_uSearch = nullptr;
std::vector<UApp> g_uApps;
std::vector<UApp> g_uAppxTmp;
bool g_uAppxLoading = false;
std::vector<int> g_uView;         // 当前分类 + 搜索 + 排序后的 g_uApps 下标
int g_uCat = 0;                   // 0 桌面软件 1 商店应用 2 系统组件 3 残留项 4 全部软件
std::wstring g_uQuery;
bool g_uPlaceholder = true;
int g_uSortCol = 0;
bool g_uSortAsc = true;
int g_uSel = -1;
int g_uScroll = 0;
int g_uScrollMax = 0;
int g_uHoverId = 0, g_uHoverParam = 0;
POINT g_uMouse = { -1, -1 };
bool g_uMouseOn = false;
bool g_uDraggingThumb = false;
int g_uDragStartY = 0, g_uDragStartScroll = 0;
std::wstring g_uToast;
ULONGLONG g_uToastUntil = 0;
ULONGLONG g_uRefreshAt = 0;
std::wstring g_uAppxUnResult;     // 后台 Remove-AppxPackage 结果（空 = 成功）
std::wstring g_uForcePath;        // 右键「强制卸载」传入的文件路径（启动参数）
std::wstring g_uMonitorPath;      // 右键「安装监视」传入的安装包路径（启动参数）
volatile LONG g_uScanBusy = 0;    // 后台注册表/图标扫描进行中
volatile LONG g_uScanAgain = 0;   // 扫描期间又收到刷新请求：扫完再扫一次
volatile LONG g_uBusyTask = 0;    // 后台耗时任务（清理/强制卸载等）进行中
std::wstring g_uBusyText;         // 后台任务进行时显示的提示

struct URegion { RECT r; int id, param; };
std::vector<URegion> g_uHot;

enum { UID_NAV = 100, UID_BTN, UID_SORT, UID_ROW, UID_CHK };
enum { UBTN_REFRESH = 0, UBTN_UNINSTALL, UBTN_CLEAN, UBTN_TOOLS, UBTN_DESKTOP, UBTN_OPENLOC, UBTN_COPYCMD, UBTN_EXPORT };

static COLORREF kUAccent    = RGB(84, 98, 228);
static COLORREF kUAccentBg  = RGB(237, 239, 255);
static const COLORREF kUText      = RGB(36, 42, 54);
static const COLORREF kUText2     = RGB(108, 118, 136);
static const COLORREF kUText3     = RGB(140, 148, 164);
static const COLORREF kUCardEdge  = RGB(232, 235, 243);
static const COLORREF kULine      = RGB(241, 243, 247);
static const COLORREF kUBg        = RGB(246, 247, 251);
static const COLORREF kUVal       = RGB(112, 120, 136);

bool RegQueryStr(HKEY h, const wchar_t* name, std::wstring& out) {
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(h, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || size == 0) return false;
    if (type != REG_SZ && type != REG_EXPAND_SZ) return false;
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, 0);
    if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf.data(), &size) != ERROR_SUCCESS) return false;
    out = buf.data();
    return true;
}

bool RegQueryDword(HKEY h, const wchar_t* name, DWORD& out) {
    DWORD type = 0, size = sizeof(DWORD), val = 0;
    if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)&val, &size) != ERROR_SUCCESS || type != REG_DWORD) return false;
    out = val;
    return true;
}

std::wstring FormatSizeKb(DWORD kb) {
    if (kb == 0) return L"—";
    wchar_t b[48] = {};
    if (kb >= 1024 * 1024) swprintf_s(b, L"%.2f GB", (double)kb / (1024.0 * 1024.0));
    else if (kb >= 1024) swprintf_s(b, L"%.1f MB", (double)kb / 1024.0);
    else swprintf_s(b, L"%lu KB", (unsigned long)kb);
    return b;
}

std::wstring FormatInstDate(const std::wstring& raw) {
    if (raw.size() == 8 && raw.find_first_not_of(L"0123456789") == std::wstring::npos)
        return raw.substr(0, 4) + L"-" + raw.substr(4, 2) + L"-" + raw.substr(6, 2);
    return raw.empty() ? L"—" : raw;
}

void UFill(HDC dc, int l, int t, int r, int b, COLORREF c) {
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c);
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

int UTxtW(HDC dc, const std::wstring& s, HFONT f) {
    HGDIOBJ of = SelectObject(dc, f ? f : g_uiFont);
    SIZE sz = {};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    if (of) SelectObject(dc, of);
    return sz.cx;
}

void UTxt(HDC dc, int x, int y, int w, int h, const std::wstring& s, HFONT f, COLORREF col,
          UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    if (w <= 0) return;
    RECT rc = { x, y, x + w, y + h };
    HGDIOBJ of = SelectObject(dc, f ? f : g_uiFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, s.c_str(), (int)s.size(), &rc, fmt);
    if (of) SelectObject(dc, of);
}

bool UHot(int l, int t, int r, int b, int id, int param) {
    URegion hh;
    hh.r = { l, t, r, b };
    hh.id = id;
    hh.param = param;
    g_uHot.push_back(hh);
    return g_uMouseOn && PtInRect(&hh.r, g_uMouse);
}

void UToast(const std::wstring& s) {
    g_uToast = s;
    g_uToastUntil = GetTickCount64() + 4500;
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 卸载工具后台任务（避免清理/扫描卡死界面）
struct UAsyncTask {
    HWND hwnd = nullptr;
    std::function<void()> work;
    std::function<void()> uiDone;
};

DWORD WINAPI UAsyncTaskThread(LPVOID param) {
    auto* t = (UAsyncTask*)param;
    t->work();
    if (t->hwnd && IsWindow(t->hwnd) && PostMessageW(t->hwnd, WM_APP + 31, 0, (LPARAM)t)) return 0;
    // 窗口已关闭：结果无处展示，释放任务；进程退出时线程随之结束
    delete t;
    InterlockedExchange(&g_uBusyTask, 0);
    return 0;
}

bool URunBusyTask(const std::wstring& text, std::function<void()> work, std::function<void()> uiDone) {
    if (InterlockedCompareExchange(&g_uBusyTask, 1, 0)) {
        UToast(L"正在处理上一个操作，请稍候…");
        return false;
    }
    g_uBusyText = text;
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
    auto* t = new UAsyncTask();
    t->hwnd = g_uHwnd;
    t->work = std::move(work);
    t->uiDone = std::move(uiDone);
    HANDLE th = CreateThread(nullptr, 0, UAsyncTaskThread, t, 0, nullptr);
    if (th) { CloseHandle(th); return true; }
    delete t;
    g_uBusyText.clear();
    InterlockedExchange(&g_uBusyTask, 0);
    return false;
}

// ---------------------------------------------------------------- 图标 / 命令解析辅助
std::wstring UStripCommaPath(const std::wstring& raw, int& idx) {
    std::wstring p = Trim(raw);
    if (p.empty()) return L"";
    const size_t comma = p.find_last_of(L',');
    if (comma != std::wstring::npos) {
        const std::wstring tail = Trim(p.substr(comma + 1));
        const bool num = !tail.empty() && (tail[0] == L'-' || (tail[0] >= L'0' && tail[0] <= L'9'));
        if (num) {
            idx = (int)wcstol(tail.c_str(), nullptr, 10);
            p = Trim(p.substr(0, comma));
        }
    }
    if (!p.empty() && p.front() == L'"') p.erase(p.begin());
    if (!p.empty() && p.back() == L'"') p.pop_back();
    return p;
}

// 只去首尾空白（保留命令行里的引号）
std::wstring UTrimSpace(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

std::wstring UExpandEnv(const std::wstring& s) {
    if (s.find(L'%') == std::wstring::npos) return s;
    wchar_t buf[4096] = {};
    const DWORD n = ExpandEnvironmentStringsW(s.c_str(), buf, 4096);
    if (n == 0 || n > 4096) return s;
    return std::wstring(buf);
}

bool UIsFile(const std::wstring& p) {
    if (p.empty()) return false;
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring USysDir(bool wow64) {
    wchar_t w[MAX_PATH] = {};
    GetWindowsDirectoryW(w, MAX_PATH);
    return std::wstring(w) + (wow64 ? L"\\SysWOW64" : L"\\System32");
}

// 解析注册表登记的卸载命令行，兼容各种真实写法：
//   "C:\Program Files\App\unins000.exe" /SILENT      带引号 + 参数
//   C:\Program Files (x86)\360\360zip\UnInstaller.exe  路径含空格但没加引号（本机 360/火绒/网易云/迅雷/WPS 都是这样）
//   %ProgramFiles%\App\unins.exe                      环境变量
//   MsiExec.exe /I{GUID} / RunDll32 x.dll,Entry / cmd /c ...   纯命令名 → 到系统目录解析成完整路径
// bits=32 时优先用 SysWOW64 下的系统工具（32 位卸载 DLL 需要 32 位 rundll32）。
void UParseUninstallCmd(const std::wstring& raw, int bits, std::wstring& exe, std::wstring& args) {
    exe.clear();
    args.clear();
    std::wstring c = UTrimSpace(UExpandEnv(raw));
    if (c.empty()) return;
    if (c[0] == L'"') {
        const size_t e = c.find(L'"', 1);
        if (e == std::wstring::npos) exe = UTrimSpace(c.substr(1));
        else { exe = UTrimSpace(c.substr(1, e - 1)); args = UTrimSpace(c.substr(e + 1)); }
    } else {
        // 从后往前找「磁盘上存在的最长前缀」当 exe（处理没加引号、路径里带空格的登记）
        bool matched = false;
        for (size_t i = c.size(); i-- > 0; ) {
            if (c[i] != L' ') continue;
            const std::wstring cand = UTrimSpace(c.substr(0, i));
            if (cand.empty()) continue;
            if (UIsFile(cand)) { exe = cand; args = UTrimSpace(c.substr(i + 1)); matched = true; break; }
        }
        if (!matched) {
            if (UIsFile(c)) {
                exe = c;
            } else {
                const size_t sp = c.find(L' ');
                exe = (sp == std::wstring::npos) ? c : UTrimSpace(c.substr(0, sp));
                args = (sp == std::wstring::npos) ? L"" : UTrimSpace(c.substr(sp + 1));
            }
        }
    }
    if (exe.size() >= 2 && exe.front() == L'"' && exe.back() == L'"') exe = exe.substr(1, exe.size() - 2);
    if (exe.empty()) return;
    // 纯命令名（没有路径分隔符）：到系统目录里解析
    if (exe.find_first_of(L"\\/:") == std::wstring::npos) {
        const std::wstring wd = USysDir(false);
        const std::wstring wdParent = wd.substr(0, wd.size() - (wcslen(L"\\System32")));
        const std::wstring kw = LowerStr(exe);
        if (kw.find(L"msiexec") != std::wstring::npos) {
            exe = USysDir(false) + L"\\msiexec.exe";
        } else {
            const std::wstring cands[2] = { exe, exe + L".exe" };
            bool hit = false;
            auto probe = [&](const std::wstring& dir) {
                for (const auto& nm : cands) {
                    const std::wstring full = dir + L"\\" + nm;
                    if (UIsFile(full)) { exe = full; hit = true; return; }
                }
            };
            if (bits == 32) probe(wdParent + L"\\SysWOW64");
            if (!hit) probe(USysDir(false));
            if (!hit) probe(wdParent);
        }
    }
    const std::wstring base = LowerStr(FileBaseName(exe));
    if (base.find(L"msiexec") != std::wstring::npos) {
        exe = USysDir(false) + L"\\msiexec.exe";
        // msiexec /I{GUID} 是修复/修改入口，卸载要改成 /X{GUID}
        std::wstring a = UTrimSpace(args);
        if (a.empty()) {
            args = L"/X";
        } else {
            size_t p = 0;
            while (p < a.size() && a[p] == L' ') ++p;
            if (p + 1 < a.size() && (a[p] == L'/' || a[p] == L'-') && (a[p + 1] == L'i' || a[p + 1] == L'I'))
                a.replace(p, 2, L"/X");
            args = a;
        }
    } else if (base.size() > 4 && base.substr(base.size() - 4) == L".msi") {
        args = L"/X " + WinQuoteArg(exe);
        exe = USysDir(false) + L"\\msiexec.exe";
    } else if (base.size() > 4 && (base.substr(base.size() - 4) == L".bat" || base.substr(base.size() - 4) == L".cmd")) {
        // 批处理卸载器：runas 对 .bat 不生效，交给 cmd.exe
        std::wstring inner = WinQuoteArg(exe);
        if (!args.empty()) inner += L" " + args;
        exe = USysDir(false) + L"\\cmd.exe";
        args = L"/c \"" + inner + L"\"";
    }
}

std::wstring UCmdExe(const std::wstring& cmd, int bits = 64) {
    std::wstring exe, args;
    UParseUninstallCmd(cmd, bits, exe, args);
    return exe;
}

HICON UExtractIcon(const std::wstring& rawIcon) {
    if (rawIcon.empty()) return nullptr;
    int idx = 0;
    std::wstring p = UStripCommaPath(rawIcon, idx);
    if (p.empty()) return nullptr;
    wchar_t ex[MAX_PATH * 2] = {};
    if (ExpandEnvironmentStringsW(p.c_str(), ex, MAX_PATH * 2) > 0) p = ex;
    if (!PathExists(p)) return nullptr;
    HICON ic = nullptr;
    if (ExtractIconExW(p.c_str(), idx, &ic, nullptr, 1) > 0 && ic) return ic;
    if (idx != 0 && ExtractIconExW(p.c_str(), 0, &ic, nullptr, 1) > 0 && ic) return ic;
    SHFILEINFOW sfi = {};
    if (SHGetFileInfoW(p.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_LARGEICON) && sfi.hIcon) return sfi.hIcon;
    return nullptr;
}

std::wstring UCleanPublisher(std::wstring p) {
    p = Trim(p);
    if (p.empty()) return p;
    const std::wstring low = LowerStr(p);
    auto takeVal = [&](const wchar_t* key) -> std::wstring {
        const size_t k = low.find(key);
        if (k != 0) return L"";
        std::wstring v = Trim(p.substr(wcslen(key)));
        const size_t c = v.find(L',');
        if (c != std::wstring::npos) v = Trim(v.substr(0, c));
        return v;
    };
    std::wstring v = takeVal(L"cn=");
    if (v.empty()) v = takeVal(L"o=");
    if (v.empty()) v = takeVal(L"ou=");
    return v.empty() ? p : v;
}

std::wstring UTypeText(const UApp& a) {
    if (a.isAppx) return L"商店";
    if (a.isMsi) return L"MSI";
    return a.bits == 32 ? L"32 位" : L"64 位";
}

// ---------------------------------------------------------------- 注册表扫描（分类登记）
void ScanUninstallKey(HKEY root, const wchar_t* base, REGSAM view, std::vector<UApp>& outApps) {
    HKEY hBase = nullptr;
    if (RegOpenKeyExW(root, base, 0, KEY_READ | view, &hBase) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t sub[512] = {};
        DWORD len = 512;
        const LSTATUS r = RegEnumKeyExW(hBase, idx, sub, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        const std::wstring full = std::wstring(base) + L"\\" + sub;
        HKEY h = nullptr;
        if (RegOpenKeyExW(root, full.c_str(), 0, KEY_READ | view, &h) != ERROR_SUCCESS) continue;
        UApp a;
        RegQueryStr(h, L"DisplayName", a.name);
        a.name = Trim(a.name);
        if (a.name.empty()) { RegCloseKey(h); continue; }
        DWORD sysComp = 0, winInst = 0;
        std::wstring parent, relType;
        RegQueryDword(h, L"SystemComponent", sysComp);
        RegQueryDword(h, L"WindowsInstaller", winInst);
        RegQueryStr(h, L"ParentKeyName", parent);
        RegQueryStr(h, L"ReleaseType", relType);
        RegQueryStr(h, L"UninstallString", a.uninstall);
        RegQueryStr(h, L"QuietUninstallString", a.quietUninstall);
        RegQueryStr(h, L"Publisher", a.publisher);
        RegQueryStr(h, L"DisplayVersion", a.version);
        RegQueryStr(h, L"InstallDate", a.date);
        RegQueryStr(h, L"InstallLocation", a.installLoc);
        RegQueryStr(h, L"DisplayIcon", a.iconPath);
        DWORD kb = 0;
        if (RegQueryDword(h, L"EstimatedSize", kb)) a.sizeKb = kb;
        a.date = FormatInstDate(Trim(a.date));
        a.publisher = Trim(a.publisher);
        a.version = Trim(a.version);
        a.installLoc = Trim(a.installLoc);
        a.uninstall = UTrimSpace(a.uninstall);
        a.quietUninstall = UTrimSpace(a.quietUninstall);
        a.iconPath = Trim(a.iconPath);
        a.regRoot = root;
        a.regSub = full;
        a.bits = (full.find(L"WOW6432Node") != std::wstring::npos) ? 32 : 64;
        const std::wstring rel = LowerStr(relType);
        const std::wstring nm = LowerStr(a.name);
        const bool isSys = sysComp == 1 || !Trim(parent).empty() ||
                           rel.find(L"update") != std::wstring::npos || rel.find(L"hotfix") != std::wstring::npos ||
                           rel.find(L"security") != std::wstring::npos ||
                           nm.rfind(L"update for ", 0) == 0 || nm.rfind(L"security update for ", 0) == 0 ||
                           nm.rfind(L"hotfix for ", 0) == 0;
        a.isMsi = winInst == 1 || LowerStr(a.uninstall).find(L"msiexec") != std::wstring::npos;
        bool dup = false;
        for (const auto& e : outApps) {
            if (lstrcmpiW(e.name.c_str(), a.name.c_str()) == 0 &&
                lstrcmpiW(e.version.c_str(), a.version.c_str()) == 0) { dup = true; break; }
        }
        if (!dup) {
            const bool hasCmd = !a.uninstall.empty() || !a.quietUninstall.empty();
            const bool hasLoc = !a.installLoc.empty() && PathExists(a.installLoc);
            bool cmdOk = false;
            if (hasCmd) {
                const std::wstring exe = UCmdExe(a.uninstall.empty() ? a.quietUninstall : a.uninstall, a.bits);
                cmdOk = a.isMsi || (!exe.empty() && PathExists(exe));
            }
            // 分类：系统组件 → 残留项（没有卸载命令或卸载程序已不存在、也没有安装目录）→ 桌面软件
            if (isSys) a.cat = 2;
            else if ((!hasCmd && !hasLoc) || (hasCmd && !a.isMsi && !cmdOk && !hasLoc)) a.cat = 3;
            else a.cat = 0;
            a.sizeText = FormatSizeKb(a.sizeKb);
            a.hIcon = UExtractIcon(a.iconPath);
            outApps.push_back(a);
        }
        RegCloseKey(h);
    }
    RegCloseKey(hBase);
}

// ---------------------------------------------------------------- 商店应用（Appx）后台扫描
std::wstring UMakeAppxScript(const std::wstring& outPath) {
    std::wstring s;
    s += L"$ErrorActionPreference='SilentlyContinue'\r\n";
    s += L"$out='" + PsEscape(outPath) + L"'\r\n";
    s += L"$lines = New-Object System.Collections.ArrayList\r\n";
    s += L"Get-AppxPackage | ForEach-Object {\r\n";
    s += L"  $n = [string]$_.Name; $f = [string]$_.PackageFullName; $v = [string]$_.Version; $p = [string]$_.Publisher; $l = [string]$_.InstallLocation\r\n";
    s += L"  $p = ($p -replace '[\\r\\n\\|]',' '); $l = ($l -replace '[\\r\\n\\|]',' ')\r\n";
    s += L"  [void]$lines.Add('APPX|' + $n + '|' + $f + '|' + $v + '|' + $p + '|' + $l)\r\n";
    s += L"}\r\n";
    s += L"[void]$lines.Add('END')\r\n";
    s += L"$lines | Out-File -FilePath $out -Encoding utf8\r\n";
    return s;
}

struct UAppxJob { HWND hwnd; std::wstring script, out; };

DWORD WINAPI UAppxThread(LPVOID param) {
    auto* j = (UAppxJob*)param;
    const std::wstring ps = DPowerShellExe();
    DeleteFileW(j->out.c_str());
    DRunHidden(L"\"" + ps + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + j->script + L"\"", 60000);
    std::vector<UApp> list;
    const std::wstring txt = WholeFile(j->out);
    size_t st = 0;
    while (st < txt.size()) {
        size_t nl = txt.find(L'\n', st);
        std::wstring ln = (nl == std::wstring::npos) ? txt.substr(st) : txt.substr(st, nl - st);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        st = (nl == std::wstring::npos) ? txt.size() : nl + 1;
        if (ln.empty()) continue;
        const auto f = SplitStr(ln, L'|');
        if (f.size() < 6 || f[0] != L"APPX") continue;
        UApp a;
        a.name = Trim(f[1]);
        a.appxFull = Trim(f[2]);
        a.version = Trim(f[3]);
        a.publisher = UCleanPublisher(f[4]);
        a.installLoc = Trim(f[5]);
        if (a.name.empty() || a.appxFull.empty()) continue;
        a.cat = 1;
        a.isAppx = true;
        a.bits = 64;
        a.sizeText = L"—";
        a.date = L"—";
        list.push_back(a);
    }
    g_uAppxTmp.swap(list);
    if (j->hwnd) PostMessageW(j->hwnd, WM_APP + 21, 0, 0);
    delete j;
    return 0;
}

void UDestroyIcons() {
    for (auto& a : g_uApps) {
        if (a.hIcon) { DestroyIcon(a.hIcon); a.hIcon = nullptr; }
    }
}

void UApplyAppx() {
    for (auto it = g_uApps.begin(); it != g_uApps.end(); ) {
        if (it->isAppx) {
            if (it->hIcon) DestroyIcon(it->hIcon);
            it = g_uApps.erase(it);
        } else ++it;
    }
    for (auto& a : g_uAppxTmp) g_uApps.push_back(a);
    g_uAppxTmp.clear();
    if (g_uSel >= (int)g_uApps.size()) g_uSel = -1;
}

// ---------------------------------------------------------------- 过滤 / 排序 / 统计
int UCmpApp(const UApp& A, const UApp& B, int col) {
    switch (col) {
    case 0: return lstrcmpiW(A.name.c_str(), B.name.c_str());
    case 1: return (A.sizeKb < B.sizeKb) ? -1 : (A.sizeKb > B.sizeKb ? 1 : 0);
    case 2: return lstrcmpiW(A.version.c_str(), B.version.c_str());
    case 3: return lstrcmpiW(A.publisher.c_str(), B.publisher.c_str());
    case 4: return lstrcmpiW(A.date.c_str(), B.date.c_str());
    default: {
        const int ta = A.isAppx ? 2 : (A.isMsi ? 1 : 0);
        const int tb = B.isAppx ? 2 : (B.isMsi ? 1 : 0);
        if (ta != tb) return ta - tb;
        return A.bits - B.bits;
    }
    }
}

bool UIsSharedComponent(const std::wstring& name) {
    const std::wstring low = LowerStr(name);
    static const wchar_t* kw[] = {
        L"vc++", L"visual c++", L"redistributable", L".net", L"dotnet", L"directx", L"webview2",
        L"java", L"jre", L"jdk", L"flash", L"runtime", L"运行库", L"xna", L"physx", L"vulkan",
        L"openal", L"common runtime"
    };
    for (const wchar_t* k : kw) if (low.find(k) != std::wstring::npos) return true;
    return false;
}

void URebuildView(bool keepScroll = false) {
    g_uView.clear();
    const std::wstring q = LowerStr(Trim(g_uQuery));
    for (int i = 0; i < (int)g_uApps.size(); ++i) {
        const UApp& a = g_uApps[i];
        if (g_uCat == 4) {
            if (a.cat > 2) continue;
        } else if (g_uCat == 5) {
            if (!UIsSharedComponent(a.name)) continue;
        } else if (a.cat != g_uCat) continue;
        if (!q.empty() && !ContainsI(a.name, q) && !ContainsI(a.publisher, q) && !ContainsI(a.version, q)) continue;
        g_uView.push_back(i);
    }
    const int col = g_uSortCol;
    const bool asc = g_uSortAsc;
    std::stable_sort(g_uView.begin(), g_uView.end(), [col, asc](int ia, int ib) {
        const int r = UCmpApp(g_uApps[ia], g_uApps[ib], col);
        return asc ? (r < 0) : (r > 0);
    });
    if (!keepScroll) g_uScroll = 0;
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

int UCatCount(int c) {
    int n = 0;
    for (const auto& a : g_uApps) {
        if (c == 4) { if (a.cat <= 2) ++n; }
        else if (c == 5) { if (UIsSharedComponent(a.name)) ++n; }
        else if (a.cat == c) ++n;
    }
    return n;
}

// ---------------------------------------------------------------- 扫描入口
void UninstallerScan();
struct UScanOut { std::vector<UApp> apps; };

void UApplyRegistryScan(UScanOut* out);

DWORD WINAPI UScanRegThread(LPVOID param) {
    HWND hwnd = (HWND)param;
    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    auto* out = new UScanOut();
    // 注册表读取 + 图标提取都可能在慢盘 / 断开的网络图标上阻塞几秒，必须离开界面线程
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, out->apps);
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, out->apps);
    ScanUninstallKey(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, out->apps);
    if (SUCCEEDED(co)) CoUninitialize();
    if (hwnd && IsWindow(hwnd) && PostMessageW(hwnd, WM_APP + 30, 0, (LPARAM)out)) return 0;
    for (auto& a : out->apps) if (a.hIcon) DestroyIcon(a.hIcon);
    delete out;
    InterlockedExchange(&g_uScanBusy, 0);
    return 0;
}

void UApplyRegistryScan(UScanOut* out) {
    HWND hwnd = g_uHwnd;
    // 记下原来选中的软件，扫描完成后尽量恢复选中/勾选状态
    HKEY selRoot = nullptr;
    std::wstring selSub, selAppx;
    if (g_uSel >= 0 && g_uSel < (int)g_uApps.size()) {
        const UApp& s = g_uApps[(size_t)g_uSel];
        if (s.isAppx) selAppx = s.appxFull;
        else { selRoot = s.regRoot; selSub = s.regSub; }
    }
    std::vector<UApp> merged;
    merged.reserve(out->apps.size() + 8);
    for (auto& a : out->apps) {
        for (const auto& old : g_uApps) {
            if (old.isAppx) continue;
            if (old.regRoot == a.regRoot && old.regSub == a.regSub) { a.checked = old.checked; break; }
        }
        merged.push_back(std::move(a));
    }
    out->apps.clear();
    // 保留现有商店应用项（它们的 hIcon 归本列表所有，不能销毁）
    for (auto it = g_uApps.begin(); it != g_uApps.end(); ) {
        if (it->isAppx) {
            merged.push_back(std::move(*it));
            it = g_uApps.erase(it);
        } else {
            if (it->hIcon) { DestroyIcon(it->hIcon); it->hIcon = nullptr; }
            ++it;
        }
    }
    g_uApps.swap(merged);
    g_uSel = -1;
    for (int i = 0; i < (int)g_uApps.size(); ++i) {
        const UApp& a = g_uApps[(size_t)i];
        if ((!selSub.empty() && !a.isAppx && a.regRoot == selRoot && a.regSub == selSub) ||
            (!selAppx.empty() && a.isAppx && a.appxFull == selAppx)) { g_uSel = i; break; }
    }
    delete out;
    URebuildView(true);
    InterlockedExchange(&g_uScanBusy, 0);
    if (InterlockedExchange(&g_uScanAgain, 0)) {
        UninstallerScan();
        return;
    }
    if (hwnd) {
        if (!g_uForcePath.empty() || !g_uMonitorPath.empty()) PostMessageW(hwnd, WM_APP + 25, 0, 0);
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

void UninstallerScan() {
    // 注册表 / 图标 / 大小信息全部后台扫描，界面只做绘制，刷新时不再卡死
    if (InterlockedCompareExchange(&g_uScanBusy, 0, 0)) {
        InterlockedExchange(&g_uScanAgain, 1);
        if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
        return;
    }
    InterlockedExchange(&g_uScanBusy, 1);
    HANDLE th = CreateThread(nullptr, 0, UScanRegThread, (LPVOID)g_uHwnd, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        // 线程创建失败时退回同步扫描，保证列表至少能用
        auto* out = new UScanOut();
        ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, out->apps);
        ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, out->apps);
        ScanUninstallKey(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, out->apps);
        UApplyRegistryScan(out);
    }
    // 商店应用（Appx）由 PowerShell 隐藏采集，避免阻塞界面（同一时间只跑一批）
    if (!g_uAppxLoading) {
        const std::wstring script = TempFilePath(L"wm_uninst_appx.ps1");
        const std::wstring out = TempFilePath(L"wm_uninst_appx.txt");
        if (WriteUtf8Bom(script, UMakeAppxScript(out))) {
            auto* j = new UAppxJob();
            j->hwnd = g_uHwnd;
            j->script = script;
            j->out = out;
            HANDLE ath = CreateThread(nullptr, 0, UAppxThread, j, 0, nullptr);
            if (ath) CloseHandle(ath);
            else delete j;
            g_uAppxLoading = true;
        }
    }
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 卸载 / 清理
enum { U_RUN_OK = 0, U_RUN_CANCELLED = 1, U_RUN_FAILED = 2 };

std::wstring UErrCodeText(DWORD e) {
    switch (e) {
    case 2: case 3: return L"找不到卸载程序";
    case 5: return L"拒绝访问";
    case 740: return L"需要管理员权限";
    case 1155: return L"没有关联的打开方式";
    case 193: case 216: return L"不是有效的程序";
    default: break;
    }
    wchar_t b[64] = {};
    swprintf_s(b, L"错误码 %lu", (unsigned long)e);
    return b;
}

int RunUninstallCommand(HWND owner, const std::wstring& rawCmd, int bits, DWORD* errOut, HANDLE* procOut = nullptr) {
    if (errOut) *errOut = 0;
    if (procOut) *procOut = nullptr;
    std::wstring exe, args;
    UParseUninstallCmd(rawCmd, bits, exe, args);
    if (exe.empty()) { if (errOut) *errOut = 2; return U_RUN_FAILED; }
    std::wstring dir;
    const size_t sl = exe.find_last_of(L"\\/");
    if (sl != std::wstring::npos) dir = exe.substr(0, sl);
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) {
        if (procOut) *procOut = sei.hProcess;
        else if (sei.hProcess) CloseHandle(sei.hProcess);
        return U_RUN_OK;
    }
    const DWORD e1 = GetLastError();
    if (e1 == ERROR_CANCELLED) return U_RUN_CANCELLED;
    // 个别老卸载器不支持 runas 动词：退回普通方式再试一次
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.hProcess = nullptr;
    sei.lpVerb = L"open";
    if (ShellExecuteExW(&sei)) {
        if (procOut) *procOut = sei.hProcess;
        else if (sei.hProcess) CloseHandle(sei.hProcess);
        return U_RUN_OK;
    }
    const DWORD e2 = GetLastError();
    if (errOut) *errOut = e2 ? e2 : e1;
    return U_RUN_FAILED;
}

struct UAppxUnJob { HWND hwnd; std::wstring script, out; };

DWORD WINAPI UAppxUninstallThread(LPVOID param) {
    auto* j = (UAppxUnJob*)param;
    DeleteFileW(j->out.c_str());
    const std::wstring ps = DPowerShellExe();
    DRunHidden(L"\"" + ps + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + j->script + L"\"", 180000);
    std::wstring res = Trim(WholeFile(j->out));
    const size_t nl = res.find_first_of(L"\r\n");
    if (nl != std::wstring::npos) res = res.substr(0, nl);
    if (res.size() > 200) res = res.substr(0, 200) + L"…";
    if (res == L"OK") res.clear();
    else if (res.empty()) res = L"系统没能执行移除命令（可能被策略或权限拦截）";
    g_uAppxUnResult = res;
    if (j->hwnd) PostMessageW(j->hwnd, WM_APP + 22, 0, 0);
    delete j;
    return 0;
}

void UStartAppxUninstall(const std::vector<std::wstring>& fulls) {
    if (fulls.empty()) return;
    const std::wstring out = TempFilePath(L"wm_uninst_appx_remove.txt");
    DeleteFileW(out.c_str());
    std::wstring s;
    s += L"$ErrorActionPreference='Stop'\r\n";
    s += L"$out='" + PsEscape(out) + L"'\r\n";
    s += L"$errs = New-Object System.Collections.ArrayList\r\n";
    for (const auto& f : fulls) {
        // Remove-AppxPackage 的 -Package 参数要传 PackageFullName
        s += L"try { Remove-AppxPackage -Package '" + PsEscape(f) + L"' -ErrorAction Stop } catch { [void]$errs.Add($_.Exception.Message) }\r\n";
    }
    s += L"if ($errs.Count -eq 0) { 'OK' | Out-File -LiteralPath $out -Encoding utf8 } else { ($errs | Select-Object -Unique) | Out-File -LiteralPath $out -Encoding utf8 }\r\n";
    const std::wstring script = TempFilePath(L"wm_uninst_appx_remove.ps1");
    if (!WriteUtf8Bom(script, s)) return;
    g_uAppxUnResult.clear();
    auto* j = new UAppxUnJob();
    j->hwnd = g_uHwnd;
    j->script = script;
    j->out = out;
    HANDLE th = CreateThread(nullptr, 0, UAppxUninstallThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else delete j;
}

// ================================================================ 卸载残留 / 垃圾清理引擎
// 支持：卸载完成后扫描并列出示意用户勾选清理的「剩余项」、手动「垃圾清理」、强制卸载、注册表残留清理。
struct UCleanTarget {
    std::wstring name, publisher, installLoc, regSub, uninstall, quietUninstall, appxFull, iconPath;
    HKEY regRoot = nullptr;
    int bits = 64;
    int cat = 0;
    bool isAppx = false;
    bool isMsi = false;
};

struct UJunkItem {
    std::wstring path;      // 显示路径（注册表项带「注册表」前缀）
    std::wstring key;       // 去重 key
    HKEY root = nullptr;
    std::wstring sub;       // 注册表相对路径
    std::wstring regValue;  // 非空：只删除该键下的这一个值（如开机启动项）
    bool reg = false;
    bool dir = false;
    ULONGLONG bytes = 0;
};

struct UCleanResult {
    int removed = 0, failed = 0;
    ULONGLONG freed = 0;
    std::vector<std::wstring> names;
};

std::vector<UCleanTarget> g_uPendingAppxClean;

UCleanTarget UMakeCleanTarget(const UApp& a) {
    UCleanTarget t;
    t.name = a.name; t.publisher = a.publisher; t.installLoc = a.installLoc;
    t.regSub = a.regSub; t.regRoot = a.regRoot; t.bits = a.bits; t.cat = a.cat;
    t.isAppx = a.isAppx; t.appxFull = a.appxFull; t.isMsi = a.isMsi;
    t.uninstall = a.uninstall; t.quietUninstall = a.quietUninstall;
    t.iconPath = a.iconPath;
    return t;
}

std::wstring UEnvExpand(const std::wstring& s) {
    if (s.empty()) return s;
    wchar_t buf[MAX_PATH * 2] = {};
    if (ExpandEnvironmentStringsW(s.c_str(), buf, MAX_PATH * 2) > 0) return buf;
    return s;
}

std::wstring UNormKey(const std::wstring& s) {
    const std::wstring low = LowerStr(s);
    std::wstring out;
    for (wchar_t c : low) {
        if (iswalnum((wint_t)c) || (unsigned)c >= 0x4E00) out.push_back(c);
    }
    return out;
}

void USplitKeyTokens(const std::wstring& s, std::vector<std::wstring>& out) {
    const std::wstring low = LowerStr(s);
    std::wstring cur;
    auto flush = [&]() {
        if (cur.empty()) return;
        const size_t minLen = (cur[0] >= 0x80) ? 2 : 3;
        if (cur.size() >= minLen) out.push_back(cur);
        cur.clear();
    };
    for (wchar_t c : low) {
        if (iswalnum((wint_t)c) || (unsigned)c >= 0x4E00) cur.push_back(c);
        else flush();
    }
    flush();
}

bool UGenericToken(const std::wstring& t) {
    static const wchar_t* kw[] = {
        L"microsoft", L"windows", L"win", L"win32", L"win64", L"inc", L"llc", L"ltd", L"corp",
        L"corporation", L"company", L"co", L"limited", L"technology", L"technologies", L"software",
        L"studio", L"studios", L"the", L"and", L"for", L"app", L"apps", L"application", L"desktop",
        L"update", L"updater", L"setup", L"installer", L"uninstall", L"uninstaller", L"version",
        L"x64", L"x86", L"64", L"32", L"bit", L"free", L"pro", L"premium", L"plus", L"client",
        L"helper", L"service", L"runtime", L"common", L"system", L"program", L"files", L"file",
        L"data", L"local", L"roaming", L"programdata", L"temp", L"cache", L"user", L"users",
        L"default", L"public", L"all", L"new", L"old", L"packages", L"classes", L"policies"
    };
    for (const wchar_t* k : kw) if (t == k) return true;
    return false;
}

bool UPathNoiseToken(const std::wstring& n, const std::wstring& userNorm) {
    if (n.empty() || UGenericToken(n)) return true;
    if (!userNorm.empty() && n == userNorm) return true;
    static const wchar_t* kw[] = {
        L"programfiles", L"programfilesx86", L"programw6432", L"commonfiles", L"wow6432node",
        L"users", L"appdata", L"locallow", L"packages", L"windowsapps", L"microsoft", L"windows",
        L"programs", L"x86", L"x64", L"program", L"files", L"application", L"applications",
        L"bin", L"uninstall", L"icon", L"icons", L"temp", L"cache", L"system", L"startup",
        L"start", L"menu", L"desktop", L"documents", L"downloads", L"pictures", L"music", L"videos"
    };
    for (const wchar_t* k : kw) if (n == k) return true;
    return false;
}

bool UKeyHit(const std::wstring& norm, const std::vector<std::wstring>& keys) {
    if (norm.empty()) return false;
    for (const auto& k : keys) if (!k.empty() && norm == k) return true;
    return false;
}

struct UCleanKeys {
    std::wstring full;
    std::vector<std::wstring> strong;   // 可用于「整个目录/键属于该应用」的强标识（显示名、登记键名、安装路径末级目录）
    std::vector<std::wstring> appKeys;  // 包含拆词，可用于厂商目录下的子目录匹配
    std::vector<std::wstring> pubKeys;  // 发行商拆词
};

void UAddStrongKey(UCleanKeys& k, const std::wstring& raw) {
    const std::wstring norm = UNormKey(raw);
    if (norm.empty() || UGenericToken(norm)) return;
    const size_t minLen = (norm[0] >= 0x80) ? 2 : 3;
    if (norm.size() < minLen) return;
    if (UKeyHit(norm, k.pubKeys)) return;   // 发行商目录不当作可整目录删除的应用标识
    if (!UKeyHit(norm, k.strong)) k.strong.push_back(norm);
    if (!UKeyHit(norm, k.appKeys)) k.appKeys.push_back(norm);
}

// 从卸载程序 / 安装目录 / 图标路径推导应用目录名：只取路径末尾第一个有意义的目录（最多再往前看一级），
// 避免把发行商目录（如 Adobe、Google）当作可整目录删除的强标识。
void UAddStrongFromPath(UCleanKeys& k, const std::wstring& rawPath, bool isFile) {
    std::wstring p = UEnvExpand(Trim(rawPath));
    if (p.empty()) return;
    if (p.front() == L'"') p.erase(p.begin());
    while (!p.empty() && p.back() == L'"') p.pop_back();
    if (p.empty()) return;
    std::vector<std::wstring> parts;
    size_t st = 0;
    while (st < p.size()) {
        size_t sl = p.find_first_of(L"\\/", st);
        if (sl == std::wstring::npos) {
            parts.push_back(p.substr(st));
            break;
        }
        if (sl > st) parts.push_back(p.substr(st, sl - st));
        st = sl + 1;
    }
    if (!parts.empty() && parts[0].size() == 2 && parts[0][1] == L':') parts.erase(parts.begin());
    if (isFile && !parts.empty()) parts.pop_back();
    if (parts.empty()) return;
    const std::wstring userNorm = UNormKey(FileBaseName(UEnvExpand(L"%USERPROFILE%")));
    int taken = 0;
    for (int i = (int)parts.size() - 1; i >= 0 && taken < 1; --i) {
        const std::wstring norm = UNormKey(parts[(size_t)i]);
        if (UPathNoiseToken(norm, userNorm)) continue;
        const size_t minLen = (norm[0] >= 0x80) ? 2 : 3;
        if (norm.size() < minLen) continue;
        UAddStrongKey(k, parts[(size_t)i]);
        ++taken;
    }
}

UCleanKeys UMakeCleanKeys(const UCleanTarget& t) {
    UCleanKeys k;
    k.full = UNormKey(t.name);
    if (!k.full.empty() && !UGenericToken(k.full)) {
        k.strong.push_back(k.full);
        k.appKeys.push_back(k.full);
    }
    std::vector<std::wstring> ptoks;
    USplitKeyTokens(t.publisher, ptoks);
    for (const auto& tok : ptoks) {
        if (UGenericToken(tok)) continue;
        if (std::find(k.pubKeys.begin(), k.pubKeys.end(), tok) == k.pubKeys.end()) k.pubKeys.push_back(tok);
    }
    // 显示名常是中文（如「豆包」），但程序目录/注册表键名可能是英文（Doubao）：
    // 从卸载登记键名、卸载程序与图标路径推导强匹配标识。
    {
        std::wstring leaf = FileBaseName(t.regSub);
        const std::wstring low = LowerStr(leaf);
        if (low.size() > 4 && low.compare(low.size() - 4, 4, L"_is1") == 0) leaf = leaf.substr(0, leaf.size() - 4);
        if (!leaf.empty() && leaf.find(L'{') == std::wstring::npos && leaf.find(L'}') == std::wstring::npos &&
            leaf.size() <= 64) {
            UAddStrongKey(k, leaf);
        }
    }
    for (const auto& cmd : { t.uninstall, t.quietUninstall }) {
        if (cmd.empty()) continue;
        std::wstring exe, args;
        UParseUninstallCmd(cmd, t.bits, exe, args);
        if (!exe.empty()) UAddStrongFromPath(k, exe, true);
    }
    if (!t.installLoc.empty()) UAddStrongFromPath(k, UEnvExpand(t.installLoc), false);
    if (!t.iconPath.empty()) {
        int idx = 0;
        std::wstring ip = UStripCommaPath(t.iconPath, idx);
        if (!ip.empty()) UAddStrongFromPath(k, UEnvExpand(ip), true);
    }
    std::vector<std::wstring> toks;
    USplitKeyTokens(t.name, toks);
    for (const auto& tok : toks) {
        if (UGenericToken(tok)) continue;
        if (std::find(k.appKeys.begin(), k.appKeys.end(), tok) == k.appKeys.end()) k.appKeys.push_back(tok);
    }
    return k;
}

struct UDirEnt { std::wstring name, path; bool dir = false; };

std::vector<UDirEnt> UListDir(const std::wstring& dir) {
    std::vector<UDirEnt> out;
    if (dir.empty()) return out;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        UDirEnt e;
        e.name = fd.cFileName;
        e.path = dir + L"\\" + e.name;
        e.dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        out.push_back(e);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

ULONGLONG UDirSizeRec(const std::wstring& path, int depth, int& budget) {
    if (depth > 24 || budget <= 0) return 0;
    ULONGLONG total = 0;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (--budget <= 0) break;
        const std::wstring child = path + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
            total += UDirSizeRec(child, depth + 1, budget);
        } else {
            total += ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return total;
}

ULONGLONG UDirSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return 0;
    if (!(fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    int budget = 30000;
    return UDirSizeRec(path, 0, budget);
}

bool USafeToDelete(const std::wstring& rawPath) {
    if (rawPath.size() < 4) return false;
    std::wstring p = rawPath;
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    if (p.size() <= 3) return false;
    std::wstring low = LowerStr(p);
    if (low.find(L"\\\\?\\") == 0) low = low.substr(4);
    wchar_t wd[MAX_PATH] = {};
    if (GetWindowsDirectoryW(wd, MAX_PATH) > 0) {
        std::wstring win = LowerStr(wd);
        while (win.size() > 3 && win.back() == L'\\') win.pop_back();
        if (low == win || low.rfind(win + L"\\", 0) == 0) return false;
    }
    static const wchar_t* envs[] = {
        L"ProgramFiles", L"ProgramFiles(x86)", L"ProgramW6432", L"ProgramData",
        L"APPDATA", L"LOCALAPPDATA", L"USERPROFILE", L"SystemRoot", L"SystemDrive"
    };
    for (const wchar_t* e : envs) {
        wchar_t val[MAX_PATH * 2] = {};
        if (GetEnvironmentVariableW(e, val, MAX_PATH * 2) == 0) continue;
        std::wstring v = LowerStr(val);
        while (v.size() > 3 && (v.back() == L'\\' || v.back() == L'/')) v.pop_back();
        if (!v.empty() && low == v) return false;
    }
    return true;
}

bool URemoveDirRecursive(const std::wstring& path, int depth = 0) {
    if (depth > 32) return false;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if (attr & FILE_ATTRIBUTE_REPARSE_POINT) {
        return RemoveDirectoryW(path.c_str()) || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
    }
    SetFileAttributesW(path.c_str(), attr & ~(FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            const std::wstring child = path + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                URemoveDirRecursive(child, depth + 1);
            } else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryW(path.c_str()) || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

bool UDeleteJunkItem(const UJunkItem& it) {
    if (it.reg) {
        if (!it.root || it.sub.empty()) return false;
        if (!it.regValue.empty()) {
            HKEY h = nullptr;
            if (RegOpenKeyExW(it.root, it.sub.c_str(), 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) {
                // 已不存在视为删除成功
                HKEY chk = nullptr;
                if (RegOpenKeyExW(it.root, it.sub.c_str(), 0, KEY_QUERY_VALUE, &chk) != ERROR_SUCCESS) return true;
                const LONG q = RegQueryValueExW(chk, it.regValue.c_str(), nullptr, nullptr, nullptr, nullptr);
                RegCloseKey(chk);
                return q == ERROR_FILE_NOT_FOUND;
            }
            const LONG r = RegDeleteValueW(h, it.regValue.c_str());
            RegCloseKey(h);
            if (r == ERROR_SUCCESS) return true;
            HKEY chk = nullptr;
            if (RegOpenKeyExW(it.root, it.sub.c_str(), 0, KEY_QUERY_VALUE, &chk) != ERROR_SUCCESS) return true;
            const LONG q = RegQueryValueExW(chk, it.regValue.c_str(), nullptr, nullptr, nullptr, nullptr);
            RegCloseKey(chk);
            return q == ERROR_FILE_NOT_FOUND;
        }
        const LONG r = RegDeleteTreeW(it.root, it.sub.c_str());
        if (r == ERROR_SUCCESS) return true;
        HKEY h = nullptr;
        const bool gone = RegOpenKeyExW(it.root, it.sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS;
        if (h) RegCloseKey(h);
        return gone;
    }
    if (it.path.empty()) return false;
    const DWORD attr = GetFileAttributesW(it.path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if (!USafeToDelete(it.path)) return false;
    if (attr & FILE_ATTRIBUTE_DIRECTORY) return URemoveDirRecursive(it.path);
    SetFileAttributesW(it.path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return DeleteFileW(it.path.c_str()) || GetFileAttributesW(it.path.c_str()) == INVALID_FILE_ATTRIBUTES;
}

void UAddJunkDir(std::vector<UJunkItem>& out, std::set<std::wstring>& seen, const std::wstring& path) {
    if (path.empty() || !USafeToDelete(path)) return;
    const DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return;
    const std::wstring key = LowerStr(path);
    if (!seen.insert(key).second) return;
    UJunkItem it;
    it.path = path;
    it.key = key;
    it.dir = true;
    it.bytes = UDirSize(path);
    out.push_back(it);
}

void UAddJunkFile(std::vector<UJunkItem>& out, std::set<std::wstring>& seen, const std::wstring& path) {
    if (path.empty() || !USafeToDelete(path)) return;
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return;
    if (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return;
    const std::wstring key = LowerStr(path);
    if (!seen.insert(key).second) return;
    UJunkItem it;
    it.path = path;
    it.key = key;
    it.bytes = ((ULONGLONG)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
    out.push_back(it);
}

void UScanRegKeyAdd(std::vector<UJunkItem>& out, std::set<std::wstring>& seen, HKEY root, const std::wstring& sub) {
    if (!root || sub.empty()) return;
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    RegCloseKey(h);
    const std::wstring key = LowerStr((root == HKEY_LOCAL_MACHINE ? L"hklm|" : L"hkcu|") + sub);
    if (!seen.insert(key).second) return;
    UJunkItem it;
    it.reg = true;
    it.root = root;
    it.sub = sub;
    it.key = key;
    it.path = std::wstring(L"注册表 ") + (root == HKEY_LOCAL_MACHINE ? L"HKLM\\" : L"HKCU\\") + sub;
    out.push_back(it);
}

// 单个注册表值（例如 Run / RunOnce 开机启动项）：只删除该值，不破坏整个键。
void UScanRegValueAdd(std::vector<UJunkItem>& out, std::set<std::wstring>& seen,
                      HKEY root, const std::wstring& sub, const std::wstring& valueName) {
    if (!root || sub.empty() || valueName.empty()) return;
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    const LONG q = RegQueryValueExW(h, valueName.c_str(), nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(h);
    if (q != ERROR_SUCCESS) return;
    const std::wstring key = LowerStr((root == HKEY_LOCAL_MACHINE ? L"hklm|" : L"hkcu|") + sub + L"|val:" + valueName);
    if (!seen.insert(key).second) return;
    UJunkItem it;
    it.reg = true;
    it.root = root;
    it.sub = sub;
    it.regValue = valueName;
    it.key = key;
    it.path = std::wstring(L"注册表 ") + (root == HKEY_LOCAL_MACHINE ? L"HKLM\\" : L"HKCU\\") + sub + L" → " + valueName;
    out.push_back(it);
}

bool UAppStillInstalled(const UCleanTarget& t);

// 推导安装目录 / 卸载器所在目录，用于关联注册表值、服务与等待卸载进程结束。
std::wstring UInstallDirHint(const UCleanTarget& t) {
    auto normDir = [](const std::wstring& raw) -> std::wstring {
        std::wstring p = UEnvExpand(Trim(raw));
        while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
        if (p.size() >= 2 && p.front() == L'"') p.erase(p.begin());
        if (p.size() >= 2 && p.back() == L'"') p.pop_back();
        return p;
    };
    if (!t.installLoc.empty()) {
        const std::wstring d = normDir(t.installLoc);
        if (d.size() > 3) return d;
    }
    const std::wstring cmds[2] = { t.uninstall, t.quietUninstall };
    for (const auto& cmd : cmds) {
        if (cmd.empty()) continue;
        std::wstring exe, args;
        UParseUninstallCmd(cmd, t.bits, exe, args);
        if (exe.empty()) continue;
        const size_t sl = exe.find_last_of(L"\\/");
        if (sl != std::wstring::npos && sl > 2) return exe.substr(0, sl);
    }
    if (!t.iconPath.empty()) {
        int idx = 0;
        std::wstring ip = UStripCommaPath(t.iconPath, idx);
        if (!ip.empty()) {
            ip = normDir(ip);
            const size_t sl = ip.find_last_of(L"\\/");
            if (sl != std::wstring::npos && sl > 2) return ip.substr(0, sl);
        }
    }
    return L"";
}

std::wstring URegReadStr(HKEY h, const wchar_t* name) {
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(h, name, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || size == 0) return L"";
    if (type != REG_SZ && type != REG_EXPAND_SZ) return L"";
    std::vector<wchar_t> buf(size / sizeof(wchar_t) + 2, 0);
    if (RegQueryValueExW(h, name, nullptr, &type, (BYTE*)buf.data(), &size) != ERROR_SUCCESS) return L"";
    return UEnvExpand(Trim(buf.data()));
}

// 判断是否还有与该软件安装目录 / 卸载程序相关的进程在运行（含 NSIS / Inno 的临时卸载副本与 msiexec）。
bool UAnyRelatedUninstallProcess(const UCleanTarget& t, const std::wstring& installDir) {
    std::wstring dirLow = LowerStr(installDir);
    if (!dirLow.empty() && dirLow.back() != L'\\') dirLow += L'\\';
    std::vector<std::wstring> exeNames;
    for (const auto& cmd : { t.uninstall, t.quietUninstall }) {
        if (cmd.empty()) continue;
        std::wstring exe, args;
        UParseUninstallCmd(cmd, t.bits, exe, args);
        if (!exe.empty()) exeNames.push_back(LowerStr(FileBaseName(exe)));
    }
    const DWORD selfPid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    bool found = false;
    PROCESSENTRY32W pe = {};
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ProcessID == selfPid || pe.th32ProcessID == 0) continue;
            const std::wstring base = LowerStr(pe.szExeFile);
            if (t.isMsi && base == L"msiexec.exe") { found = true; break; }
            bool nameHit = false;
            for (const auto& en : exeNames) if (!en.empty() && base == en) { nameHit = true; break; }
            if (!nameHit) {
                // Inno / NSIS 临时卸载器常见命名
                if (base.rfind(L"au_.exe", 0) == 0 || base.rfind(L"_iu", 0) == 0 ||
                    base.rfind(L"unins", 0) == 0 || base.rfind(L"un_a", 0) == 0) nameHit = true;
            }
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (hp) {
                wchar_t buf[MAX_PATH * 4] = {};
                DWORD sz = MAX_PATH * 4;
                if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) {
                    const std::wstring path = LowerStr(buf);
                    if (!dirLow.empty() && path.rfind(dirLow, 0) == 0) nameHit = true;
                }
                CloseHandle(hp);
            }
            if (nameHit) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

// 等待卸载真正结束（卸载器常会派生临时子进程后父进程先退出），避免过早判断“仍已安装”而漏扫残留。
bool UWaitForUninstallDone(const UCleanTarget& t, const std::wstring& installDir) {
    if (!UAppStillInstalled(t)) return true;
    const ULONGLONG start = GetTickCount64();
    const ULONGLONG maxMs = t.isMsi ? 60000ULL : 90000ULL;
    int quiet = 0;
    while (GetTickCount64() - start < maxMs) {
        Sleep(700);
        if (!UAppStillInstalled(t)) return true;
        if (UAnyRelatedUninstallProcess(t, installDir)) quiet = 0;
        else if (++quiet >= 6) return false;   // 约 4 秒内没有任何相关卸载进程，说明用户取消或卸载失败
    }
    return !UAppStillInstalled(t);
}

void UScanDirBaseForApp(const std::wstring& base, const UCleanKeys& k,
                        std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    const auto ents = UListDir(base);
    for (const auto& e : ents) {
        if (!e.dir) continue;
        const std::wstring norm = UNormKey(e.name);
        if (norm.empty()) continue;
        // 强标识（完整显示名 / 登记键名 / 安装目录名）命中时，整个目录都属于该应用；
        // 只有厂商/拆词命中时才进入下一层找应用子目录（避免把 Google、Adobe 等整体误删）。
        if (UKeyHit(norm, k.strong) && !UGenericToken(norm)) { UAddJunkDir(out, seen, e.path); continue; }
        const bool appHit = UKeyHit(norm, k.appKeys);
        const bool pubHit = UKeyHit(norm, k.pubKeys);
        if (appHit || pubHit) {
            const auto subs = UListDir(e.path);
            for (const auto& s : subs) {
                if (!s.dir) continue;
                const std::wstring sn = UNormKey(s.name);
                if (UGenericToken(sn)) continue;
                if (!UKeyHit(sn, k.strong) && !UKeyHit(sn, k.appKeys)) continue;
                UAddJunkDir(out, seen, s.path);
            }
        }
    }
}

void UScanRegSoftwareForApp(HKEY root, const std::wstring& base, const UCleanKeys& k,
                            std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, base.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t nm[512] = {};
        DWORD len = 511;
        const LONG r = RegEnumKeyExW(h, idx, nm, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS || r != ERROR_SUCCESS) break;
        const std::wstring norm = UNormKey(nm);
        if (norm.empty()) continue;
        // 只对强标识直接删除整键；拆词命中的（如 Google）只向下找一层应用键（如 Chrome）。
        if (UKeyHit(norm, k.strong) && !UGenericToken(norm)) {
            UScanRegKeyAdd(out, seen, root, base + L"\\" + nm);
            continue;
        }
        const bool appHit = UKeyHit(norm, k.appKeys);
        const bool pubHit = UKeyHit(norm, k.pubKeys);
        if (!(appHit || pubHit)) continue;
        HKEY ch = nullptr;
        if (RegOpenKeyExW(h, nm, 0, KEY_READ, &ch) != ERROR_SUCCESS) continue;
        for (DWORD ci = 0; ; ++ci) {
            wchar_t cn[512] = {};
            DWORD cl = 511;
            const LONG cr = RegEnumKeyExW(ch, ci, cn, &cl, nullptr, nullptr, nullptr, nullptr);
            if (cr == ERROR_NO_MORE_ITEMS || cr != ERROR_SUCCESS) break;
            const std::wstring cnorm = UNormKey(cn);
            if (UGenericToken(cnorm)) continue;
            if (!UKeyHit(cnorm, k.strong) && !UKeyHit(cnorm, k.appKeys)) continue;
            UScanRegKeyAdd(out, seen, root, base + L"\\" + nm + L"\\" + cn);
        }
        RegCloseKey(ch);
    }
    RegCloseKey(h);
}

void UScanRunValuesForApp(HKEY root, const std::wstring& sub, const UCleanKeys& k,
                          const std::wstring& dirLowWithSlash,
                          std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t nm[1024] = {};
        DWORD nlen = 1023;
        DWORD type = 0;
        const LONG r = RegEnumValueW(h, idx, nm, &nlen, nullptr, &type, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS || r != ERROR_SUCCESS) break;
        if (!nm[0] || (type != REG_SZ && type != REG_EXPAND_SZ)) continue;
        bool hit = false;
        const std::wstring norm = UNormKey(nm);
        if (!norm.empty() && (UKeyHit(norm, k.strong) || UKeyHit(norm, k.appKeys))) hit = true;
        if (!hit && !dirLowWithSlash.empty()) {
            const std::wstring data = LowerStr(URegReadStr(h, nm));
            if (data.find(dirLowWithSlash) != std::wstring::npos) hit = true;
        }
        if (hit) UScanRegValueAdd(out, seen, root, sub, nm);
    }
    RegCloseKey(h);
}

// 文件关联 ProgID（如 HKCU\Software\Classes\AppName）：只按完整强标识精确匹配，不碰 .xxx 扩展名键。
void UScanClassesForApp(HKEY root, const std::wstring& base, const UCleanKeys& k,
                        std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, base.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t nm[512] = {};
        DWORD len = 511;
        const LONG r = RegEnumKeyExW(h, idx, nm, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS || r != ERROR_SUCCESS) break;
        const std::wstring norm = UNormKey(nm);
        if (norm.empty() || UGenericToken(norm)) continue;
        if (UKeyHit(norm, k.strong)) UScanRegKeyAdd(out, seen, root, base + L"\\" + nm);
    }
    RegCloseKey(h);
}

// 系统服务：仅当 ImagePath 指向该软件的安装目录 / 卸载器目录时才列为关联残留。
void UScanServicesForApp(const UCleanKeys& k, const std::wstring& dirLowWithSlash,
                         std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    (void)k;
    if (dirLowWithSlash.empty()) return;
    const std::wstring base = L"SYSTEM\\CurrentControlSet\\Services";
    HKEY h = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, base.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t nm[512] = {};
        DWORD len = 511;
        const LONG r = RegEnumKeyExW(h, idx, nm, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS || r != ERROR_SUCCESS) break;
        HKEY sh = nullptr;
        if (RegOpenKeyExW(h, nm, 0, KEY_READ, &sh) != ERROR_SUCCESS) continue;
        const std::wstring img = LowerStr(URegReadStr(sh, L"ImagePath"));
        RegCloseKey(sh);
        if (img.empty()) continue;
        if (img.find(dirLowWithSlash) != std::wstring::npos) {
            UScanRegKeyAdd(out, seen, HKEY_LOCAL_MACHINE, base + L"\\" + nm);
        }
    }
    RegCloseKey(h);
}

void UScanLnkDirForApp(const std::wstring& dir, const UCleanKeys& k, int depth, bool allowFolders,
                       std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    if (dir.empty() || depth > 3) return;
    const auto ents = UListDir(dir);
    for (const auto& e : ents) {
        if (e.dir) {
            if (!allowFolders || depth > 1) continue;
            const std::wstring norm = UNormKey(e.name);
            const bool exact = UKeyHit(norm, k.strong) && !UGenericToken(norm);
            const bool appHit = UKeyHit(norm, k.appKeys) && !UKeyHit(norm, k.pubKeys) && !UGenericToken(norm);
            if (exact || appHit) UAddJunkDir(out, seen, e.path);
            else UScanLnkDirForApp(e.path, k, depth + 1, false, out, seen);
            continue;
        }
        const std::wstring low = LowerStr(e.name);
        if (low.size() <= 4 || low.compare(low.size() - 4, 4, L".lnk") != 0) continue;
        const std::wstring norm = UNormKey(e.name.substr(0, e.name.size() - 4));
        if (UGenericToken(norm)) continue;
        if (UKeyHit(norm, k.strong) || UKeyHit(norm, k.appKeys))
            UAddJunkFile(out, seen, e.path);
    }
}

// 用户主目录顶层的应用数据目录（如 C:\Users\Administrator\Doubao）：只按强标识精确匹配，
// 并跳过桌面/文档/下载等系统个人文件夹，防止误删。
void UScanProfileForApp(const UCleanKeys& k, std::vector<UJunkItem>& out, std::set<std::wstring>& seen) {
    if (k.strong.empty()) return;
    const std::wstring base = UEnvExpand(L"%USERPROFILE%");
    if (base.empty()) return;
    static const wchar_t* kProtected[] = {
        L"appdata", L"desktop", L"documents", L"downloads", L"music", L"pictures", L"videos",
        L"favorites", L"links", L"contacts", L"searches", L"savedgames", L"onedrive", L"3dobjects",
        L"ntuserdat", L"localsettings", L"sendto", L"templates", L"cookies", L"netcache",
        L"startmenu", L"recent", L"applicationdata", L"mydocuments", L"mypictures", L"mymusic", L"myvideos"
    };
    for (const auto& e : UListDir(base)) {
        if (!e.dir) continue;
        const std::wstring norm = UNormKey(e.name);
        if (norm.empty() || UGenericToken(norm)) continue;
        bool prot = false;
        for (const wchar_t* p : kProtected) if (norm == p) { prot = true; break; }
        if (prot) continue;
        if (UKeyHit(norm, k.strong)) UAddJunkDir(out, seen, e.path);
    }
}

// 去重：如果父目录/父注册表键已经在清单里，子项不重复列出（删除父项会一并清理）。
void UPruneNestedJunk(std::vector<UJunkItem>& items) {
    auto normPath = [](std::wstring s) {
        for (auto& c : s) if (c == L'/') c = L'\\';
        while (s.size() > 3 && s.back() == L'\\') s.pop_back();
        return LowerStr(s);
    };
    std::vector<size_t> dirs;
    for (size_t i = 0; i < items.size(); ++i) if (!items[i].reg && items[i].dir) dirs.push_back(i);
    std::sort(dirs.begin(), dirs.end(), [&](size_t a, size_t b) { return items[a].path.size() < items[b].path.size(); });
    std::set<size_t> drop;
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].reg || items[i].dir) continue;
        const std::wstring p = normPath(items[i].path);
        for (size_t di : dirs) {
            const std::wstring d = normPath(items[di].path);
            if (p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == L'\\') {
                drop.insert(i);
                break;
            }
        }
    }
    for (size_t a = 0; a < dirs.size(); ++a) {
        const size_t ci = dirs[a];
        if (drop.count(ci)) continue;
        const std::wstring p = normPath(items[ci].path);
        for (size_t b = 0; b < a; ++b) {
            const size_t pi = dirs[b];
            if (drop.count(pi)) continue;
            const std::wstring d = normPath(items[pi].path);
            if (p.size() > d.size() && p.compare(0, d.size(), d) == 0 && p[d.size()] == L'\\') {
                drop.insert(ci);
                break;
            }
        }
    }
    std::vector<size_t> regs;
    for (size_t i = 0; i < items.size(); ++i) if (items[i].reg) regs.push_back(i);
    std::sort(regs.begin(), regs.end(), [&](size_t a, size_t b) { return items[a].sub.size() < items[b].sub.size(); });
    for (size_t a = 0; a < regs.size(); ++a) {
        const size_t ai = regs[a];
        if (drop.count(ai)) continue;
        const std::wstring p = LowerStr(items[ai].sub);
        for (size_t b = a + 1; b < regs.size(); ++b) {
            const size_t bi = regs[b];
            if (items[ai].root != items[bi].root) continue;
            const std::wstring c = LowerStr(items[bi].sub);
            if (c.size() > p.size() && c.compare(0, p.size(), p) == 0 && c[p.size()] == L'\\') drop.insert(bi);
        }
    }
    if (!drop.empty()) {
        std::vector<UJunkItem> keep;
        keep.reserve(items.size() - drop.size());
        for (size_t i = 0; i < items.size(); ++i) if (!drop.count(i)) keep.push_back(std::move(items[i]));
        items.swap(keep);
    }
}

std::vector<UJunkItem> UScanJunk(const UCleanTarget& t, bool includeInstall) {
    std::vector<UJunkItem> out;
    std::set<std::wstring> seen;
    const UCleanKeys k = UMakeCleanKeys(t);

    // 1) 卸载登记项 / 安装目录
    if (t.regRoot && !t.regSub.empty()) UScanRegKeyAdd(out, seen, t.regRoot, t.regSub);
    if (t.isAppx) {
        std::wstring pkg = t.appxFull;
        const size_t us = pkg.find(L'_');
        if (us != std::wstring::npos) pkg = pkg.substr(0, us);
        if (!pkg.empty()) {
            const std::wstring base = UEnvExpand(L"%LOCALAPPDATA%\\Packages");
            const std::wstring prefix = LowerStr(pkg) + L"_";
            for (const auto& e : UListDir(base)) {
                if (!e.dir) continue;
                if (LowerStr(e.name).rfind(prefix, 0) == 0) UAddJunkDir(out, seen, e.path);
            }
        }
    } else if (includeInstall && !t.installLoc.empty()) {
        const std::wstring loc = UEnvExpand(t.installLoc);
        if (USafeToDelete(loc)) UAddJunkDir(out, seen, loc);
    }

    // 2) 用户/公共 AppData、ProgramData、Program Files 中与软件名匹配的目录
    if (!t.isAppx) {
        UScanDirBaseForApp(UEnvExpand(L"%LOCALAPPDATA%"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%APPDATA%"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%LOCALAPPDATA%\\Programs"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%USERPROFILE%\\AppData\\LocalLow"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%ProgramData%"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%ProgramFiles%"), k, out, seen);
        UScanDirBaseForApp(UEnvExpand(L"%ProgramFiles(x86)%"), k, out, seen);
        UScanProfileForApp(k, out, seen);
    }

    // 3) 注册表 Software 下与软件名匹配的键（不碰 Software\Microsoft 整体）
    if (!k.strong.empty() || !k.appKeys.empty()) {
        UScanRegSoftwareForApp(HKEY_CURRENT_USER, L"Software", k, out, seen);
        UScanRegSoftwareForApp(HKEY_LOCAL_MACHINE, L"Software", k, out, seen);
        UScanRegSoftwareForApp(HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node", k, out, seen);
        if (!t.isAppx) {
            UScanClassesForApp(HKEY_CURRENT_USER, L"Software\\Classes", k, out, seen);
            UScanClassesForApp(HKEY_LOCAL_MACHINE, L"Software\\Classes", k, out, seen);
        }
    }

    // 3b) 开机启动项（Run / RunOnce 值）、系统服务
    std::wstring dirHint = UInstallDirHint(t);
    if (!dirHint.empty() && dirHint.back() != L'\\') dirHint += L'\\';
    const std::wstring dirLow = LowerStr(dirHint);
    UScanRunValuesForApp(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", k, dirLow, out, seen);
    UScanRunValuesForApp(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", k, dirLow, out, seen);
    UScanRunValuesForApp(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", k, dirLow, out, seen);
    UScanRunValuesForApp(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\Windows\\CurrentVersion\\RunOnce", k, dirLow, out, seen);
    UScanRunValuesForApp(HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run", k, dirLow, out, seen);
    UScanRunValuesForApp(HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\RunOnce", k, dirLow, out, seen);
    if (!t.isAppx) UScanServicesForApp(k, dirLow, out, seen);

    // 4) 桌面 / 开始菜单快捷方式与目录
    if (!k.strong.empty() || !k.appKeys.empty()) {
        wchar_t desk[MAX_PATH] = {}, pubDesk[MAX_PATH] = {};
        if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) == S_OK)
            UScanLnkDirForApp(desk, k, 0, false, out, seen);
        if (SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY, nullptr, 0, pubDesk) == S_OK)
            UScanLnkDirForApp(pubDesk, k, 0, false, out, seen);
        UScanLnkDirForApp(UEnvExpand(L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs"), k, 0, true, out, seen);
        UScanLnkDirForApp(UEnvExpand(L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs"), k, 0, true, out, seen);
    }
    UPruneNestedJunk(out);
    return out;
}

std::wstring UBytesText(ULONGLONG bytes) {
    wchar_t b[64] = {};
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) swprintf_s(b, L"%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024ULL) swprintf_s(b, L"%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ULL) swprintf_s(b, L"%.1f KB", (double)bytes / 1024.0);
    else swprintf_s(b, L"%llu B", (unsigned long long)bytes);
    return b;
}

UCleanResult UDeleteJunkList(const std::vector<UJunkItem>& items) {
    UCleanResult r;
    for (const auto& it : items) {
        if (UDeleteJunkItem(it)) {
            ++r.removed;
            r.freed += it.bytes;
            r.names.push_back(it.path);
        } else {
            ++r.failed;
        }
    }
    return r;
}

std::wstring UFormatCleanReport(const std::wstring& prefix, const UCleanResult& r) {
    if (r.removed <= 0 && r.failed <= 0) return L"";
    std::wstring s = prefix;
    if (r.removed > 0) {
        s += L"已清理 " + std::to_wstring(r.removed) + L" 项残留垃圾";
        if (r.freed > 0) s += L"，释放约 " + UBytesText(r.freed);
    }
    if (r.failed > 0) {
        if (r.removed > 0) s += L"；";
        s += std::to_wstring(r.failed) + L" 项无法删除（可能正在使用或需要管理员权限）";
    }
    if (!r.names.empty()) {
        s += L"\n\n";
        for (size_t i = 0; i < r.names.size() && i < 6; ++i) s += L"· " + r.names[i] + (i + 1 < r.names.size() && i + 1 < 6 ? L"\n" : L"");
        if (r.names.size() > 6) s += L"\n… 等共 " + std::to_wstring(r.names.size()) + L" 项";
    }
    return s;
}

std::wstring UBackupDir() {
    const std::wstring dir = UEnvExpand(L"%LOCALAPPDATA%\\3A Wall Motion\\uninstall_backups");
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    return dir;
}

bool UBackupRegKey(HKEY root, const std::wstring& sub, const std::wstring& label) {
    if (!root || sub.empty()) return false;
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    RegCloseKey(h);
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    std::wstring safe;
    for (wchar_t c : label) {
        if (iswalnum((wint_t)c) || (unsigned)c >= 0x80) safe.push_back(c);
        else if (safe.empty() || safe.back() != L'_') safe.push_back(L'_');
    }
    if (safe.size() > 40) safe = safe.substr(0, 40);
    if (safe.empty()) safe = L"key";
    wchar_t fn[512] = {};
    swprintf_s(fn, L"%s\\%04d%02d%02d_%02d%02d%02d_%s.reg", UBackupDir().c_str(),
               st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond, safe.c_str());
    const std::wstring rootName = root == HKEY_LOCAL_MACHINE ? L"HKLM" : (root == HKEY_CURRENT_USER ? L"HKCU" : L"");
    if (rootName.empty()) return false;
    const std::wstring cmd = L"reg.exe export \"" + rootName + L"\\" + sub + L"\" \"" + std::wstring(fn) + L"\" /y";
    DRunHidden(cmd, 15000);
    return PathExists(fn);
}

bool UAppStillInstalled(const UCleanTarget& t) {
    if (t.isAppx) return false;
    if (!t.regRoot || t.regSub.empty()) return false;
    HKEY h = nullptr;
    if (RegOpenKeyExW(t.regRoot, t.regSub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) return false;
    std::wstring cmd;
    if (!RegQueryStr(h, L"UninstallString", cmd) || cmd.empty()) RegQueryStr(h, L"QuietUninstallString", cmd);
    RegCloseKey(h);
    if (cmd.empty()) return false;
    std::wstring exe, args;
    UParseUninstallCmd(cmd, t.bits, exe, args);
    if (exe.empty()) return false;
    const std::wstring low = LowerStr(exe);
    if (low.find(L"msiexec") != std::wstring::npos) return true;   // MSI 登记仍在：保守跳过自动清理
    return PathExists(exe);
}

// ================================================================ 卸载完成后的「剩余项」清单
// 流程：卸载器退出 → 后台扫描残留（文件/文件夹 + 注册表项）→ 弹出可勾选清单 → 用户选择后清理。
// UI 参考 HiBit Uninstaller 的「剩余项」窗口，保持与 WallMotion 卸载工具一致的蓝白配色。
const wchar_t* kULeftoverClass = L"WmUninstallerLeftoverWnd";
const wchar_t* kUResidualSinkClass = L"WmResidualSinkWnd";
enum { UIDL_GROUP = 200, UIDL_ITEM, UIDL_CANCEL, UIDL_CLEAN };

struct ULeftRow { int kind = 0; int idx = -1; bool regGroup = false; int y = 0, h = 0; };

struct ULeftoverState {
    std::vector<UJunkItem> items;
    std::vector<bool> chk;
    std::vector<std::wstring> apps;
    int scroll = 0, maxScroll = 0;
    bool busy = false;
    bool autoCleanPending = false;
    bool attempted = false;
    int lastRemoved = 0, lastFailed = 0;
    ULONGLONG lastFreed = 0;
    std::wstring status;
    bool mouseOn = false;
    POINT mouse = {};
    int hoverId = 0, hoverParam = 0;
    bool dragThumb = false;
    int dragY = 0, dragScroll = 0;
    std::vector<ULeftRow> rows;
    int viewTop = 0, viewBottom = 0;
    int trackTop = 0, trackBot = 0, thumbTop = 0, thumbH = 0;
    int cardRight = 0;
};

ULeftoverState g_ul;
HWND g_ulHwnd = nullptr;
std::vector<URegion> g_ulHot;
HWND g_uResidualSink = nullptr;

struct UResidualJob { HWND sink = nullptr; std::vector<UCleanTarget> targets; std::vector<HANDLE> waits; bool autoClean = false; };
struct UResidualScanResult { std::vector<std::wstring> doneNames; std::vector<UJunkItem> items; int skipped = 0; bool autoClean = false; };
struct ULeftCleanJob { HWND sink = nullptr; std::vector<UJunkItem> items; };
struct ULeftCleanResult {
    int removed = 0, failed = 0;
    ULONGLONG freed = 0;
    std::set<std::wstring> removedKeys, failedKeys;
};

bool EnsureWindowClass(const wchar_t* cls, WNDPROC proc, int bg);
LRESULT CALLBACK ULeftoverProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
LRESULT CALLBACK UResidualSinkProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
HWND UEnsureResidualSink();
void UStartResidualScan(std::vector<UCleanTarget> targets, std::vector<HANDLE> waits, bool autoClean = true);

bool ULeftGroupHas(bool reg) {
    for (const auto& it : g_ul.items) if (it.reg == reg) return true;
    return false;
}
bool ULeftGroupAll(bool reg) {
    bool any = false;
    for (size_t i = 0; i < g_ul.items.size(); ++i) {
        if (g_ul.items[i].reg != reg) continue;
        any = true;
        if (i >= g_ul.chk.size() || !g_ul.chk[i]) return false;
    }
    return any;
}
void ULeftToggleGroup(bool reg) {
    const bool target = !ULeftGroupAll(reg);
    for (size_t i = 0; i < g_ul.items.size(); ++i) {
        if (g_ul.items[i].reg == reg && i < g_ul.chk.size()) g_ul.chk[i] = target;
    }
}
void ULeftGroupStat(bool reg, int& cnt, ULONGLONG& bytes) {
    cnt = 0; bytes = 0;
    for (const auto& it : g_ul.items) {
        if (it.reg != reg) continue;
        ++cnt;
        bytes += it.bytes;
    }
}
void ULeftSelectedStat(int& cnt, ULONGLONG& bytes) {
    cnt = 0; bytes = 0;
    for (size_t i = 0; i < g_ul.items.size(); ++i) {
        if (i < g_ul.chk.size() && g_ul.chk[i]) { ++cnt; bytes += g_ul.items[i].bytes; }
    }
}

void ULeftBuildRows(int W, int H) {
    g_ul.rows.clear();
    const int cardTop = 82, cardBot = std::max(cardTop + 120, H - 76);
    g_ul.viewTop = cardTop + 6;
    g_ul.viewBottom = cardBot - 6;
    g_ul.cardRight = W - 18;
    int y = 0;
    const bool hasFile = ULeftGroupHas(false);
    const bool hasReg = ULeftGroupHas(true);
    if (hasFile) {
        ULeftRow g; g.kind = 0; g.regGroup = false; g.y = y; g.h = 38; g_ul.rows.push_back(g); y += 38;
        for (size_t i = 0; i < g_ul.items.size(); ++i) {
            if (g_ul.items[i].reg) continue;
            ULeftRow r; r.kind = 1; r.idx = (int)i; r.y = y; r.h = 32; g_ul.rows.push_back(r); y += 32;
        }
        if (hasReg) y += 8;
    }
    if (hasReg) {
        ULeftRow g; g.kind = 0; g.regGroup = true; g.y = y; g.h = 38; g_ul.rows.push_back(g); y += 38;
        for (size_t i = 0; i < g_ul.items.size(); ++i) {
            if (!g_ul.items[i].reg) continue;
            ULeftRow r; r.kind = 1; r.idx = (int)i; r.y = y; r.h = 32; g_ul.rows.push_back(r); y += 32;
        }
    }
    const int contentH = y;
    const int viewH = std::max(1, g_ul.viewBottom - g_ul.viewTop);
    g_ul.maxScroll = std::max(0, contentH - viewH);
    g_ul.scroll = std::max(0, std::min(g_ul.scroll, g_ul.maxScroll));
    const int trackTop = g_ul.viewTop + 4, trackBot = g_ul.viewBottom - 4;
    g_ul.trackTop = trackTop; g_ul.trackBot = trackBot;
    if (g_ul.maxScroll > 0 && trackBot > trackTop) {
        const int trackH = trackBot - trackTop;
        int th = (int)((long long)trackH * viewH / std::max(1, contentH));
        th = std::max(28, std::min(trackH, th));
        g_ul.thumbH = th;
        g_ul.thumbTop = trackTop + (int)((long long)(trackH - th) * g_ul.scroll / g_ul.maxScroll);
    } else {
        g_ul.thumbH = 0;
        g_ul.thumbTop = trackTop;
    }
}

void ULeftDrawCheck(HDC dc, int x, int y, bool on, bool enabled, bool hot) {
    RECT r = { x, y, x + 18, y + 18 };
    if (!enabled) {
        FillRoundSolid(dc, r, 4, RGB(243, 245, 249));
        StrokeRound(dc, r, 4, RGB(222, 226, 234));
        if (on) FillRoundSolid(dc, { x + 4, y + 4, x + 14, y + 14 }, 2, RGB(176, 184, 202));
        return;
    }
    if (on) {
        FillRoundSolid(dc, r, 4, hot ? RGB(68, 82, 218) : kUAccent);
        if (DGpReady()) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), 2.0f);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            const Gdiplus::PointF ck[] = { { (float)x + 4.5f, (float)y + 9.0f },
                                           { (float)x + 7.8f, (float)y + 12.4f },
                                           { (float)x + 13.4f, (float)y + 5.6f } };
            g.DrawLines(&pen, ck, 3);
        } else {
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
            HGDIOBJ op = SelectObject(dc, pen);
            MoveToEx(dc, x + 4, y + 9, nullptr); LineTo(dc, x + 8, y + 13); LineTo(dc, x + 14, y + 6);
            SelectObject(dc, op);
            DeleteObject(pen);
        }
    } else {
        FillRoundSolid(dc, r, 4, RGB(255, 255, 255));
        StrokeRound(dc, r, 4, hot ? kUAccent : RGB(196, 201, 210));
    }
}

void ULeftDrawIcon(HDC dc, int kind, int cx, int cy, COLORREF col) {
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(col), 1.5f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy;
    if (kind == 0) { // 文件夹
        const Gdiplus::PointF pts[] = {
            { fx - 7.0f, fy - 5.2f }, { fx - 2.2f, fy - 5.2f }, { fx - 0.8f, fy - 3.4f },
            { fx + 7.0f, fy - 3.4f }, { fx + 7.0f, fy + 5.4f }, { fx - 7.0f, fy + 5.4f }
        };
        g.DrawPolygon(&pen, pts, 6);
    } else if (kind == 1) { // 文件
        const Gdiplus::PointF pts[] = {
            { fx - 5.0f, fy - 6.4f }, { fx + 1.8f, fy - 6.4f }, { fx + 5.4f, fy - 3.0f },
            { fx + 5.4f, fy + 6.4f }, { fx - 5.0f, fy + 6.4f }
        };
        g.DrawPolygon(&pen, pts, 5);
        g.DrawLine(&pen, fx + 1.8f, fy - 6.4f, fx + 1.8f, fy - 3.0f);
        g.DrawLine(&pen, fx + 1.8f, fy - 3.0f, fx + 5.4f, fy - 3.0f);
        g.DrawLine(&pen, fx - 2.2f, fy + 0.8f, fx + 2.8f, fy + 0.8f);
        g.DrawLine(&pen, fx - 2.2f, fy + 3.4f, fx + 2.8f, fy + 3.4f);
    } else { // 注册表项：数据库圆柱
        g.DrawEllipse(&pen, fx - 5.4f, fy - 6.2f, 10.8f, 4.2f);
        g.DrawLine(&pen, fx - 5.4f, fy - 4.1f, fx - 5.4f, fy + 4.1f);
        g.DrawLine(&pen, fx + 5.4f, fy - 4.1f, fx + 5.4f, fy + 4.1f);
        g.DrawArc(&pen, fx - 5.4f, fy + 0.0f, 10.8f, 8.2f, 0.0f, 180.0f);
        g.DrawArc(&pen, fx - 5.4f, fy - 4.1f, 10.8f, 8.2f, 0.0f, 180.0f);
    }
}

void ULeftDrawButton(HDC dc, int x, int y, int w, int h, const std::wstring& label, bool primary,
                     bool enabled, bool hot) {
    RECT r = { x, y, x + w, y + h };
    if (primary) {
        const COLORREF fill = !enabled ? RGB(184, 194, 240) : (hot ? RGB(66, 80, 214) : kUAccent);
        FillRoundSolid(dc, r, 6, fill);
        UTxt(dc, x, y, w, h, label, g_uiBold ? g_uiBold : g_uiFont, RGB(255, 255, 255),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        FillRoundSolid(dc, r, 6, enabled && hot ? RGB(240, 243, 255) : RGB(255, 255, 255));
        StrokeRound(dc, r, 6, enabled && hot ? kUAccent : RGB(214, 220, 234));
        UTxt(dc, x, y, w, h, label, g_uiBold ? g_uiBold : g_uiFont, enabled ? kUText : kUText3,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

void ULeftoverPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    MemPaint mp;
    mp.Begin(hwnd, ps);
    HDC dc = mp.dc;
    const int W = mp.w, H = mp.h;
    EnsureUiFonts();
    g_ulHot.clear();
    ULeftBuildRows(W, H);
    UFill(dc, 0, 0, W, H, kUBg);

    const int left = 18, right = W - 18;
    const int cardTop = 82, cardBot = std::max(cardTop + 120, H - 76);

    // 顶部标题 / 说明
    UTxt(dc, 24, 14, 260, 32, L"剩余项", g_uiH2 ? g_uiH2 : g_uiTitle, kUText,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    std::wstring appsLabel;
    if (g_ul.apps.size() == 1) appsLabel = L"「" + g_ul.apps[0] + L"」已卸载";
    else if (g_ul.apps.size() > 1) appsLabel = L"已卸载 " + std::to_wstring(g_ul.apps.size()) + L" 个应用";
    else appsLabel = L"卸载完成";
    const std::wstring sub = g_ul.busy
        ? appsLabel + L"，正在自动清理关联的残留文件、注册表项与快捷方式…"
        : appsLabel + L"，勾选需要清理的残留项目；取消勾选可保留。";
    int sumCnt = 0; ULONGLONG sumBytes = 0;
    for (const auto& it : g_ul.items) { ++sumCnt; sumBytes += it.bytes; }
    UTxt(dc, 24, 44, std::max(120, W - 48 - 250), 24, sub, g_uiBody ? g_uiBody : g_uiFont, kUText2,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    std::wstring sumTxt = L"共 " + std::to_wstring(sumCnt) + L" 项";
    if (sumBytes > 0) sumTxt += L" · " + UBytesText(sumBytes);
    UTxt(dc, W - 24 - 240, 16, 240, 28, sumTxt, g_uiBody ? g_uiBody : g_uiFont, kUText2,
         DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // 清单卡片
    const RECT card = { left, cardTop, right, cardBot };
    FillRoundSolid(dc, card, 10, RGB(255, 255, 255));
    StrokeRound(dc, card, 10, kUCardEdge);

    const int oldClip = SaveDC(dc);
    IntersectClipRect(dc, left + 2, cardTop + 2, right - 2, cardBot - 2);
    if (g_ul.items.empty()) {
        UTxt(dc, left + 20, cardTop + (cardBot - cardTop) / 2 - 16, right - left - 40, 32,
             L"没有需要清理的剩余项", g_uiBody ? g_uiBody : g_uiFont, kUText2,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        const int padX = left + 16;
        for (const auto& row : g_ul.rows) {
            const int ry = g_ul.viewTop + row.y - g_ul.scroll;
            if (ry + row.h < cardTop || ry > cardBot) continue;
            if (row.kind == 0) {
                const bool reg = row.regGroup;
                RECT hr = { padX - 4, ry + 2, right - 30, ry + row.h - 2 };
                URegion rg = { hr, UIDL_GROUP, reg ? 1 : 0 };
                g_ulHot.push_back(rg);
                const bool hot = g_ul.mouseOn && PtInRect(&hr, g_ul.mouse);
                if (hot && !g_ul.busy) FillRoundSolid(dc, hr, 6, RGB(247, 248, 255));
                const bool all = ULeftGroupAll(reg);
                ULeftDrawCheck(dc, padX + 6, ry + (row.h - 18) / 2, all, !g_ul.busy, hot);
                const std::wstring ttl = reg ? L"注册表项" : L"文件 / 文件夹";
                UTxt(dc, padX + 34, ry + 2, 220, row.h - 4, ttl, g_uiBold ? g_uiBold : g_uiFont, kUText,
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                const int tw = UTxtW(dc, ttl, g_uiBold ? g_uiBold : g_uiFont);
                int cnt = 0; ULONGLONG bytes = 0;
                ULeftGroupStat(reg, cnt, bytes);
                wchar_t info[128] = {};
                if (!reg && bytes > 0) swprintf_s(info, L"(%d 项，%s)", cnt, UBytesText(bytes).c_str());
                else swprintf_s(info, L"(%d 项)", cnt);
                UTxt(dc, padX + 34 + tw + 10, ry + 2, right - padX - 34 - tw - 50, row.h - 4, info,
                     g_uiFont, kUText2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            } else {
                if (row.idx < 0 || row.idx >= (int)g_ul.items.size()) continue;
                const size_t idx = (size_t)row.idx;
                const UJunkItem& it = g_ul.items[idx];
                RECT hr = { padX - 4, ry + 1, right - 24, ry + row.h - 1 };
                URegion rg = { hr, UIDL_ITEM, row.idx };
                g_ulHot.push_back(rg);
                const bool hot = g_ul.mouseOn && PtInRect(&hr, g_ul.mouse) && !g_ul.busy;
                if (hot) FillRoundSolid(dc, hr, 6, RGB(247, 249, 255));
                const bool on = idx < g_ul.chk.size() && g_ul.chk[idx];
                ULeftDrawCheck(dc, padX + 24, ry + (row.h - 18) / 2, on, !g_ul.busy, hot);
                ULeftDrawIcon(dc, it.reg ? 2 : (it.dir ? 0 : 1), padX + 62, ry + row.h / 2,
                              on ? kUAccent : RGB(122, 132, 152));
                const int sizeW = it.reg ? 0 : 90;
                const int tx = padX + 80;
                const int tw = std::max(40, right - 30 - sizeW - tx);
                std::wstring disp = it.path;
                if (it.reg && disp.rfind(L"注册表 ", 0) == 0) disp = disp.substr(4);
                UTxt(dc, tx, ry, tw, row.h, disp, g_uiFont, on ? kUText : RGB(92, 102, 120),
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
                if (!it.reg) {
                    const std::wstring sz = it.bytes > 0 ? UBytesText(it.bytes) : L"0 B";
                    UTxt(dc, right - 28 - sizeW, ry, sizeW, row.h, sz, g_uiFont, kUText3,
                         DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                }
            }
        }
    }
    RestoreDC(dc, oldClip);

    // 细滚动条
    if (g_ul.maxScroll > 0 && g_ul.thumbH > 0) {
        const int sx = right - 16;
        FillRoundSolid(dc, { sx, g_ul.trackTop, sx + 6, g_ul.trackBot }, 3, RGB(243, 245, 249));
        RECT tr = { sx, g_ul.thumbTop, sx + 6, g_ul.thumbTop + g_ul.thumbH };
        const bool hot = g_ul.dragThumb || (g_ul.mouseOn && PtInRect(&tr, g_ul.mouse));
        FillRoundSolid(dc, tr, 3, hot ? RGB(146, 156, 208) : RGB(196, 202, 222));
    }

    // 底部状态与按钮
    const int btnH = 34, btnY = H - 52;
    int selCnt = 0; ULONGLONG selBytes = 0;
    ULeftSelectedStat(selCnt, selBytes);
    std::wstring leftTxt;
    if (g_ul.busy) leftTxt = L"正在自动清理关联残留…";
    else if (!g_ul.status.empty()) leftTxt = g_ul.status;
    else if (selCnt > 0) {
        leftTxt = L"已选 " + std::to_wstring(selCnt) + L" / " + std::to_wstring(g_ul.items.size()) + L" 项";
        if (selBytes > 0) leftTxt += L"，可释放约 " + UBytesText(selBytes);
    } else if (!g_ul.items.empty()) leftTxt = L"未勾选任何项目";
    else leftTxt = L"";
    const int primW = 140, secW = 84;
    const int primX = W - 24 - primW, secX = primX - 12 - secW;
    const int textW = std::max(120, secX - 24 - 16);
    UTxt(dc, 24, btnY, textW, btnH, leftTxt, g_uiFont,
         (!g_ul.busy && g_ul.lastFailed > 0) ? RGB(196, 84, 64) : kUText2,
         DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    {
        URegion rg = { { secX, btnY, secX + secW, btnY + btnH }, UIDL_CANCEL, 0 };
        g_ulHot.push_back(rg);
        const bool hot = !g_ul.busy && g_ul.mouseOn && PtInRect(&rg.r, g_ul.mouse);
        ULeftDrawButton(dc, secX, btnY, secW, btnH, g_ul.attempted ? L"关闭" : L"取消", false, !g_ul.busy, hot);
    }
    {
        const bool enabled = selCnt > 0 && !g_ul.busy;
        if (enabled) {
            URegion rg = { { primX, btnY, primX + primW, btnY + btnH }, UIDL_CLEAN, 0 };
            g_ulHot.push_back(rg);
        }
        const bool hot = enabled && g_ul.mouseOn && g_ul.mouse.x >= primX && g_ul.mouse.x < primX + primW &&
                         g_ul.mouse.y >= btnY && g_ul.mouse.y < btnY + btnH;
        std::wstring label;
        if (g_ul.busy) label = L"正在清理…";
        else if (selCnt > 0) label = L"清理选中项 (" + std::to_wstring(selCnt) + L")";
        else label = L"清理选中项";
        ULeftDrawButton(dc, primX, btnY, primW, btnH, label, true, enabled, hot);
    }
    mp.End();
}

void ULeftoverOpenWindow() {
    EnsureUiFonts();
    if (!g_ulHwnd || !IsWindow(g_ulHwnd)) {
        EnsureWindowClass(kULeftoverClass, ULeftoverProc, COLOR_WINDOW);
        RECT wa = { 0, 0, 1280, 800 };
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int w = std::min(900, std::max(760, (int)(wa.right - wa.left) - 40));
        const int h = std::min(620, std::max(520, (int)(wa.bottom - wa.top) - 40));
        HWND owner = (g_uHwnd && IsWindow(g_uHwnd)) ? g_uHwnd : nullptr;
        g_ulHwnd = CreateWindowExW(WS_EX_APPWINDOW, kULeftoverClass, L"剩余项 - 卸载残留清理",
                                   WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
                                   CW_USEDEFAULT, CW_USEDEFAULT, w, h, owner, nullptr,
                                   GetModuleHandleW(nullptr), nullptr);
        if (g_ulHwnd) CenterOnWorkArea(g_ulHwnd, w, h);
    }
    if (g_ulHwnd) {
        ShowWindow(g_ulHwnd, SW_SHOWNORMAL);
        SetWindowPos(g_ulHwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SetForegroundWindow(g_ulHwnd);
        BringWindowToTop(g_ulHwnd);
        InvalidateRect(g_ulHwnd, nullptr, FALSE);
    }
}

DWORD WINAPI ULeftCleanThread(LPVOID param) {
    auto* j = (ULeftCleanJob*)param;
    auto* r = new ULeftCleanResult();
    for (const auto& it : j->items) {
        if (it.reg) {
            // 删除注册表项前先备份到 uninstall_backups，便于恢复（带根键前缀避免同秒同名覆盖）
            std::wstring leaf = FileBaseName(it.sub);
            if (!leaf.empty()) {
                if (!it.regValue.empty()) {
                    std::wstring vs;
                    for (wchar_t c : it.regValue) if (iswalnum((wint_t)c) || (unsigned)c >= 0x80) vs.push_back(c);
                    if (!vs.empty()) leaf += L"_" + vs.substr(0, 24);
                }
                const std::wstring label = std::wstring(it.root == HKEY_LOCAL_MACHINE ? L"HKLM_" : L"HKCU_") + leaf;
                UBackupRegKey(it.root, it.sub, label);
            }
        }
        if (UDeleteJunkItem(it)) {
            ++r->removed;
            r->freed += it.bytes;
            r->removedKeys.insert(it.key);
        } else {
            ++r->failed;
            r->failedKeys.insert(it.key);
        }
    }
    if (j->sink && IsWindow(j->sink)) {
        if (!PostMessageW(j->sink, WM_APP + 28, 0, (LPARAM)r)) delete r;
    } else {
        delete r;
    }
    delete j;
    return 0;
}

void ULeftStartClean(HWND hwnd) {
    if (g_ul.busy) return;
    std::vector<UJunkItem> sel;
    for (size_t i = 0; i < g_ul.items.size(); ++i) {
        if (i < g_ul.chk.size() && g_ul.chk[i]) sel.push_back(g_ul.items[i]);
    }
    if (sel.empty()) return;
    HWND sink = UEnsureResidualSink();
    if (!sink) return;
    g_ul.busy = true;
    g_ul.status.clear();
    g_ul.attempted = false;
    InvalidateRect(hwnd, nullptr, FALSE);
    auto* j = new ULeftCleanJob();
    j->sink = sink;
    j->items = std::move(sel);
    HANDLE th = CreateThread(nullptr, 0, ULeftCleanThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        delete j;
        g_ul.busy = false;
        UToast(L"无法启动残留清理");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK ULeftoverProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_ulHwnd = hwnd;
        EnsureUiFonts();
        g_ulHot.clear();
        g_ul.dragThumb = false;
        return 0;
    case WM_DESTROY:
        if (g_ulHwnd == hwnd) {
            g_ulHwnd = nullptr;
            g_ul = ULeftoverState();
            g_ulHot.clear();
        }
        if (g_uHwnd && IsWindow(g_uHwnd)) {
            g_uRefreshAt = GetTickCount64() + 300;
            InvalidateRect(g_uHwnd, nullptr, FALSE);
        }
        return 0;
    case WM_CLOSE:
        if (g_ul.busy) return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_SIZE:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 520;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ULeftoverPaint(hwnd);
        return 0;
    case WM_MOUSEMOVE: {
        const POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_ul.mouse = p;
        g_ul.mouseOn = true;
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        if (g_ul.dragThumb) {
            const int span = g_ul.trackBot - g_ul.trackTop - g_ul.thumbH;
            if (span > 0 && g_ul.maxScroll > 0) {
                const int ns = g_ul.dragScroll + (p.y - g_ul.dragY) * g_ul.maxScroll / span;
                const int clamped = std::max(0, std::min(ns, g_ul.maxScroll));
                if (clamped != g_ul.scroll) { g_ul.scroll = clamped; InvalidateRect(hwnd, nullptr, FALSE); }
            }
            return 0;
        }
        int nid = 0, npar = 0;
        for (auto it = g_ulHot.rbegin(); it != g_ulHot.rend(); ++it) {
            if (PtInRect(&it->r, p)) { nid = it->id; npar = it->param; break; }
        }
        if (nid != g_ul.hoverId || npar != g_ul.hoverParam) {
            g_ul.hoverId = nid; g_ul.hoverParam = npar;
            InvalidateRect(hwnd, nullptr, FALSE);
        } else {
            // 复选框/滚动条悬停高亮可能变化
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_ul.mouseOn = false;
        g_ul.hoverId = 0;
        g_ul.hoverParam = 0;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p = {};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            bool hand = false;
            if (g_ul.maxScroll > 0 && g_ul.trackBot > g_ul.trackTop) {
                RECT sr = { g_ul.cardRight - 24, g_ul.trackTop - 4, g_ul.cardRight - 2, g_ul.trackBot + 4 };
                if (PtInRect(&sr, p)) hand = true;
            }
            if (!hand) {
                for (auto it = g_ulHot.rbegin(); it != g_ulHot.rend(); ++it) {
                    if (PtInRect(&it->r, p)) { hand = true; break; }
                }
            }
            if (hand) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (g_ul.maxScroll > 0 && g_ul.thumbH > 0) {
            RECT sr = { g_ul.cardRight - 24, g_ul.trackTop - 4, g_ul.cardRight - 2, g_ul.trackBot + 4 };
            if (PtInRect(&sr, p)) {
                if (p.y >= g_ul.thumbTop && p.y <= g_ul.thumbTop + g_ul.thumbH) {
                    g_ul.dragThumb = true;
                    g_ul.dragY = p.y;
                    g_ul.dragScroll = g_ul.scroll;
                    SetCapture(hwnd);
                } else {
                    const int span = g_ul.trackBot - g_ul.trackTop - g_ul.thumbH;
                    if (span > 0) {
                        const int ns = (p.y - g_ul.trackTop - g_ul.thumbH / 2) * g_ul.maxScroll / span;
                        g_ul.scroll = std::max(0, std::min(ns, g_ul.maxScroll));
                        InvalidateRect(hwnd, nullptr, FALSE);
                    }
                }
                return 0;
            }
        }
        if (g_ul.busy) return 0;
        URegion* hit = nullptr;
        for (auto it = g_ulHot.rbegin(); it != g_ulHot.rend(); ++it) {
            if (PtInRect(&it->r, p)) { hit = &(*it); break; }
        }
        if (!hit) return 0;
        if (hit->id == UIDL_GROUP) {
            ULeftToggleGroup(hit->param == 1);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else if (hit->id == UIDL_ITEM) {
            const int idx = hit->param;
            if (idx >= 0 && idx < (int)g_ul.items.size() && idx < (int)g_ul.chk.size()) {
                g_ul.chk[(size_t)idx] = !g_ul.chk[(size_t)idx];
                g_ul.status.clear();
                g_ul.lastFailed = 0;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (hit->id == UIDL_CANCEL) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
        } else if (hit->id == UIDL_CLEAN) {
            ULeftStartClean(hwnd);
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_ul.dragThumb) {
            g_ul.dragThumb = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEWHEEL: {
        if (g_ul.busy || g_ul.maxScroll <= 0) return 0;
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        const int ns = g_ul.scroll - (delta / 120) * 96;
        const int clamped = std::max(0, std::min(ns, g_ul.maxScroll));
        if (clamped != g_ul.scroll) {
            g_ul.scroll = clamped;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            if (!g_ul.busy) PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return 0;
        }
        break;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

DWORD WINAPI UResidualScanThread(LPVOID param) {
    auto* j = (UResidualJob*)param;
    if (!j->waits.empty()) {
        if (j->waits.size() <= MAXIMUM_WAIT_OBJECTS) {
            WaitForMultipleObjects((DWORD)j->waits.size(), j->waits.data(), TRUE, 10 * 60 * 1000);
        } else {
            for (HANDLE h : j->waits) if (h) WaitForSingleObject(h, 10 * 60 * 1000);
        }
    }
    for (HANDLE h : j->waits) if (h) CloseHandle(h);
    Sleep(1200);   // 给卸载程序收尾与文件句柄释放留一点时间

    auto* res = new UResidualScanResult();
    res->autoClean = j->autoClean;
    std::set<std::wstring> seen;
    for (const auto& t : j->targets) {
        // 卸载器父进程退出后可能还有临时子进程收尾：等登记表消失再判断，避免误判“未卸载”而漏扫残留
        if (UAppStillInstalled(t) && !UWaitForUninstallDone(t, UInstallDirHint(t))) { ++res->skipped; continue; }
        res->doneNames.push_back(t.name);
        const auto junk = UScanJunk(t, true);
        for (const auto& it : junk) {
            if (seen.insert(it.key).second) res->items.push_back(it);
        }
    }
    if (j->sink && IsWindow(j->sink)) {
        if (!PostMessageW(j->sink, WM_APP + 27, 0, (LPARAM)res)) delete res;
    } else {
        delete res;
    }
    delete j;
    return 0;
}

void UStartResidualScan(std::vector<UCleanTarget> targets, std::vector<HANDLE> waits, bool autoClean) {
    if (targets.empty()) {
        for (HANDLE h : waits) if (h) CloseHandle(h);
        return;
    }
    HWND sink = UEnsureResidualSink();
    if (!sink) {
        for (HANDLE h : waits) if (h) CloseHandle(h);
        UToast(L"无法创建残留扫描窗口");
        return;
    }
    auto* j = new UResidualJob();
    j->sink = sink;
    j->targets = std::move(targets);
    j->waits = std::move(waits);
    j->autoClean = autoClean;
    HANDLE th = CreateThread(nullptr, 0, UResidualScanThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        delete j;
        UToast(L"无法启动残留扫描");
    }
}

void ULeftoverHandleScan(UResidualScanResult& r) {
    if (r.items.empty()) {
        if (r.doneNames.empty()) {
            if (r.skipped > 0) UToast(L"卸载尚未完成或已取消，未扫描残留项");
        } else if (r.doneNames.size() == 1) {
            UToast(L"「" + r.doneNames[0] + L"」卸载完成，未发现残留项");
        } else {
            UToast(L"已卸载 " + std::to_wstring(r.doneNames.size()) + L" 个应用，未发现残留项");
        }
        if (g_uHwnd && IsWindow(g_uHwnd)) {
            g_uRefreshAt = GetTickCount64() + 400;
            InvalidateRect(g_uHwnd, nullptr, FALSE);
        }
        return;
    }
    std::set<std::wstring> have;
    for (const auto& it : g_ul.items) have.insert(it.key);
    bool added = false;
    for (const auto& it : r.items) {
        if (!have.insert(it.key).second) continue;
        g_ul.items.push_back(it);
        g_ul.chk.push_back(true);
        added = true;
    }
    for (const auto& nm : r.doneNames) {
        if (nm.empty()) continue;
        bool dup = false;
        for (const auto& a : g_ul.apps) if (a == nm) { dup = true; break; }
        if (!dup) g_ul.apps.push_back(nm);
    }
    if (added) {
        g_ul.attempted = false;
        g_ul.status.clear();
        g_ul.lastFailed = 0;
    }
    if (r.autoClean && !g_ul.items.empty()) g_ul.autoCleanPending = true;
    ULeftoverOpenWindow();
    if (g_ul.autoCleanPending && !g_ul.busy && g_ulHwnd && IsWindow(g_ulHwnd)) {
        g_ul.autoCleanPending = false;
        ULeftStartClean(g_ulHwnd);
    }
    if (g_uHwnd && IsWindow(g_uHwnd)) {
        g_uRefreshAt = GetTickCount64() + 300;
        InvalidateRect(g_uHwnd, nullptr, FALSE);
    }
}

void ULeftoverHandleClean(ULeftCleanResult& r) {
    g_ul.busy = false;
    g_ul.attempted = true;
    g_ul.lastRemoved = r.removed;
    g_ul.lastFailed = r.failed;
    g_ul.lastFreed = r.freed;
    const bool pendingNewBatch = g_ul.autoCleanPending;
    g_ul.autoCleanPending = false;
    std::vector<UJunkItem> keepItems;
    std::vector<bool> keepChk;
    keepItems.reserve(g_ul.items.size());
    keepChk.reserve(g_ul.items.size());
    for (size_t i = 0; i < g_ul.items.size(); ++i) {
        if (r.removedKeys.count(g_ul.items[i].key)) continue;
        keepItems.push_back(g_ul.items[i]);
        bool c = i < g_ul.chk.size() ? g_ul.chk[i] : true;
        if (r.failedKeys.count(g_ul.items[i].key)) c = true;
        keepChk.push_back(c);
    }
    g_ul.items.swap(keepItems);
    g_ul.chk.swap(keepChk);

    std::wstring msg;
    if (r.removed > 0) msg = L"已清理 " + std::to_wstring(r.removed) + L" 项残留";
    if (r.freed > 0) msg += L"，释放约 " + UBytesText(r.freed);
    if (r.failed > 0) {
        if (!msg.empty()) msg += L"；";
        msg += std::to_wstring(r.failed) + L" 项无法删除（可能正在使用或需要管理员权限）";
    }
    bool hasChecked = false;
    for (bool c : g_ul.chk) if (c) { hasChecked = true; break; }
    if (pendingNewBatch && hasChecked && g_ulHwnd && IsWindow(g_ulHwnd)) {
        // 清理期间又扫描到新一批关联残留：继续自动清理
        ULeftStartClean(g_ulHwnd);
        InvalidateRect(g_ulHwnd, nullptr, FALSE);
        return;
    }
    if (r.failed == 0) {
        if (g_ulHwnd && IsWindow(g_ulHwnd)) DestroyWindow(g_ulHwnd);
        if (!msg.empty()) {
            if (g_uHwnd && IsWindow(g_uHwnd) && IsWindowVisible(g_uHwnd)) {
                UToast(msg);
            } else {
                MessageBoxW(g_uHwnd && IsWindow(g_uHwnd) ? g_uHwnd : nullptr, msg.c_str(),
                            L"卸载残留清理", MB_OK | MB_ICONINFORMATION);
            }
        }
        if (g_uHwnd && IsWindow(g_uHwnd)) {
            g_uRefreshAt = GetTickCount64() + 300;
            InvalidateRect(g_uHwnd, nullptr, FALSE);
        }
        return;
    }
    g_ul.status = msg;
    if (g_ulHwnd && IsWindow(g_ulHwnd)) {
        InvalidateRect(g_ulHwnd, nullptr, FALSE);
        SetForegroundWindow(g_ulHwnd);
    }
    if (g_uHwnd && IsWindow(g_uHwnd)) {
        g_uRefreshAt = GetTickCount64() + 300;
        InvalidateRect(g_uHwnd, nullptr, FALSE);
    }
}

LRESULT CALLBACK UResidualSinkProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_APP + 27) {
        auto* r = (UResidualScanResult*)lp;
        if (r) { ULeftoverHandleScan(*r); delete r; }
        return 0;
    }
    if (msg == WM_APP + 28) {
        auto* r = (ULeftCleanResult*)lp;
        if (r) { ULeftoverHandleClean(*r); delete r; }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND UEnsureResidualSink() {
    if (g_uResidualSink && IsWindow(g_uResidualSink)) return g_uResidualSink;
    EnsureWindowClass(kUResidualSinkClass, UResidualSinkProc, 0);
    g_uResidualSink = CreateWindowExW(0, kUResidualSinkClass, L"", 0, 0, 0, 0, 0,
                                      HWND_MESSAGE, nullptr, GetModuleHandleW(nullptr), nullptr);
    return g_uResidualSink;
}

std::vector<int> UTargets() {
    std::vector<int> t;
    for (int ai : g_uView) {
        if (ai >= 0 && ai < (int)g_uApps.size() && g_uApps[ai].checked) t.push_back(ai);
    }
    if (t.empty() && g_uSel >= 0 && g_uSel < (int)g_uApps.size()) t.push_back(g_uSel);
    return t;
}

int UPrimaryTarget() {
    if (g_uSel >= 0 && g_uSel < (int)g_uApps.size()) return g_uSel;
    const auto t = UTargets();
    return t.empty() ? -1 : t.front();
}

void UninstallerDoUninstall() {
    const std::vector<int> targets = UTargets();
    if (targets.empty()) {
        MessageBoxW(g_uHwnd, L"请先在列表中勾选或选中要卸载的软件。", L"卸载工具", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring msg;
    if (targets.size() == 1) {
        const UApp& a = g_uApps[(size_t)targets[0]];
        if (a.isAppx)
            msg = L"确定要移除商店应用「" + a.name + L"」吗？\n\n将调用系统移除该应用包（Remove-AppxPackage），完成后自动清除关联数据目录与快捷方式。";
        else if (a.cat == 3)
            msg = L"确定要清理残留项「" + a.name + L"」吗？\n\n该软件没有可用的卸载程序，将删除它在控制面板中的注册表登记，并自动清除其余关联的文件、注册表项与快捷方式（注册表删除前自动备份）。";
        else
            msg = L"确定要卸载「" + a.name + L"」吗？\n\n将启动软件自带的卸载程序，请按提示完成卸载。\n\n卸载完成后会自动扫描并清除该软件关联的残留文件、注册表项、开机启动项、服务与快捷方式（注册表删除前自动备份）。";
    } else {
        msg = L"确定要卸载选中的 " + std::to_wstring(targets.size()) + L" 个软件吗？\n\n";
        for (size_t i = 0; i < targets.size() && i < 6; ++i) {
            if (i) msg += L"\n";
            msg += L"· " + g_uApps[(size_t)targets[i]].name;
        }
        if (targets.size() > 6) msg += L"\n… 等共 " + std::to_wstring(targets.size()) + L" 个";
        msg += L"\n\n将依次启动它们自带的卸载程序；没有卸载程序的将清理其注册表登记。卸载完成后会自动扫描并清除每个软件的关联残留垃圾。";
    }
    if (MessageBoxW(g_uHwnd, msg.c_str(), L"卸载软件", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;

    std::vector<std::wstring> appxFulls, failed;
    std::vector<UCleanTarget> waitTargets, immediateTargets, appxTargets;
    std::vector<HANDLE> waitHandles;
    int launched = 0, regCleaned = 0;
    for (int ai : targets) {
        UApp& a = g_uApps[(size_t)ai];
        a.checked = false;
        const UCleanTarget ct = UMakeCleanTarget(a);
        if (a.isAppx) { appxFulls.push_back(a.appxFull); appxTargets.push_back(ct); continue; }
        const std::wstring cmd = !a.uninstall.empty() ? a.uninstall : a.quietUninstall;
        // 残留项 / 没有卸载命令：清理注册表登记，并继续清理其文件和残留
        if (a.cat == 3 || cmd.empty()) {
            if (a.regRoot && RegDeleteTreeW(a.regRoot, a.regSub.c_str()) == ERROR_SUCCESS) ++regCleaned;
            immediateTargets.push_back(ct);
            continue;
        }
        DWORD err = 0;
        HANDLE proc = nullptr;
        const int r = RunUninstallCommand(g_uHwnd, cmd, a.bits, &err, &proc);
        if (r == U_RUN_OK) {
            ++launched;
            if (proc) { waitTargets.push_back(ct); waitHandles.push_back(proc); }
            else immediateTargets.push_back(ct);
            continue;
        }
        if (r == U_RUN_CANCELLED) break;      // 用户取消了 UAC：后面的不再弹
        failed.push_back(L"· " + a.name + L"（" + UErrCodeText(err) + L"）");
    }
    if (!appxFulls.empty()) {
        g_uPendingAppxClean = appxTargets;
        UStartAppxUninstall(appxFulls);
    }
    if (!waitTargets.empty()) UStartResidualScan(std::move(waitTargets), std::move(waitHandles));
    if (!immediateTargets.empty()) UStartResidualScan(std::move(immediateTargets), {});
    if (launched > 0 || regCleaned > 0 || !appxFulls.empty()) {
        std::wstring m;
        if (launched > 0) m = L"已启动 " + std::to_wstring(launched) + L" 个卸载程序";
        if (regCleaned > 0) m += (m.empty() ? L"" : L"，") + std::wstring(L"已清理 ") + std::to_wstring(regCleaned) + L" 项注册表登记";
        if (!appxFulls.empty()) m += (m.empty() ? L"" : L"，") + std::wstring(L"正在移除 ") + std::to_wstring(appxFulls.size()) + L" 个商店应用";
        UToast(m + L"，完成后将自动清理关联垃圾");
        g_uRefreshAt = GetTickCount64() + 2500;
    }
    if (!failed.empty()) {
        std::wstring fm = L"以下软件的卸载程序没能启动：\n\n";
        for (size_t i = 0; i < failed.size() && i < 8; ++i) fm += failed[i] + L"\n";
        if (failed.size() > 8) fm += L"… 等共 " + std::to_wstring(failed.size()) + L" 个\n";
        fm += L"\n请选中该软件，点工具栏「复制卸载命令」，粘贴到「运行」里手动卸载。";
        MessageBoxW(g_uHwnd, fm.c_str(), L"卸载失败", MB_OK | MB_ICONWARNING);
    }
}

// ---------------------------------------------------------------- 工具栏动作
std::wstring UFindExe(const UApp& a) {
    int dummy = 0;
    const std::wstring ic = UStripCommaPath(a.iconPath, dummy);
    std::wstring cand = ic;
    if (!cand.empty()) {
        wchar_t ex[MAX_PATH * 2] = {};
        if (ExpandEnvironmentStringsW(cand.c_str(), ex, MAX_PATH * 2) > 0) cand = ex;
        if (PathExists(cand) && LowerStr(cand).find(L".exe") != std::wstring::npos) return cand;
    }
    if (!a.uninstall.empty()) {
        const std::wstring e = UCmdExe(a.uninstall, a.bits);
        if (PathExists(e) && LowerStr(FileBaseName(e)).find(L"unins") == std::wstring::npos) return e;
    }
    // 安装目录里找主程序（排除卸载器/安装器/更新器，取体积最大的 exe）
    std::wstring dir = a.installLoc;
    if (dir.empty() && !a.uninstall.empty()) {
        const std::wstring e = UCmdExe(a.uninstall, a.bits);
        const size_t p = e.find_last_of(L"\\/");
        if (p != std::wstring::npos) dir = e.substr(0, p);
    }
    if (!dir.empty() && PathExists(dir)) {
        WIN32_FIND_DATAW fd = {};
        HANDLE h = FindFirstFileW((dir + L"\\*.exe").c_str(), &fd);
        std::wstring best;
        unsigned long long bestSize = 0;
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring low = LowerStr(fd.cFileName);
                if (low.find(L"unins") != std::wstring::npos || low.find(L"uninst") != std::wstring::npos ||
                    low.find(L"setup") != std::wstring::npos || low.find(L"update") != std::wstring::npos ||
                    low.find(L"crash") != std::wstring::npos) continue;
                ULARGE_INTEGER sz = {};
                sz.LowPart = fd.nFileSizeLow;
                sz.HighPart = fd.nFileSizeHigh;
                if (sz.QuadPart > bestSize) { bestSize = sz.QuadPart; best = dir + L"\\" + fd.cFileName; }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (!best.empty()) return best;
    }
    return L"";
}

std::wstring USafeFileName(std::wstring s) {
    for (auto& ch : s) {
        if (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' || ch == L'?' || ch == L'"' ||
            ch == L'<' || ch == L'>' || ch == L'|') ch = L'_';
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();
    return s.empty() ? L"快捷方式" : s;
}

void UninstallerSendToDesktop() {
    const int ai = UPrimaryTarget();
    if (ai < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中一个软件。", L"发送到桌面", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const UApp& a = g_uApps[(size_t)ai];
    const std::wstring exe = UFindExe(a);
    if (exe.empty()) {
        MessageBoxW(g_uHwnd, L"未找到该软件的可执行文件，无法创建桌面快捷方式。", L"发送到桌面", MB_OK | MB_ICONINFORMATION);
        return;
    }
    wchar_t desk[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, desk))) {
        UToast(L"未找到桌面目录");
        return;
    }
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    IShellLinkW* sl = nullptr;
    bool ok = false;
    if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&sl))) {
        sl->SetPath(exe.c_str());
        const size_t p = exe.find_last_of(L"\\/");
        const std::wstring dir = (p == std::wstring::npos) ? L"" : exe.substr(0, p);
        if (!dir.empty()) sl->SetWorkingDirectory(dir.c_str());
        sl->SetDescription(a.name.c_str());
        IPersistFile* pf = nullptr;
        if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf))) {
            const std::wstring lnk = std::wstring(desk) + L"\\" + USafeFileName(a.name) + L".lnk";
            ok = SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
            pf->Release();
        }
        sl->Release();
    }
    UToast(ok ? (L"已发送快捷方式到桌面：" + a.name) : L"创建桌面快捷方式失败");
}

void UninstallerOpenLocation() {
    const int ai = UPrimaryTarget();
    if (ai < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中一个软件。", L"打开安装目录", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const UApp& a = g_uApps[(size_t)ai];
    if (!a.installLoc.empty() && PathExists(a.installLoc)) {
        ShellExecuteW(g_uHwnd, L"open", a.installLoc.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    const std::wstring exe = UFindExe(a);
    if (!exe.empty()) {
        ShellExecuteW(g_uHwnd, L"open", L"explorer.exe", (L"/select,\"" + exe + L"\"").c_str(), nullptr, SW_SHOWNORMAL);
        return;
    }
    UToast(L"该软件没有登记安装目录");
}

std::wstring UCommandOf(const UApp& a) {
    if (a.isAppx) return L"Get-AppxPackage -Package '" + a.appxFull + L"' | Remove-AppxPackage";
    std::wstring cmd = !a.uninstall.empty() ? a.uninstall : a.quietUninstall;
    return cmd;
}

void UninstallerCopyCommand() {
    const int ai = UPrimaryTarget();
    if (ai < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中一个软件。", L"复制卸载命令", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const std::wstring cmd = UCommandOf(g_uApps[(size_t)ai]);
    if (cmd.empty()) {
        UToast(L"该软件没有登记卸载命令");
        return;
    }
    if (OpenClipboard(g_uHwnd)) {
        EmptyClipboard();
        const size_t bytes = (cmd.size() + 1) * sizeof(wchar_t);
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (h) {
            void* p = GlobalLock(h);
            if (p) { memcpy(p, cmd.c_str(), bytes); GlobalUnlock(h); }
            SetClipboardData(CF_UNICODETEXT, h);
        }
        CloseClipboard();
        UToast(L"已复制卸载命令");
    }
}

std::wstring UCsvField(const std::wstring& s) {
    if (s.find_first_of(L",\"\r\n") == std::wstring::npos) return s;
    std::wstring o = L"\"";
    for (wchar_t ch : s) { if (ch == L'"') o += L"\"\""; else o += ch; }
    o += L"\"";
    return o;
}

void UninstallerExportList() {
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t file[MAX_PATH] = {};
    swprintf_s(file, L"软件清单_%04d%02d%02d.csv", st.wYear, st.wMonth, st.wDay);
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_uHwnd;
    ofn.lpstrFilter = L"CSV 清单 (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"csv";
    ofn.lpstrTitle = L"导出软件清单";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetSaveFileNameW(&ofn)) return;
    std::wstring out = L"软件名称,大小,版本,发行商,安装日期,类型,安装位置,卸载命令\r\n";
    for (int ai : g_uView) {
        const UApp& a = g_uApps[(size_t)ai];
        out += UCsvField(a.name) + L"," + UCsvField(a.sizeText) + L"," + UCsvField(a.version) + L"," +
               UCsvField(a.publisher) + L"," + UCsvField(a.date) + L"," + UCsvField(UTypeText(a)) + L"," +
               UCsvField(a.installLoc) + L"," + UCsvField(UCommandOf(a)) + L"\r\n";
    }
    if (WriteUtf8Bom(file, out)) UToast(L"已导出 " + std::to_wstring(g_uView.size()) + L" 个软件到清单文件");
    else UToast(L"导出失败：无法写入文件");
}

// ---------------------------------------------------------------- 垃圾清理 / 强制卸载 / 扩展工具
void UninstallerDoJunkClean() {
    const std::vector<int> targets = UTargets();
    std::vector<int> use;
    if (targets.empty()) {
        for (int i = 0; i < (int)g_uApps.size(); ++i)
            if (g_uApps[(size_t)i].cat == 3) use.push_back(i);
    } else {
        bool active = false;
        for (int ai : targets) {
            if (g_uApps[(size_t)ai].cat == 3) use.push_back(ai);
            else active = true;
        }
        if (use.empty() && active) {
            MessageBoxW(g_uHwnd,
                L"选中的软件仍在已安装列表中，不能当作卸载残留清理。\n\n"
                L"请先点击「卸载」；卸载完成后会自动扫描并清除关联残留。\n"
                L"如果列表中有「残留项」，也可以勾选残留项后再点「垃圾清理」。",
                L"垃圾清理", MB_OK | MB_ICONINFORMATION);
            return;
        }
    }
    if (use.empty()) {
        MessageBoxW(g_uHwnd, L"没有发现可清理的卸载残留。", L"垃圾清理", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::vector<UCleanTarget> cts;
    cts.reserve(use.size());
    for (int ai : use) cts.push_back(UMakeCleanTarget(g_uApps[(size_t)ai]));
    auto all = std::make_shared<std::vector<UJunkItem>>();
    URunBusyTask(L"正在扫描卸载残留，请稍候…",
        [cts, all]() {
            for (const auto& ct : cts) {
                const auto junk = UScanJunk(ct, true);
                all->insert(all->end(), junk.begin(), junk.end());
            }
        },
        [all]() {
            if (all->empty()) {
                MessageBoxW(g_uHwnd, L"没有发现这些项目对应的残留文件或注册表垃圾。", L"垃圾清理", MB_OK | MB_ICONINFORMATION);
                return;
            }
            ULONGLONG total = 0;
            std::wstring msg = L"发现 " + std::to_wstring(all->size()) + L" 项卸载残留垃圾";
            for (const auto& it : *all) total += it.bytes;
            if (total > 0) msg += L"（约 " + UBytesText(total) + L"）";
            msg += L"，是否立即清理？\n\n";
            for (size_t i = 0; i < all->size() && i < 10; ++i) msg += L"· " + (*all)[i].path + L"\n";
            if (all->size() > 10) msg += L"… 等共 " + std::to_wstring(all->size()) + L" 项\n";
            if (MessageBoxW(g_uHwnd, msg.c_str(), L"垃圾清理", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
                UToast(L"已取消清理");
                return;
            }
            auto res = std::make_shared<UCleanResult>();
            URunBusyTask(L"正在清理残留文件与注册表项，请稍候…",
                [all, res]() { *res = UDeleteJunkList(*all); },
                [res]() {
                    const std::wstring rep = UFormatCleanReport(L"垃圾清理：", *res);
                    UToast(res->removed > 0 ? L"垃圾清理完成" : L"没有清理到任何项目");
                    MessageBoxW(g_uHwnd, rep.c_str(), L"垃圾清理", MB_OK | (res->failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
                    UninstallerScan();
                });
        });
}

void UninstallerDoForceUninstall() {
    const std::vector<int> targets = UTargets();
    if (targets.empty()) {
        MessageBoxW(g_uHwnd, L"请先在列表中勾选或选中要强制卸载的软件。", L"强制卸载", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring msg = L"强制卸载将跳过软件自带的卸载程序，直接删除：\n\n"
                       L"· 安装目录与 AppData / ProgramData 残留\n"
                       L"· 卸载登记表与 Software 下相关注册表项\n"
                       L"· 桌面与开始菜单快捷方式\n\n";
    if (targets.size() == 1) msg += L"目标：「" + g_uApps[(size_t)targets.front()].name + L"」\n\n";
    else msg += L"将处理选中的 " + std::to_wstring(targets.size()) + L" 个软件。\n\n";
    msg += L"删除注册表项前会自动备份到「备份项目管理」。确定继续吗？";
    if (MessageBoxW(g_uHwnd, msg.c_str(), L"强制卸载", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;

    std::vector<UCleanTarget> cts;
    cts.reserve(targets.size());
    for (int ai : targets) {
        UApp& a = g_uApps[(size_t)ai];
        a.checked = false;
        cts.push_back(UMakeCleanTarget(a));
    }
    struct UForceResult {
        UCleanResult all;
        std::vector<std::wstring> appxFulls;
        std::vector<UCleanTarget> appxTargets;
    };
    auto res = std::make_shared<UForceResult>();
    // 备份注册表（reg.exe 最长等 15s）、递归统计目录大小、删除文件全部放后台线程，界面保持可响应
    URunBusyTask(L"正在强制卸载并清理残留，请稍候…",
        [cts, res]() {
            for (const auto& ct : cts) {
                if (ct.isAppx) { res->appxFulls.push_back(ct.appxFull); res->appxTargets.push_back(ct); continue; }
                if (ct.regRoot && !ct.regSub.empty()) UBackupRegKey(ct.regRoot, ct.regSub, ct.name);
                const auto junk = UScanJunk(ct, true);
                const UCleanResult r = UDeleteJunkList(junk);
                res->all.removed += r.removed;
                res->all.failed += r.failed;
                res->all.freed += r.freed;
                res->all.names.insert(res->all.names.end(), r.names.begin(), r.names.end());
            }
        },
        [res]() {
            if (!res->appxFulls.empty()) {
                g_uPendingAppxClean = res->appxTargets;
                UStartAppxUninstall(res->appxFulls);
            }
            std::wstring rep = UFormatCleanReport(L"强制卸载：", res->all);
            if (!res->appxFulls.empty()) {
                if (!rep.empty()) rep += L"\n\n";
                rep += L"已开始移除 " + std::to_wstring(res->appxFulls.size()) + L" 个商店应用，完成后会自动清理关联残留。";
            }
            if (rep.empty()) rep = L"没有找到可清理的文件或注册表项。";
            UToast(L"强制卸载完成");
            MessageBoxW(g_uHwnd, rep.c_str(), L"强制卸载", MB_OK | (res->all.failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
            UninstallerScan();
        });
}

void UninstallerDoRegistryClean() {
    struct RegItem { HKEY root = nullptr; std::wstring sub, label; };
    std::vector<RegItem> items;
    for (const auto& a : g_uApps) {
        if (a.cat != 3 || !a.regRoot || a.regSub.empty()) continue;
        HKEY h = nullptr;
        if (RegOpenKeyExW(a.regRoot, a.regSub.c_str(), 0, KEY_READ, &h) != ERROR_SUCCESS) continue;
        RegCloseKey(h);
        items.push_back({ a.regRoot, a.regSub, a.name });
    }
    if (items.empty()) {
        MessageBoxW(g_uHwnd, L"没有发现失效的卸载登记表残留。", L"注册表清理", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring msg = L"发现 " + std::to_wstring(items.size()) + L" 项失效的软件卸载登记表，是否备份后清理？\n\n";
    for (size_t i = 0; i < items.size() && i < 10; ++i) msg += L"· " + items[i].label + L"\n";
    if (items.size() > 10) msg += L"… 等共 " + std::to_wstring(items.size()) + L" 项\n";
    if (MessageBoxW(g_uHwnd, msg.c_str(), L"注册表清理", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    auto r = std::make_shared<UCleanResult>();
    URunBusyTask(L"正在备份并清理注册表残留，请稍候…",
        [items, r]() {
            for (const auto& it : items) {
                UBackupRegKey(it.root, it.sub, it.label);
                UJunkItem j;
                j.reg = true; j.root = it.root; j.sub = it.sub; j.path = L"注册表 " + it.sub;
                if (UDeleteJunkItem(j)) { ++r->removed; r->names.push_back(j.path); }
                else ++r->failed;
            }
        },
        [r]() {
            const std::wstring rep = UFormatCleanReport(L"注册表清理：", *r);
            UToast(L"注册表清理完成");
            MessageBoxW(g_uHwnd, rep.c_str(), L"注册表清理",
                        MB_OK | (r->failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
            UninstallerScan();
        });
}

ULONGLONG UFileTimeVal(const FILETIME& ft) {
    return ((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}

void UScanOldTempFiles(const std::wstring& dir, ULONGLONG cutoff, int depth,
                       std::vector<UJunkItem>& out, std::set<std::wstring>& seen, int& budget) {
    if (depth > 5 || budget <= 0) return;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (--budget <= 0) break;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        const std::wstring low = LowerStr(fd.cFileName);
        if (low.rfind(L"wm_uninst_", 0) == 0 || low.rfind(L"wm_drive_", 0) == 0) continue;
        const std::wstring child = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            UScanOldTempFiles(child, cutoff, depth + 1, out, seen, budget);
        } else if (UFileTimeVal(fd.ftLastWriteTime) < cutoff) {
            const std::wstring key = LowerStr(child);
            if (seen.insert(key).second) {
                UJunkItem it;
                it.path = child; it.key = key;
                it.bytes = ((ULONGLONG)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                out.push_back(it);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void UninstallerDoJunkFilesClean() {
    FILETIME nowFt = {};
    GetSystemTimeAsFileTime(&nowFt);
    const ULONGLONG now = UFileTimeVal(nowFt);
    const ULONGLONG cutoff = now > 24ULL * 3600ULL * 10000000ULL ? now - 24ULL * 3600ULL * 10000000ULL : 0;
    auto files = std::make_shared<std::vector<UJunkItem>>();
    auto res = std::make_shared<UCleanResult>();
    URunBusyTask(L"正在扫描临时目录…",
        [files, cutoff]() {
            std::set<std::wstring> seen;
            int budget = 20000;
            const std::wstring t1 = UEnvExpand(L"%TEMP%");
            const std::wstring t2 = UEnvExpand(L"%SystemRoot%\\Temp");
            if (!t1.empty()) UScanOldTempFiles(t1, cutoff, 0, *files, seen, budget);
            if (!t2.empty() && LowerStr(t2) != LowerStr(t1)) UScanOldTempFiles(t2, cutoff, 0, *files, seen, budget);
        },
        [files, res]() {
            if (files->empty()) {
                MessageBoxW(g_uHwnd, L"系统临时目录中没有发现 24 小时前的垃圾文件。", L"垃圾文件清理", MB_OK | MB_ICONINFORMATION);
                return;
            }
            ULONGLONG total = 0;
            for (const auto& f : *files) total += f.bytes;
            std::wstring msg = L"发现 " + std::to_wstring(files->size()) + L" 个临时垃圾文件";
            if (total > 0) msg += L"（约 " + UBytesText(total) + L"）";
            msg += L"，是否立即删除？\n\n将清理用户临时目录与 Windows\\Temp 中 24 小时前的文件（正在使用的文件会自动跳过）。";
            if (MessageBoxW(g_uHwnd, msg.c_str(), L"垃圾文件清理", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
            URunBusyTask(L"正在删除临时垃圾文件…",
                [files, res]() {
                    for (const auto& it : *files) {
                        SetFileAttributesW(it.path.c_str(), FILE_ATTRIBUTE_NORMAL);
                        if (DeleteFileW(it.path.c_str()) || GetFileAttributesW(it.path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                            ++res->removed; res->freed += it.bytes;
                        } else {
                            ++res->failed;
                        }
                    }
                },
                [res]() {
                    std::wstring rep = L"垃圾文件清理：已删除 " + std::to_wstring(res->removed) + L" 个文件";
                    if (res->freed > 0) rep += L"，释放约 " + UBytesText(res->freed);
                    if (res->failed > 0) rep += L"；" + std::to_wstring(res->failed) + L" 个文件正在使用或无权限，已跳过";
                    UToast(L"垃圾文件清理完成");
                    MessageBoxW(g_uHwnd, rep.c_str(), L"垃圾文件清理", MB_OK | (res->failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
                });
        });
}

void UCollectSubDirs(const std::wstring& dir, int depth, std::vector<std::wstring>& out) {
    if (depth > 5 || out.size() >= 600) return;
    const auto ents = UListDir(dir);
    for (const auto& e : ents) {
        if (!e.dir || out.size() >= 600) continue;
        const DWORD attr = GetFileAttributesW(e.path.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || (attr & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM))) continue;
        out.push_back(e.path);
        UCollectSubDirs(e.path, depth + 1, out);
    }
}

void UninstallerDoEmptyDirsClean() {
    auto dirs = std::make_shared<std::vector<std::wstring>>();
    auto empty = std::make_shared<std::vector<std::wstring>>();
    auto removed = std::make_shared<int>(0);
    URunBusyTask(L"正在检查空文件夹…",
        [dirs, empty]() {
            const std::wstring user = UEnvExpand(L"%USERPROFILE%");
            const wchar_t* sub[] = { L"Desktop", L"Documents", L"Downloads", L"Pictures", L"Music", L"Videos" };
            for (const wchar_t* s : sub) {
                const std::wstring p = user + L"\\" + s;
                if (PathExists(p)) UCollectSubDirs(p, 0, *dirs);
            }
            for (const auto& d : *dirs) {
                if (UListDir(d).empty()) empty->push_back(d);
            }
        },
        [dirs, empty, removed]() {
            if (dirs->empty()) {
                MessageBoxW(g_uHwnd, L"用户文件夹中没有可检查的子文件夹。", L"空文件夹清理", MB_OK | MB_ICONINFORMATION);
                return;
            }
            if (empty->empty()) {
                MessageBoxW(g_uHwnd, L"没有发现空文件夹。", L"空文件夹清理", MB_OK | MB_ICONINFORMATION);
                return;
            }
            std::wstring msg = L"发现 " + std::to_wstring(empty->size()) + L" 个空文件夹（桌面 / 文档 / 下载 / 图片 / 音乐 / 视频），是否删除？\n\n";
            for (size_t i = 0; i < empty->size() && i < 8; ++i) msg += L"· " + (*empty)[i] + L"\n";
            if (empty->size() > 8) msg += L"… 等共 " + std::to_wstring(empty->size()) + L" 个";
            if (MessageBoxW(g_uHwnd, msg.c_str(), L"空文件夹清理", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
            URunBusyTask(L"正在删除空文件夹…",
                [dirs, removed]() {
                    // 多轮删除，父目录在子目录删除后也能被清掉
                    for (int pass = 0; pass < 4; ++pass) {
                        bool changed = false;
                        for (const auto& d : *dirs) {
                            if (!PathExists(d) || !UListDir(d).empty()) continue;
                            if (RemoveDirectoryW(d.c_str())) { ++*removed; changed = true; }
                        }
                        if (!changed) break;
                    }
                },
                [removed]() {
                    UToast(L"已删除 " + std::to_wstring(*removed) + L" 个空文件夹");
                    MessageBoxW(g_uHwnd, (L"空文件夹清理：已删除 " + std::to_wstring(*removed) + L" 个空文件夹。").c_str(),
                                L"空文件夹清理", MB_OK | MB_ICONINFORMATION);
                });
        });
}

bool UResolveShortcutTarget(const std::wstring& lnk, std::wstring& target, bool& hasTarget) {
    target.clear();
    hasTarget = false;
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&sl))) return false;
    IPersistFile* pf = nullptr;
    bool ok = false;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf))) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 2] = {};
            if (SUCCEEDED(sl->GetPath(buf, MAX_PATH * 2, nullptr, 0)) && buf[0]) {
                target = UEnvExpand(buf);
                hasTarget = true;
                ok = true;
            } else {
                // 没有文件系统目标（例如 UWP 的 shell:AppsFolder 快捷方式）：视为有效，不删除
                hasTarget = false;
                ok = true;
            }
        }
        pf->Release();
    }
    sl->Release();
    return ok;
}

void UScanBrokenShortcuts(const std::wstring& dir, int depth, std::vector<std::wstring>& out) {
    if (depth > 3 || out.size() >= 500) return;
    const auto ents = UListDir(dir);
    for (const auto& e : ents) {
        if (out.size() >= 500) break;
        if (e.dir) {
            if (depth < 2) UScanBrokenShortcuts(e.path, depth + 1, out);
            continue;
        }
        const std::wstring low = LowerStr(e.name);
        if (low.size() <= 4 || low.compare(low.size() - 4, 4, L".lnk") != 0) continue;
        std::wstring target;
        bool hasTarget = false;
        if (!UResolveShortcutTarget(e.path, target, hasTarget)) continue;
        if (hasTarget && !PathExists(target)) out.push_back(e.path);
    }
}

void UninstallerDoFixShortcuts() {
    auto broken = std::make_shared<std::vector<std::wstring>>();
    auto removed = std::make_shared<int>(0);
    URunBusyTask(L"正在检查失效的快捷方式…",
        [broken]() {
            const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            wchar_t desk[MAX_PATH] = {}, pubDesk[MAX_PATH] = {};
            if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) == S_OK) UScanBrokenShortcuts(desk, 0, *broken);
            if (SHGetFolderPathW(nullptr, CSIDL_COMMON_DESKTOPDIRECTORY, nullptr, 0, pubDesk) == S_OK) UScanBrokenShortcuts(pubDesk, 0, *broken);
            UScanBrokenShortcuts(UEnvExpand(L"%APPDATA%\\Microsoft\\Windows\\Start Menu\\Programs"), 0, *broken);
            UScanBrokenShortcuts(UEnvExpand(L"%ProgramData%\\Microsoft\\Windows\\Start Menu\\Programs"), 0, *broken);
            if (SUCCEEDED(co)) CoUninitialize();
        },
        [broken, removed]() {
            if (broken->empty()) {
                MessageBoxW(g_uHwnd, L"没有发现目标已失效的快捷方式。", L"修复快捷方式", MB_OK | MB_ICONINFORMATION);
                return;
            }
            std::wstring msg = L"发现 " + std::to_wstring(broken->size()) + L" 个失效快捷方式（指向的文件已不存在），是否删除？\n\n";
            for (size_t i = 0; i < broken->size() && i < 10; ++i) msg += L"· " + (*broken)[i] + L"\n";
            if (broken->size() > 10) msg += L"… 等共 " + std::to_wstring(broken->size()) + L" 个";
            if (MessageBoxW(g_uHwnd, msg.c_str(), L"修复快捷方式", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
            for (const auto& p : *broken) if (DeleteFileW(p.c_str())) ++*removed;
            UToast(L"已清理 " + std::to_wstring(*removed) + L" 个失效快捷方式");
            MessageBoxW(g_uHwnd, (L"已删除 " + std::to_wstring(*removed) + L" 个失效快捷方式。").c_str(),
                        L"修复快捷方式", MB_OK | MB_ICONINFORMATION);
        });
}

void UninstallerDoShredFiles() {
    std::vector<wchar_t> buf(65536, 0);
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_uHwnd;
    ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = L"选择要粉碎的文件（可多选）";
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (!GetOpenFileNameW(&ofn)) return;
    std::vector<std::wstring> files;
    const wchar_t* p = buf.data();
    const std::wstring first = p;
    p += first.size() + 1;
    if (*p) {
        while (*p) {
            const std::wstring fn = p;
            files.push_back(first + L"\\" + fn);
            p += fn.size() + 1;
        }
    } else {
        files.push_back(first);
    }
    if (files.empty()) return;
    std::wstring msg = L"将用随机数据覆盖后永久删除选中的 " + std::to_wstring(files.size()) + L" 个文件，无法恢复。\n\n确定继续吗？";
    if (MessageBoxW(g_uHwnd, msg.c_str(), L"文件粉碎", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    auto filesPtr = std::make_shared<std::vector<std::wstring>>(files);
    auto done = std::make_shared<int>(0), failed = std::make_shared<int>(0);
    URunBusyTask(L"正在粉碎文件…",
        [filesPtr, done, failed]() {
            unsigned char chunk[65536];
            unsigned int seed = (unsigned int)(GetTickCount64() ^ 0x9E3779B9u);
            for (const auto& f : *filesPtr) {
                HANDLE h = CreateFileW(f.c_str(), GENERIC_WRITE | GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h == INVALID_HANDLE_VALUE) { ++*failed; continue; }
                LARGE_INTEGER sz = {};
                bool ok = GetFileSizeEx(h, &sz) != FALSE;
                LONGLONG left = ok ? sz.QuadPart : 0;
                DWORD written = 0;
                while (ok && left > 0) {
                    const DWORD n = (DWORD)std::min<LONGLONG>(left, (LONGLONG)sizeof(chunk));
                    for (DWORD i = 0; i < n; ++i) {
                        seed ^= seed << 13; seed ^= seed >> 17; seed ^= seed << 5;
                        chunk[i] = (unsigned char)(seed & 0xFF);
                    }
                    if (!WriteFile(h, chunk, n, &written, nullptr) || written != n) { ok = false; break; }
                    left -= n;
                }
                if (ok) { FlushFileBuffers(h); ok = SetFilePointerEx(h, {}, nullptr, FILE_BEGIN) != FALSE && SetEndOfFile(h) != FALSE; }
                CloseHandle(h);
                if (ok && DeleteFileW(f.c_str())) ++*done;
                else ++*failed;
            }
        },
        [done, failed]() {
            UToast(L"文件粉碎完成");
            std::wstring rep = L"已粉碎并删除 " + std::to_wstring(*done) + L" 个文件";
            if (*failed > 0) rep += L"，" + std::to_wstring(*failed) + L" 个文件失败（只读/占用/无权限）";
            MessageBoxW(g_uHwnd, rep.c_str(), L"文件粉碎", MB_OK | (*failed > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
        });
}

void UShellOpen(const std::wstring& file, const std::wstring& args = L"") {
    ShellExecuteW(nullptr, L"open", file.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL);
}

void UninstallerOpenHotfixManager() {
    const std::wstring ps = DPowerShellExe();
    const std::wstring args = L"-NoProfile -Command \"Get-HotFix | Sort-Object InstalledOn -Descending | Select-Object HotFixID,Description,InstalledBy,InstalledOn | Out-GridView -Title '系统补丁更新管理'\"";
    ShellExecuteW(nullptr, L"open", ps.c_str(), args.c_str(), nullptr, SW_SHOWNORMAL);
}

struct UExtItem {
    std::wstring browser, id, name, path;
};

struct UShellMenuItem {
    HKEY root = nullptr;
    std::wstring rootName, base, keyName, label, sub;
};

void UCollectBrowserExtensions(std::vector<UExtItem>& out) {
    auto scan = [&](const wchar_t* browser, const std::wstring& userDataDir) {
        std::vector<std::wstring> profiles;
        const std::wstring def = userDataDir + L"\\Default";
        if (GetFileAttributesW(def.c_str()) != INVALID_FILE_ATTRIBUTES) profiles.push_back(def);
        for (const auto& e : UListDir(userDataDir)) {
            if (!e.dir) continue;
            if (e.name.rfind(L"Profile ", 0) == 0 || e.name == L"Guest Profile") profiles.push_back(e.path);
        }
        for (const auto& prof : profiles) {
            const std::wstring extRoot = prof + L"\\Extensions";
            for (const auto& ext : UListDir(extRoot)) {
                if (!ext.dir || out.size() >= 300) continue;
                std::wstring manifest;
                for (const auto& ver : UListDir(ext.path)) {
                    const std::wstring cand = ver.path + L"\\manifest.json";
                    if (PathExists(cand)) { manifest = cand; break; }
                }
                if (manifest.empty()) continue;
                std::wstring name = ext.name;
                const std::wstring txt = WholeFile(manifest);
                size_t p = txt.find(L"\"name\"");
                if (p != std::wstring::npos) {
                    p = txt.find(L':', p + 6);
                    if (p != std::wstring::npos) {
                        p = txt.find(L'"', p + 1);
                        if (p != std::wstring::npos) {
                            const size_t e = txt.find(L'"', p + 1);
                            if (e != std::wstring::npos && e > p + 1) name = txt.substr(p + 1, e - p - 1);
                        }
                    }
                }
                if (name.empty() || name.rfind(L"__MSG_", 0) == 0) name = ext.name;
                // 兼容 \uXXXX 转义较少见的扩展名：直接保留可读部分
                if (name.find(L"\\u") != std::wstring::npos) name = ext.name;
                out.push_back({ browser, ext.name, name, ext.path });
            }
        }
    };
    scan(L"Chrome", UEnvExpand(L"%LOCALAPPDATA%\\Google\\Chrome\\User Data"));
    scan(L"Edge", UEnvExpand(L"%LOCALAPPDATA%\\Microsoft\\Edge\\User Data"));
}

bool URegKeyExists(HKEY root, const std::wstring& sub) {
    HKEY h = nullptr;
    const LONG r = RegOpenKeyExW(root, sub.c_str(), 0, KEY_READ, &h);
    if (r == ERROR_SUCCESS) { RegCloseKey(h); return true; }
    return r != ERROR_FILE_NOT_FOUND && r != ERROR_PATH_NOT_FOUND;
}

void UCollectShellMenus(std::vector<UShellMenuItem>& out) {
    struct RootDef { HKEY root; const wchar_t* name; };
    static const RootDef roots[] = {
        { HKEY_CURRENT_USER, L"HKCU" },
        { HKEY_LOCAL_MACHINE, L"HKLM" },
    };
    static const wchar_t* bases[] = {
        L"Software\\Classes\\*\\shell",
        L"Software\\Classes\\Directory\\shell",
        L"Software\\Classes\\Directory\\Background\\shell",
        L"Software\\Classes\\Folder\\shell",
    };
    static const wchar_t* skipKeys[] = {
        L"find", L"removeproperties", L"pintohomefile",
        L"UpdateEncryptionSettingsWork", L"UpdateEncryptionSettings",
    };
    for (const auto& rd : roots) {
        for (const wchar_t* base : bases) {
            HKEY h = nullptr;
            if (RegOpenKeyExW(rd.root, base, 0, KEY_READ, &h) != ERROR_SUCCESS) continue;
            for (DWORD i = 0; ; ++i) {
                wchar_t nm[256] = {};
                DWORD len = 255;
                const LONG r = RegEnumKeyExW(h, i, nm, &len, nullptr, nullptr, nullptr, nullptr);
                if (r != ERROR_SUCCESS || out.size() >= 300) break;
                bool skip = (_wcsnicmp(nm, L"shell32.dll", 11) == 0);
                for (const wchar_t* sk : skipKeys) if (_wcsicmp(nm, sk) == 0) skip = true;
                std::wstring label;
                HKEY ch = nullptr;
                if (RegOpenKeyExW(h, nm, 0, KEY_READ, &ch) == ERROR_SUCCESS) {
                    RegQueryStr(ch, nullptr, label);
                    RegCloseKey(ch);
                }
                if (label.empty()) label = nm;
                if (label.rfind(L"shell32.dll", 0) == 0) skip = true;
                if (skip) continue;
                UShellMenuItem it;
                it.root = rd.root;
                it.rootName = rd.name;
                it.base = base;
                it.keyName = nm;
                it.label = label;
                it.sub = std::wstring(base) + L"\\" + nm;
                out.push_back(it);
            }
            RegCloseKey(h);
        }
    }
}

struct UMgrState {
    int mode = 0; // 0 浏览器扩展 1 右键菜单
    HWND hwnd = nullptr;
    HWND owner = nullptr;
    HWND lbl = nullptr, list = nullptr, btnDel = nullptr, btnRefresh = nullptr, btnClose = nullptr, status = nullptr;
    HFONT font = nullptr;
    std::vector<UExtItem> exts;
    std::vector<UShellMenuItem> menus;
    std::wstring title;
};
UMgrState g_umgr;

void UMgrLayout(HWND hw) {
    RECT rc = {};
    GetClientRect(hw, &rc);
    const int W = rc.right, H = rc.bottom;
    MoveWindow(g_umgr.lbl, 16, 12, W - 32, 38, TRUE);
    MoveWindow(g_umgr.list, 16, 54, W - 32, H - 54 - 62, TRUE);
    const int by = H - 48;
    MoveWindow(g_umgr.btnDel, 16, by, 126, 34, TRUE);
    MoveWindow(g_umgr.btnRefresh, 152, by, 92, 34, TRUE);
    MoveWindow(g_umgr.status, 256, by + 7, W - 256 - 110, 22, TRUE);
    MoveWindow(g_umgr.btnClose, W - 100, by, 84, 34, TRUE);
}

void UMgrFill() {
    if (!g_umgr.hwnd || !g_umgr.list) return;
    ListView_DeleteAllItems(g_umgr.list);
    if (g_umgr.mode == 0) {
        g_umgr.exts.clear();
        UCollectBrowserExtensions(g_umgr.exts);
        for (int i = 0; i < (int)g_umgr.exts.size(); ++i) {
            const auto& e = g_umgr.exts[i];
            LVITEMW it = {};
            it.mask = LVIF_TEXT;
            it.iItem = i;
            it.pszText = const_cast<wchar_t*>(e.browser.c_str());
            ListView_InsertItem(g_umgr.list, &it);
            ListView_SetItemText(g_umgr.list, i, 1, const_cast<wchar_t*>(e.name.c_str()));
            ListView_SetItemText(g_umgr.list, i, 2, const_cast<wchar_t*>(e.id.c_str()));
        }
    } else {
        g_umgr.menus.clear();
        UCollectShellMenus(g_umgr.menus);
        for (int i = 0; i < (int)g_umgr.menus.size(); ++i) {
            const auto& e = g_umgr.menus[i];
            const std::wstring where = e.rootName + L" · " + e.base.substr(wcslen(L"Software\\Classes\\"));
            LVITEMW it = {};
            it.mask = LVIF_TEXT;
            it.iItem = i;
            it.pszText = const_cast<wchar_t*>(where.c_str());
            ListView_InsertItem(g_umgr.list, &it);
            ListView_SetItemText(g_umgr.list, i, 1, const_cast<wchar_t*>(e.label.c_str()));
            ListView_SetItemText(g_umgr.list, i, 2, const_cast<wchar_t*>(e.keyName.c_str()));
        }
    }
    const size_t n = (g_umgr.mode == 0) ? g_umgr.exts.size() : g_umgr.menus.size();
    const std::wstring cnt = L"共 " + std::to_wstring(n) + L" 项";
    SetWindowTextW(g_umgr.status, cnt.c_str());
    if (n == 0) {
        const std::wstring empty = (g_umgr.mode == 0) ? L"没有检测到 Chrome / Edge 用户扩展。" : L"没有检测到可管理的右键菜单项。";
        SetWindowTextW(g_umgr.status, (cnt + L" · " + empty).c_str());
    }
}

void UMgrDeleteSelected(HWND hw) {
    std::vector<int> sel;
    const int total = ListView_GetItemCount(g_umgr.list);
    for (int i = 0; i < total; ++i) {
        if (ListView_GetCheckState(g_umgr.list, i)) sel.push_back(i);
    }
    if (sel.empty()) {
        MessageBoxW(hw, g_umgr.mode == 0 ? L"请先勾选要删除的浏览器扩展。" : L"请先勾选要删除的右键菜单项。",
                    g_umgr.title.c_str(), MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::wstring confirm;
    if (g_umgr.mode == 0) {
        confirm = L"确定删除选中的 " + std::to_wstring(sel.size()) + L" 个浏览器扩展吗？\n\n"
                  L"将删除扩展所在文件夹，重启对应浏览器后生效。\n"
                  L"如果浏览器正在运行，建议先关闭浏览器再删除。\n\n此操作不可撤销，是否继续？";
    } else {
        confirm = L"确定删除选中的 " + std::to_wstring(sel.size()) + L" 个右键菜单项吗？\n\n"
                  L"选中的注册表项将被永久删除（HKLM 项会请求管理员权限）。\n\n此操作不可撤销，是否继续？";
    }
    if (MessageBoxW(hw, confirm.c_str(), g_umgr.title.c_str(), MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;

    int ok = 0, fail = 0;
    if (g_umgr.mode == 0) {
        for (int idx : sel) {
            if (idx < 0 || idx >= (int)g_umgr.exts.size()) { ++fail; continue; }
            const std::wstring& path = g_umgr.exts[idx].path;
            if (path.find(L"\\Extensions\\") == std::wstring::npos || !USafeToDelete(path)) { ++fail; continue; }
            if (URemoveDirRecursive(path)) ++ok;
            else ++fail;
        }
    } else {
        std::vector<UShellMenuItem> needElev;
        for (int idx : sel) {
            if (idx < 0 || idx >= (int)g_umgr.menus.size()) { ++fail; continue; }
            const auto& item = g_umgr.menus[idx];
            if (item.root == HKEY_CURRENT_USER) {
                const LONG r = RegDeleteTreeW(HKEY_CURRENT_USER, item.sub.c_str());
                if (r == ERROR_SUCCESS || !URegKeyExists(HKEY_CURRENT_USER, item.sub)) ++ok;
                else ++fail;
            } else {
                const LONG r = RegDeleteTreeW(HKEY_LOCAL_MACHINE, item.sub.c_str());
                if (r == ERROR_SUCCESS || !URegKeyExists(HKEY_LOCAL_MACHINE, item.sub)) ++ok;
                else needElev.push_back(item);
            }
        }
        if (!needElev.empty()) {
            std::wstring ps = L"$ErrorActionPreference='SilentlyContinue'\r\n";
            for (const auto& it : needElev) {
                std::wstring regPath = L"Registry::HKEY_LOCAL_MACHINE\\" + it.sub;
                ps += L"Remove-Item -LiteralPath '" + PsEscape(regPath) + L"' -Recurse -Force -ErrorAction SilentlyContinue\r\n";
            }
            const std::wstring script = TempFilePath(L"wm_ctxmenu_del.ps1");
            const std::wstring exitf = TempFilePath(L"wm_ctxmenu_del.exit");
            if (WriteUtf8Bom(script, ps) &&
                RunElevatedHidden(DPowerShellExe(), L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + WinQuoteArg(script), exitf)) {
                for (int w = 0; w < 300; ++w) {
                    if (GetFileAttributesW(exitf.c_str()) != INVALID_FILE_ATTRIBUTES) break;
                    Sleep(100);
                }
                for (const auto& it : needElev) {
                    if (!URegKeyExists(HKEY_LOCAL_MACHINE, it.sub)) ++ok;
                    else ++fail;
                }
            } else {
                fail += (int)needElev.size();
            }
        }
    }
    UMgrFill();
    std::wstring rep = L"已删除 " + std::to_wstring(ok) + L" 项";
    if (fail > 0) rep += L"，" + std::to_wstring(fail) + L" 项删除失败（可能被占用或权限不足，请关闭浏览器后重试）";
    MessageBoxW(hw, rep.c_str(), g_umgr.title.c_str(), MB_OK | (fail > 0 ? MB_ICONWARNING : MB_ICONINFORMATION));
}

LRESULT CALLBACK UMgrProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE hi = GetModuleHandleW(nullptr);
        g_umgr.hwnd = hw;
        LOGFONTW lf = {};
        lf.lfHeight = -15;
        lf.lfWeight = FW_NORMAL;
        lstrcpyW(lf.lfFaceName, L"Microsoft YaHei UI");
        g_umgr.font = CreateFontIndirectW(&lf);
        const std::wstring hint = (g_umgr.mode == 0)
            ? L"勾选需要删除的浏览器扩展，点击「删除选中」。删除后重启对应浏览器生效；删除前建议先关闭 Chrome / Edge。"
            : L"勾选需要删除的右键菜单项，点击「删除选中」。HKCU 项直接删除，HKLM 项将请求管理员权限。";
        g_umgr.lbl = CreateWindowExW(0, L"STATIC", hint.c_str(), WS_CHILD | WS_VISIBLE, 16, 12, 700, 38, hw, nullptr, hi, nullptr);
        g_umgr.list = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"",
                                      WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                      16, 54, 760, 420, hw, (HMENU)4200, hi, nullptr);
        ListView_SetExtendedListViewStyle(g_umgr.list, LVS_EX_FULLROWSELECT | LVS_EX_CHECKBOXES | LVS_EX_DOUBLEBUFFER);
        LVCOLUMNW col = {};
        col.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_SUBITEM;
        if (g_umgr.mode == 0) {
            col.cx = 86; col.pszText = const_cast<wchar_t*>(L"浏览器"); ListView_InsertColumn(g_umgr.list, 0, &col);
            col.cx = 360; col.pszText = const_cast<wchar_t*>(L"扩展名称"); ListView_InsertColumn(g_umgr.list, 1, &col);
            col.cx = 300; col.pszText = const_cast<wchar_t*>(L"扩展 ID / 目录"); ListView_InsertColumn(g_umgr.list, 2, &col);
        } else {
            col.cx = 186; col.pszText = const_cast<wchar_t*>(L"位置"); ListView_InsertColumn(g_umgr.list, 0, &col);
            col.cx = 330; col.pszText = const_cast<wchar_t*>(L"菜单名称"); ListView_InsertColumn(g_umgr.list, 1, &col);
            col.cx = 230; col.pszText = const_cast<wchar_t*>(L"注册表项"); ListView_InsertColumn(g_umgr.list, 2, &col);
        }
        g_umgr.btnDel = CreateWindowExW(0, L"BUTTON", L"删除选中", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 16, 540, 126, 34, hw, (HMENU)4201, hi, nullptr);
        g_umgr.btnRefresh = CreateWindowExW(0, L"BUTTON", L"刷新", WS_CHILD | WS_VISIBLE, 152, 540, 92, 34, hw, (HMENU)4202, hi, nullptr);
        g_umgr.status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE, 256, 547, 440, 22, hw, (HMENU)4204, hi, nullptr);
        g_umgr.btnClose = CreateWindowExW(0, L"BUTTON", L"关闭", WS_CHILD | WS_VISIBLE, 704, 540, 84, 34, hw, (HMENU)4203, hi, nullptr);
        if (g_umgr.font) {
            SendMessageW(g_umgr.lbl, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
            SendMessageW(g_umgr.list, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
            SendMessageW(g_umgr.btnDel, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
            SendMessageW(g_umgr.btnRefresh, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
            SendMessageW(g_umgr.btnClose, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
            SendMessageW(g_umgr.status, WM_SETFONT, (WPARAM)g_umgr.font, TRUE);
        }
        UMgrLayout(hw);
        UMgrFill();
        return 0;
    }
    case WM_SIZE:
        if (g_umgr.list) UMgrLayout(hw);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_WINDOW);
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == 4201) UMgrDeleteSelected(hw);
        else if (id == 4202) UMgrFill();
        else if (id == 4203) DestroyWindow(hw);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY: {
        HWND o = g_umgr.owner;
        if (o && IsWindow(o)) EnableWindow(o, TRUE);
        g_umgr.hwnd = nullptr;
        return 0;
    }
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void UOpenToolManager(int mode) {
    static bool registered = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = UMgrProc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
        wc.lpszClassName = L"WmUninstToolManager";
        RegisterClassExW(&wc);
        registered = true;
    }
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    HWND owner = g_uHwnd;
    if (owner) {
        HWND root = GetAncestor(owner, GA_ROOTOWNER);
        if (root) owner = root;
    }
    g_umgr.mode = mode;
    g_umgr.owner = owner;
    g_umgr.title = mode == 0 ? L"浏览器扩展管理" : L"右键菜单管理";
    const int W = 820, H = 620;
    RECT orc = {};
    int x = 0, y = 0;
    if (owner && GetWindowRect(owner, &orc)) {
        x = orc.left + (orc.right - orc.left - W) / 2;
        y = orc.top + (orc.bottom - orc.top - H) / 2;
    } else {
        x = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
        y = (GetSystemMetrics(SM_CYSCREEN) - H) / 2;
    }
    if (owner) EnableWindow(owner, FALSE);
    if (!CreateWindowExW(WS_EX_DLGMODALFRAME | WS_EX_APPWINDOW, L"WmUninstToolManager", g_umgr.title.c_str(),
                         WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_VISIBLE,
                         x, y, W, H, owner, nullptr, hi, nullptr)) {
        if (owner) EnableWindow(owner, TRUE);
        return;
    }
    ShowWindow(g_umgr.hwnd, SW_SHOW);
    SetForegroundWindow(g_umgr.hwnd);
    MSG msg = {};
    while (IsWindow(g_umgr.hwnd) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        if (!IsDialogMessageW(g_umgr.hwnd, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    if (g_umgr.font) { DeleteObject(g_umgr.font); g_umgr.font = nullptr; }
    if (owner && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
}

void UninstallerOpenBrowserExtensions() {
    UOpenToolManager(0);
}

void UninstallerOpenContextMenuManager() {
    UOpenToolManager(1);
}
void UninstallerOpenBackups() {
    const std::wstring dir = UBackupDir();
    UShellOpen(dir);
}

bool CreateToolDesktopShortcutImpl(int tool) {
    struct Def { const wchar_t* name; const wchar_t* desc; const wchar_t* args; int iconIndex; };
    static const Def defs[8] = {
        { L"3A新建便签", L"3A新建便签", L"--tool-note", 3 },
        { L"3A屏幕截图", L"3A屏幕截图", L"--tool-shot", 4 },
        { L"3A屏幕录像", L"3A屏幕录像", L"--recorder", 1 },
        { L"3A软件卸载", L"3A软件卸载", L"--tool-uninstaller", 5 },
        { L"3A驱动安装", L"3A驱动安装", L"--tool-driver", 6 },
        { L"3A定时关机", L"3A定时关机", L"--tool-shutdown", 7 },
        { L"3A保险箱", L"3A保险箱", L"--tool-vault", 2 },
        { L"3A播控台", L"3A播控台", L"--tool-cast", 8 },
    };
    if (tool < 0 || tool > 7) return false;
    const Def& d = defs[tool];
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return false;
    wchar_t desk[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) != S_OK) return false;
    const std::wstring lnk = std::wstring(desk) + L"\\" + d.name + L".lnk";
    std::wstring dir;
    const size_t sl = exe.find_last_of(L"\\/");
    if (sl != std::wstring::npos) dir = exe.substr(0, sl);
    std::wstring s;
    s += L"$ws = New-Object -ComObject WScript.Shell\r\n";
    s += L"$lnk = $ws.CreateShortcut('" + PsEscape(lnk) + L"')\r\n";
    s += L"$lnk.TargetPath = '" + PsEscape(exe) + L"'\r\n";
    s += L"$lnk.Arguments = '" + PsEscape(d.args) + L"'\r\n";
    s += L"$lnk.WorkingDirectory = '" + PsEscape(dir) + L"'\r\n";
    s += L"$lnk.IconLocation = '" + PsEscape(exe) + L"," + std::to_wstring(d.iconIndex) + L"'\r\n";
    s += L"$lnk.Description = '" + PsEscape(d.desc) + L"'\r\n";
    s += L"$lnk.Save()\r\n";
    const std::wstring script = TempFilePath(L"wm_tool_mkshortcut.ps1");
    if (!WriteUtf8Bom(script, s)) return false;
    DRunHidden(L"\"" + DPowerShellExe() + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\"", 15000);
    if (tool == 7) {
        const std::wstring oldLnk = std::wstring(desk) + L"\\3A屏幕投屏.lnk";
        DeleteFileW(oldLnk.c_str());
    }
    return PathExists(lnk);
}

// ================================================================ 标题栏统一「发送到桌面」按钮
const UINT_PTR kCapShortcutTimer = 0x4D53;
const wchar_t* kCapChipClass = L"WmCapShortcutChip";

struct CapShortcutState {
    int result = 0;            // 0 默认 1 成功 -1 失败
    int tool = 0;
    HWND chip = nullptr;
    bool hover = false;
    bool down = false;
    bool tracking = false;
};
std::map<HWND, CapShortcutState> g_capShortcutStates;       // parent -> state
std::map<HWND, HWND> g_capChipToParent;                      // chip -> parent

bool CaptionShortcutRect(HWND hwnd, RECT& outScreen) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION)) return false;
    RECT wr = {};
    if (!GetWindowRect(hwnd, &wr)) return false;
    POINT c0 = { 0, 0 };
    ClientToScreen(hwnd, &c0);
    const int topOff = c0.y - wr.top;
    const int leftOff = c0.x - wr.left;
    if (topOff < 18 || wr.right - wr.left < 220) return false;
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, 256);
    int tw = 60;
    {
        HDC sdc = GetDC(hwnd);
        NONCLIENTMETRICSW ncm = {};
        ncm.cbSize = sizeof(ncm);
        HFONT hf = nullptr;
        if (SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(ncm), &ncm, 0)) {
            hf = CreateFontIndirectW(&ncm.lfCaptionFont);
        }
        HGDIOBJ old = hf ? SelectObject(sdc, hf) : nullptr;
        SIZE ts = {};
        if (title[0] && GetTextExtentPoint32W(sdc, title, (int)wcslen(title), &ts)) tw = ts.cx;
        if (old) SelectObject(sdc, old);
        if (hf) DeleteObject(hf);
        ReleaseDC(hwnd, sdc);
    }
    int dpi = 96;
    {
        HDC sdc = GetDC(nullptr);
        dpi = GetDeviceCaps(sdc, LOGPIXELSY);
        ReleaseDC(nullptr, sdc);
    }
    const int pw = MulDiv(118, dpi, 96), ph = MulDiv(22, dpi, 96);
    const int px = leftOff + MulDiv(44, dpi, 96) + tw + MulDiv(32, dpi, 96);
    const int py = std::max(2, (topOff - ph) / 2);
    // 避免压到右侧的最小化/最大化/关闭按钮
    const int capBtnReserve = MulDiv(138, dpi, 96);
    if (px + pw > (wr.right - wr.left) - capBtnReserve) return false;
    outScreen.left = wr.left + px;
    outScreen.top = wr.top + py;
    outScreen.right = wr.left + px + pw;
    outScreen.bottom = wr.top + py + ph;
    return true;
}

void CaptionShortcutClickImpl(HWND hwnd, int tool);
void CaptionShortcutChipUpdate(HWND parent);

void CapChipRender(HWND parent) {
    auto it = g_capShortcutStates.find(parent);
    if (it == g_capShortcutStates.end()) return;
    CapShortcutState& st = it->second;
    HWND chip = st.chip;
    if (!chip || !IsWindow(chip) || !IsWindowVisible(chip)) return;
    if (!DGpReady()) return;
    RECT cr = {};
    GetWindowRect(chip, &cr);
    const int W = std::max(1, (int)(cr.right - cr.left)), H = std::max(1, (int)(cr.bottom - cr.top));
    HDC sdc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
    ReleaseDC(nullptr, sdc);

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = W;
    bi.bmiHeader.biHeight = -H;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(nullptr);
    HBITMAP dib = mem ? CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
    if (!mem || !dib || !bits) {
        if (dib) DeleteObject(dib);
        if (mem) DeleteDC(mem);
        return;
    }
    HGDIOBJ oldBmp = SelectObject(mem, dib);

    COLORREF bg = RGB(240, 243, 255), bd = RGB(199, 207, 246), fg = RGB(74, 80, 200);
    if (st.result == 1) { bg = RGB(236, 252, 243); bd = RGB(158, 225, 183); fg = RGB(22, 148, 78); }
    else if (st.result == -1) { bg = RGB(254, 242, 242); bd = RGB(248, 180, 180); fg = RGB(200, 48, 48); }
    else if (st.down) { bg = RGB(224, 229, 255); bd = RGB(150, 160, 240); fg = RGB(64, 70, 196); }
    else if (st.hover) { bg = RGB(247, 248, 255); bd = RGB(170, 178, 240); fg = RGB(66, 72, 200); }

    {
        Gdiplus::Bitmap bmp(W, H, W * 4, PixelFormat32bppPARGB, (BYTE*)bits);
        Gdiplus::Graphics g(&bmp);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
        g.Clear(Gdiplus::Color(0, 0, 0, 0));
        auto col = [](COLORREF c, int a = 255) { return Gdiplus::Color((BYTE)a, GetRValue(c), GetGValue(c), GetBValue(c)); };
        auto roundPath = [](Gdiplus::GraphicsPath& p, const Gdiplus::RectF& r, float rad) {
            const float d = rad * 2.0f;
            p.AddArc(r.X, r.Y, d, d, 180, 90);
            p.AddArc(r.GetRight() - d, r.Y, d, d, 270, 90);
            p.AddArc(r.GetRight() - d, r.GetBottom() - d, d, d, 0, 90);
            p.AddArc(r.X, r.GetBottom() - d, d, d, 90, 90);
            p.CloseFigure();
        };
        const float rad = ((float)H - 1.0f) * 0.5f;
        const Gdiplus::RectF rcF(0.5f, 0.5f, (float)W - 1.0f, (float)H - 1.0f);
        Gdiplus::GraphicsPath fillPath;
        roundPath(fillPath, rcF, rad);
        Gdiplus::SolidBrush fillBr(col(bg));
        g.FillPath(&fillBr, &fillPath);
        Gdiplus::GraphicsPath borderPath;
        roundPath(borderPath, rcF, rad);
        Gdiplus::Pen bpen(col(bd), 1.0f);
        g.DrawPath(&bpen, &borderPath);
        // 图标：默认（托盘+向下箭头）/成功（对勾）/失败（叉）
        Gdiplus::Pen ipen(col(fg), std::max(1.4f, 1.6f * dpi / 96.0f));
        ipen.SetStartCap(Gdiplus::LineCapRound);
        ipen.SetEndCap(Gdiplus::LineCapRound);
        ipen.SetLineJoin(Gdiplus::LineJoinRound);
        const float s = (float)H / 22.0f;
        const float fx = 16.0f * s, fy = H * 0.5f;
        if (st.result == 1) {
            const Gdiplus::PointF p[] = { { fx - 4.2f * s, fy + 0.2f * s }, { fx - 1.2f * s, fy + 3.2f * s }, { fx + 4.4f * s, fy - 3.2f * s } };
            g.DrawLines(&ipen, p, 3);
        } else if (st.result == -1) {
            g.DrawLine(&ipen, fx - 3.6f * s, fy - 3.6f * s, fx + 3.6f * s, fy + 3.6f * s);
            g.DrawLine(&ipen, fx + 3.6f * s, fy - 3.6f * s, fx - 3.6f * s, fy + 3.6f * s);
        } else {
            g.DrawLine(&ipen, fx - 6.4f * s, fy + 5.2f * s, fx + 6.4f * s, fy + 5.2f * s);
            g.DrawLine(&ipen, fx - 6.4f * s, fy + 5.2f * s, fx - 6.4f * s, fy + 1.8f * s);
            g.DrawLine(&ipen, fx + 6.4f * s, fy + 5.2f * s, fx + 6.4f * s, fy + 1.8f * s);
            g.DrawLine(&ipen, fx, fy - 6.2f * s, fx, fy + 1.4f * s);
            g.DrawLine(&ipen, fx - 3.6f * s, fy - 2.0f * s, fx, fy + 1.4f * s);
            g.DrawLine(&ipen, fx + 3.6f * s, fy - 2.0f * s, fx, fy + 1.4f * s);
        }
        const wchar_t* text = st.result == 1 ? L"已发送到桌面" : (st.result == -1 ? L"发送失败" : L"发送到桌面");
        const float fpx = std::max(9.0f, (float)(9 * dpi) / 72.0f);
        Gdiplus::Font font(L"Microsoft YaHei UI", fpx, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush tb(col(fg));
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        Gdiplus::RectF tr(26.0f * s, 0.0f, (float)W - 26.0f * s - 5.0f * s, (float)H);
        g.DrawString(text, -1, &font, tr, &sf, &tb);
    }

    POINT srcPt = { 0, 0 };
    SIZE sz = { W, H };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    HDC screenDc = GetDC(nullptr);
    UpdateLayeredWindow(chip, screenDc, nullptr, &sz, mem, &srcPt, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDc);
    SelectObject(mem, oldBmp);
    DeleteObject(dib);
    DeleteDC(mem);
}

LRESULT CALLBACK CapChipProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto it = g_capChipToParent.find(hwnd);
    HWND parent = it == g_capChipToParent.end() ? nullptr : it->second;
    auto pit = g_capShortcutStates.find(parent);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_HAND));
        return TRUE;
    case WM_MOUSEMOVE:
        if (pit != g_capShortcutStates.end()) {
            if (!pit->second.tracking) {
                TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
                TrackMouseEvent(&tme);
                pit->second.tracking = true;
            }
            if (!pit->second.hover) {
                pit->second.hover = true;
                CapChipRender(parent);
            }
        }
        return 0;
    case WM_MOUSELEAVE:
        if (pit != g_capShortcutStates.end()) {
            pit->second.tracking = false;
            pit->second.hover = false;
            pit->second.down = false;
            CapChipRender(parent);
        }
        return 0;
    case WM_LBUTTONDOWN:
        if (pit != g_capShortcutStates.end()) {
            pit->second.down = true;
            pit->second.hover = true;
            CapChipRender(parent);
            SetCapture(hwnd);
        }
        return 0;
    case WM_LBUTTONUP:
        if (pit != g_capShortcutStates.end()) {
            const bool armed = pit->second.down;
            pit->second.down = false;
            if (GetCapture() == hwnd) ReleaseCapture();
            CapChipRender(parent);
            if (armed) {
                POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                RECT rc = {};
                GetClientRect(hwnd, &rc);
                if (PtInRect(&rc, p)) CaptionShortcutClickImpl(parent, pit->second.tool);
            }
        }
        return 0;
    case WM_CAPTURECHANGED:
        if (pit != g_capShortcutStates.end() && GetCapture() != hwnd) {
            pit->second.down = false;
            CapChipRender(parent);
        }
        return 0;
    case WM_NCDESTROY:
        g_capChipToParent.erase(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CapChipEnsureClass() {
    static bool registered = false;
    if (registered) return;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    if (GetClassInfoExW(hi, kCapChipClass, &wc)) { registered = true; return; }
    wc.lpfnWndProc = CapChipProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
    wc.lpszClassName = kCapChipClass;
    if (RegisterClassExW(&wc)) registered = true;
}

void CaptionShortcutChipUpdate(HWND parent) {
    if (!parent || !IsWindow(parent)) return;
    bool valid = IsWindowVisible(parent) && !IsIconic(parent);
    RECT sr = {};
    if (valid) valid = CaptionShortcutRect(parent, sr);
    auto it = g_capShortcutStates.find(parent);
    if (!valid) {
        if (it != g_capShortcutStates.end() && it->second.chip && IsWindow(it->second.chip))
            ShowWindow(it->second.chip, SW_HIDE);
        return;
    }
    CapShortcutState& st = g_capShortcutStates[parent];
    if (st.chip && IsWindow(st.chip)) {
        RECT cr = {};
        GetWindowRect(st.chip, &cr);
        if (cr.left != sr.left || cr.top != sr.top || cr.right != sr.right || cr.bottom != sr.bottom) {
            SetWindowPos(st.chip, HWND_TOP, sr.left, sr.top, sr.right - sr.left, sr.bottom - sr.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        } else if (!IsWindowVisible(st.chip)) {
            ShowWindow(st.chip, SW_SHOWNOACTIVATE);
            SetWindowPos(st.chip, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        }
        CapChipRender(parent);
        return;
    }
    CapChipEnsureClass();
    HINSTANCE hi = GetModuleHandleW(nullptr);
    HWND chip = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kCapChipClass, L"", WS_POPUP,
                                sr.left, sr.top, sr.right - sr.left, sr.bottom - sr.top, parent, nullptr, hi, nullptr);
    if (!chip) return;
    st.chip = chip;
    g_capChipToParent[chip] = parent;
    CapChipRender(parent);
    ShowWindow(chip, SW_SHOWNOACTIVATE);
}

void CaptionShortcutClickImpl(HWND hwnd, int tool) {
    RECT r = {};
    if (!CaptionShortcutRect(hwnd, r)) return;
    const bool ok = CreateToolDesktopShortcutImpl(tool);
    CapShortcutState& st = g_capShortcutStates[hwnd];
    st.tool = tool;
    st.result = ok ? 1 : -1;
    SetTimer(hwnd, kCapShortcutTimer, 2000, nullptr);
    CapChipRender(hwnd);
}

bool CaptionShortcutProcImpl(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, int tool, LRESULT& out) {
    if (msg == WM_NCDESTROY) {
        auto it = g_capShortcutStates.find(hwnd);
        if (it != g_capShortcutStates.end()) {
            HWND chip = it->second.chip;
            if (chip && IsWindow(chip)) DestroyWindow(chip);
            g_capShortcutStates.erase(it);
        }
        return false;
    }
    if (!hwnd || !IsWindow(hwnd)) return false;
    if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_CAPTION)) return false;
    g_capShortcutStates[hwnd].tool = tool;
    switch (msg) {
    case WM_NCPAINT:
        out = DefWindowProcW(hwnd, msg, wp, lp);
        CaptionShortcutChipUpdate(hwnd);
        return true;
    case WM_NCACTIVATE:
        out = DefWindowProcW(hwnd, msg, wp, lp);
        CaptionShortcutChipUpdate(hwnd);
        return true;
    case WM_SHOWWINDOW:
    case WM_MOVE:
    case WM_SIZE:
    case WM_WINDOWPOSCHANGED:
    case WM_ACTIVATE:
        CaptionShortcutChipUpdate(hwnd);
        return false;
    case WM_NCHITTEST: {
        RECT r = {};
        if (CaptionShortcutRect(hwnd, r)) {
            POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (PtInRect(&r, p)) { out = HTCAPTION; return true; }
        }
        return false;
    }
    case WM_NCLBUTTONDOWN:
    case WM_NCLBUTTONDBLCLK: {
        RECT r = {};
        if (CaptionShortcutRect(hwnd, r)) {
            POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            if (PtInRect(&r, p)) {
                CaptionShortcutClickImpl(hwnd, tool);
                out = 0;
                return true;
            }
        }
        return false;
    }
    case WM_TIMER:
        if (wp == kCapShortcutTimer) {
            KillTimer(hwnd, kCapShortcutTimer);
            auto it = g_capShortcutStates.find(hwnd);
            if (it != g_capShortcutStates.end()) {
                it->second.result = 0;
                CapChipRender(hwnd);
            }
            out = 0;
            return true;
        }
        return false;
    }
    return false;
}

// ================================================================ 工具窗口通用「发送到桌面快捷方式」按钮
const int kPinBtnCtlId = 0x7E51;
const wchar_t* kPinBtnClass = L"WmToolShortcutBtn";

struct PinBtnState {
    int tool = 0;
    bool anchorRight = false;
    int mx = 12;
    bool anchorBottom = false;
    int my = 12;
    int w = 168;
    int h = 30;
    bool hover = false;
    bool down = false;
    bool armed = false;
    bool busy = false;
    int result = 0;          // 0 默认 1 成功 -1 失败
    HFONT font = nullptr;
};

void DrawPinBtnGlyph(HDC dc, int cx, int cy, COLORREF col, int mode) {
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(col), 1.7f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy;
    if (mode == 1) {
        const Gdiplus::PointF p[] = { { fx - 4.6f, fy + 0.2f }, { fx - 1.2f, fy + 3.6f }, { fx + 5.0f, fy - 3.6f } };
        g.DrawLines(&pen, p, 3);
    } else if (mode == -1) {
        g.DrawLine(&pen, fx - 4.0f, fy - 4.0f, fx + 4.0f, fy + 4.0f);
        g.DrawLine(&pen, fx + 4.0f, fy - 4.0f, fx - 4.0f, fy + 4.0f);
    } else {
        g.DrawLine(&pen, fx - 7.0f, fy + 6.0f, fx + 7.0f, fy + 6.0f);
        g.DrawLine(&pen, fx - 7.0f, fy + 6.0f, fx - 7.0f, fy + 2.0f);
        g.DrawLine(&pen, fx + 7.0f, fy + 6.0f, fx + 7.0f, fy + 2.0f);
        g.DrawLine(&pen, fx, fy - 7.0f, fx, fy + 2.0f);
        g.DrawLine(&pen, fx - 4.0f, fy - 2.0f, fx, fy + 2.0f);
        g.DrawLine(&pen, fx + 4.0f, fy - 2.0f, fx, fy + 2.0f);
    }
}

void PinBtnPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = std::max(1, (int)rc.right), H = std::max(1, (int)rc.bottom);
    auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    COLORREF bg = RGB(255, 255, 255), bd = RGB(212, 218, 240), fg = RGB(78, 84, 208);
    if (st) {
        if (st->result == 1) { bg = RGB(240, 253, 245); bd = RGB(167, 229, 190); fg = RGB(22, 148, 78); }
        else if (st->result == -1) { bg = RGB(254, 242, 242); bd = RGB(251, 191, 191); fg = RGB(205, 52, 52); }
        else if (st->down) { bg = RGB(224, 229, 255); bd = RGB(150, 160, 240); fg = RGB(64, 70, 196); }
        else if (st->hover) { bg = RGB(240, 243, 255); bd = RGB(178, 187, 244); fg = RGB(70, 76, 204); }
    }
    RECT all = { 0, 0, W, H };
    FillRoundSolid(dc, all, H / 2, bg);
    RECT edge = { 1, 1, W - 1, H - 1 };
    StrokeRound(dc, edge, std::max(1, H / 2 - 1), bd, 1);
    const wchar_t* text = L"发送到桌面快捷方式";
    if (st) {
        if (st->busy) text = L"正在创建…";
        else if (st->result == 1) text = L"已发送到桌面 ✓";
        else if (st->result == -1) text = L"发送失败，点击重试";
    }
    const int mode = st ? st->result : 0;
    const COLORREF ic = fg;
    DrawPinBtnGlyph(dc, 18, H / 2, ic, mode);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, fg);
    HFONT oldF = (HFONT)SelectObject(dc, st && st->font ? st->font : (HFONT)GetStockObject(DEFAULT_GUI_FONT));
    RECT tr = { 26, 0, W - 4, H };
    DrawTextW(dc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (oldF) SelectObject(dc, oldF);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK PinBtnProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st) {
            HDC sdc = GetDC(nullptr);
            const int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
            ReleaseDC(nullptr, sdc);
            st->font = CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                   DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        }
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        PinBtnPaint(hwnd);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_MOUSEMOVE: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st && !st->hover) { st->hover = true; InvalidateRect(hwnd, nullptr, FALSE); }
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_MOUSELEAVE: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st) {
            if (st->hover || st->down) { st->hover = false; st->down = false; InvalidateRect(hwnd, nullptr, FALSE); }
            if (st->armed) { st->armed = false; ReleaseCapture(); }
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (!st || st->busy) return 0;
        st->down = true; st->armed = true;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (!st) return 0;
        const bool wasDown = st->down;
        st->down = false;
        if (st->armed) { st->armed = false; ReleaseCapture(); }
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (wasDown && PtInRect(&rc, p) && !st->busy) {
            st->busy = true;
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
            SetCursor(LoadCursorW(nullptr, IDC_WAIT));
            const bool ok = CreateToolDesktopShortcutImpl(st->tool);
            st->busy = false;
            st->result = ok ? 1 : -1;
            SetTimer(hwnd, 1, 2200, nullptr);
            InvalidateRect(hwnd, nullptr, FALSE);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
            if (st) { st->result = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        }
        return 0;
    case WM_NCDESTROY: {
        auto* st = (PinBtnState*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
        if (st) {
            if (st->font) DeleteObject(st->font);
            delete st;
            SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void LayoutPinBtnImpl(HWND parent) {
    if (!parent || !IsWindow(parent)) return;
    HWND b = GetDlgItem(parent, kPinBtnCtlId);
    if (!b || !IsWindow(b)) return;
    auto* st = (PinBtnState*)GetWindowLongPtrW(b, GWLP_USERDATA);
    if (!st) return;
    RECT rc = {};
    GetClientRect(parent, &rc);
    int x = st->anchorRight ? ((int)rc.right - st->mx - st->w) : st->mx;
    int y = st->anchorBottom ? ((int)rc.bottom - st->my - st->h) : st->my;
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    MoveWindow(b, x, y, st->w, st->h, TRUE);
    HRGN rgn = CreateRoundRectRgn(0, 0, st->w + 1, st->h + 1, st->h, st->h);
    if (rgn) SetWindowRgn(b, rgn, TRUE);
    SetWindowPos(b, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

HWND AttachToolShortcutButtonImpl(HWND parent, int tool, bool anchorRight, int mx, bool anchorBottom, int my, int w, int h) {
    if (!parent || !IsWindow(parent)) return nullptr;
    HWND old = GetDlgItem(parent, kPinBtnCtlId);
    if (old && IsWindow(old)) { LayoutPinBtnImpl(parent); return old; }
    static bool reg = false;
    if (!reg) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = PinBtnProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_HAND);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = kPinBtnClass;
        RegisterClassExW(&wc);
        reg = true;
    }
    const LONG_PTR pst = GetWindowLongPtrW(parent, GWL_STYLE);
    if (!(pst & WS_CLIPCHILDREN)) SetWindowLongPtrW(parent, GWL_STYLE, pst | WS_CLIPCHILDREN);
    auto* st = new PinBtnState();
    st->tool = tool;
    st->anchorRight = anchorRight;
    st->mx = mx;
    st->anchorBottom = anchorBottom;
    st->my = my;
    st->w = std::max(96, w);
    st->h = std::max(24, h);
    HWND b = CreateWindowExW(0, kPinBtnClass, L"", WS_CHILD | WS_VISIBLE,
                             0, 0, st->w, st->h, parent, (HMENU)(INT_PTR)kPinBtnCtlId,
                             GetModuleHandleW(nullptr), st);
    if (!b) { delete st; return nullptr; }
    LayoutPinBtnImpl(parent);
    InvalidateRect(parent, nullptr, FALSE);
    return b;
}

void UninstallerCreateToolShortcut() {
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return;
    wchar_t desk[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, 0, desk) != S_OK) {
        MessageBoxW(g_uHwnd, L"无法找到桌面目录。", L"功能快捷方式", MB_OK | MB_ICONWARNING);
        return;
    }
    const std::wstring lnk = std::wstring(desk) + L"\\3A软件卸载.lnk";
    std::wstring dir;
    const size_t sl = exe.find_last_of(L"\\/");
    if (sl != std::wstring::npos) dir = exe.substr(0, sl);
    std::wstring s;
    s += L"$ws = New-Object -ComObject WScript.Shell\r\n";
    s += L"$lnk = $ws.CreateShortcut('" + PsEscape(lnk) + L"')\r\n";
    s += L"$lnk.TargetPath = '" + PsEscape(exe) + L"'\r\n";
    s += L"$lnk.Arguments = '--tool-uninstaller'\r\n";
    s += L"$lnk.WorkingDirectory = '" + PsEscape(dir) + L"'\r\n";
    s += L"$lnk.IconLocation = '" + PsEscape(exe) + L",5'\r\n";
    s += L"$lnk.Description = '3A软件卸载'\r\n";
    s += L"$lnk.Save()\r\n";
    const std::wstring script = TempFilePath(L"wm_uninst_mkshortcut.ps1");
    if (!WriteUtf8Bom(script, s)) return;
    DRunHidden(L"\"" + DPowerShellExe() + L"\" -NoProfile -ExecutionPolicy Bypass -File \"" + script + L"\"", 15000);
    if (PathExists(lnk)) {
        UToast(L"已在桌面创建「3A软件卸载」快捷方式");
        MessageBoxW(g_uHwnd, (L"快捷方式已创建：\n" + lnk).c_str(), L"功能快捷方式", MB_OK | MB_ICONINFORMATION);
    } else {
        MessageBoxW(g_uHwnd, L"创建桌面快捷方式失败。", L"功能快捷方式", MB_OK | MB_ICONWARNING);
    }
}

void USetUninstallerTheme(int idx) {
    if (idx == 1) { kUAccent = RGB(24, 160, 140); kUAccentBg = RGB(228, 247, 243); }
    else if (idx == 2) { kUAccent = RGB(232, 112, 48); kUAccentBg = RGB(255, 240, 230); }
    else { kUAccent = RGB(84, 98, 228); kUAccentBg = RGB(237, 239, 255); }
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

bool USetRegValueStr(HKEY root, const std::wstring& sub, const wchar_t* name, const std::wstring& val) {
    HKEY h = nullptr;
    if (RegCreateKeyExW(root, sub.c_str(), 0, nullptr, 0, KEY_WRITE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
    const LSTATUS r = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                                     (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return r == ERROR_SUCCESS;
}

bool UInstallContextMenu(bool forceUninstall) {
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return false;
    const std::wstring key = forceUninstall
        ? L"Software\\Classes\\*\\shell\\WallMotionForceUninstall"
        : L"Software\\Classes\\exefile\\shell\\WallMotionInstallMonitor";
    const std::wstring label = forceUninstall ? L"强制卸载 (3A卸载工具)" : L"安装监视 (3A卸载工具)";
    const std::wstring args = forceUninstall ? L"--force-uninstall \"%1\"" : L"--monitor-install \"%1\"";
    if (!USetRegValueStr(HKEY_CURRENT_USER, key, nullptr, label)) return false;
    USetRegValueStr(HKEY_CURRENT_USER, key, L"Icon", L"\"" + exe + L"\",0");
    return USetRegValueStr(HKEY_CURRENT_USER, key + L"\\command", nullptr, L"\"" + exe + L"\" " + args);
}

void USnapshotUninstallEntries(std::vector<std::wstring>& out) {
    out.clear();
    struct RootDef { HKEY root; const wchar_t* base; REGSAM view; wchar_t tag; };
    const RootDef defs[] = {
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY, L'M' },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, L'W' },
        { HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, L'U' },
    };
    for (const auto& d : defs) {
        HKEY h = nullptr;
        if (RegOpenKeyExW(d.root, d.base, 0, KEY_READ | d.view, &h) != ERROR_SUCCESS) continue;
        for (DWORD i = 0; ; ++i) {
            wchar_t nm[512] = {};
            DWORD len = 511;
            if (RegEnumKeyExW(h, i, nm, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            out.push_back(std::wstring(1, d.tag) + L"|" + nm);
        }
        RegCloseKey(h);
    }
}

std::wstring UUninstallEntryName(const std::wstring& id) {
    if (id.size() < 3 || id[1] != L'|') return id;
    const wchar_t tag = id[0];
    const std::wstring sub = id.substr(2);
    HKEY root = HKEY_CURRENT_USER;
    const wchar_t* base = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    REGSAM view = 0;
    if (tag == L'M') { root = HKEY_LOCAL_MACHINE; view = KEY_WOW64_64KEY; }
    else if (tag == L'W') { root = HKEY_LOCAL_MACHINE; base = L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"; }
    HKEY h = nullptr;
    if (RegOpenKeyExW(root, base, 0, KEY_READ | view, &h) == ERROR_SUCCESS) {
        HKEY ch = nullptr;
        std::wstring dn;
        if (RegOpenKeyExW(h, sub.c_str(), 0, KEY_READ | view, &ch) == ERROR_SUCCESS) {
            RegQueryStr(ch, L"DisplayName", dn);
            RegCloseKey(ch);
        }
        RegCloseKey(h);
        if (!dn.empty()) return dn;
    }
    const size_t p = sub.find_last_of(L'\\');
    return p == std::wstring::npos ? sub : sub.substr(p + 1);
}

struct UMonJob {
    HWND hwnd = nullptr;
    HANDLE proc = nullptr;
    std::vector<std::wstring> before;
};

std::mutex g_uMonMutex;
std::wstring g_uMonPendingReport;

DWORD WINAPI UMonThread(LPVOID param) {
    auto* j = (UMonJob*)param;
    if (j->proc) {
        WaitForSingleObject(j->proc, 30 * 60 * 1000);
        CloseHandle(j->proc);
    }
    Sleep(2500);
    std::vector<std::wstring> after;
    USnapshotUninstallEntries(after);
    std::set<std::wstring> old(j->before.begin(), j->before.end());
    std::vector<std::wstring> added;
    for (const auto& id : after) {
        if (!old.count(id)) added.push_back(UUninstallEntryName(id));
    }
    std::wstring rep;
    if (added.empty()) {
        rep = L"安装监视完成：没有检测到新的软件安装登记。";
    } else {
        rep = L"安装监视完成，检测到新安装的软件：\n\n";
        size_t shown = 0;
        for (const auto& n : added) {
            if (shown >= 12) { rep += L"… 等共 " + std::to_wstring(added.size()) + L" 个"; break; }
            rep += L"· " + n + L"\n";
            ++shown;
        }
        rep += L"\n可点击「刷新」后对新软件执行卸载或垃圾清理。";
    }
    {
        std::lock_guard<std::mutex> lk(g_uMonMutex);
        if (!g_uMonPendingReport.empty()) g_uMonPendingReport += L"\n\n";
        g_uMonPendingReport += rep;
    }
    if (j->hwnd && IsWindow(j->hwnd)) PostMessageW(j->hwnd, WM_APP + 26, 0, 0);
    delete j;
    return 0;
}

void UStartInstallMonitor(const std::wstring& path) {
    if (path.empty() || !PathExists(path)) {
        MessageBoxW(g_uHwnd, L"请选择一个有效的安装程序（.exe / .msi）。", L"安装监视", MB_OK | MB_ICONINFORMATION);
        return;
    }
    std::vector<std::wstring> before;
    USnapshotUninstallEntries(before);
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.hwnd = g_uHwnd;
    sei.lpVerb = L"runas";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) {
        if (GetLastError() == ERROR_CANCELLED) return;
        sei.fMask = SEE_MASK_NOCLOSEPROCESS;
        sei.lpVerb = L"open";
        if (!ShellExecuteExW(&sei)) {
            MessageBoxW(g_uHwnd, L"无法启动安装程序。", L"安装监视", MB_OK | MB_ICONWARNING);
            return;
        }
    }
    auto* j = new UMonJob();
    j->hwnd = g_uHwnd;
    j->proc = sei.hProcess;
    j->before = std::move(before);
    HANDLE th = CreateThread(nullptr, 0, UMonThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        if (j->proc) CloseHandle(j->proc);
        delete j;
        return;
    }
    UToast(L"安装监视已启动，安装完成后会自动提示新增软件…");
}

void UninstallerStartInstallMonitor() {
    wchar_t buf[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_uHwnd;
    ofn.lpstrFilter = L"安装程序 (*.exe;*.msi)\0*.exe;*.msi\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"选择要监视安装的安装程序";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return;
    UStartInstallMonitor(buf);
}

// ---------------------------------------------------------------- 工具菜单
enum {
    UMC_FORCE = 3001, UMC_MONITOR, UMC_APPX, UMC_SHARED, UMC_HOTFIX, UMC_BROWSER_EXT,
    UMC_REG_CLEAN, UMC_JUNK_CLEAN, UMC_EMPTY_DIRS, UMC_FIX_SHORTCUTS, UMC_SHRED,
    UMC_PROCESS, UMC_STARTUP, UMC_SERVICES, UMC_TASKS, UMC_CONTEXTMENU, UMC_SYSRESTORE,
    UMC_BACKUPS, UMC_TOOL_SHORTCUT, UMC_THEME_BASE, UMC_CTX_FORCE, UMC_CTX_MONITOR
};

void UninstallerShowToolsMenu(HWND hwnd, POINT screenPt) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, UMC_FORCE, L"强制卸载");
    AppendMenuW(m, MF_STRING, UMC_MONITOR, L"安装监视程序(I)");
    AppendMenuW(m, MF_STRING, UMC_APPX, L"应用商店组件管理");
    AppendMenuW(m, MF_STRING, UMC_SHARED, L"程序公用组件管理");
    AppendMenuW(m, MF_STRING, UMC_HOTFIX, L"系统补丁更新管理(W)");
    AppendMenuW(m, MF_STRING, UMC_BROWSER_EXT, L"浏览器扩展管理");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, UMC_REG_CLEAN, L"注册表清理");
    AppendMenuW(m, MF_STRING, UMC_JUNK_CLEAN, L"垃圾文件清理");
    AppendMenuW(m, MF_STRING, UMC_EMPTY_DIRS, L"空文件夹清理");
    AppendMenuW(m, MF_STRING, UMC_FIX_SHORTCUTS, L"修复快捷方式");
    AppendMenuW(m, MF_STRING, UMC_SHRED, L"文件粉碎");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, UMC_PROCESS, L"进程管理");
    AppendMenuW(m, MF_STRING, UMC_STARTUP, L"启动管理");
    AppendMenuW(m, MF_STRING, UMC_SERVICES, L"服务管理");
    AppendMenuW(m, MF_STRING, UMC_TASKS, L"计划任务管理");
    AppendMenuW(m, MF_STRING, UMC_CONTEXTMENU, L"右键菜单管理");
    AppendMenuW(m, MF_STRING, UMC_SYSRESTORE, L"系统还原管理");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, UMC_BACKUPS, L"备份项目管理(B)");
    AppendMenuW(m, MF_STRING, UMC_TOOL_SHORTCUT, L"功能快捷方式");
    HMENU theme = CreatePopupMenu();
    AppendMenuW(theme, MF_STRING, UMC_THEME_BASE + 0, L"蓝紫（默认）");
    AppendMenuW(theme, MF_STRING, UMC_THEME_BASE + 1, L"青绿");
    AppendMenuW(theme, MF_STRING, UMC_THEME_BASE + 2, L"橙红");
    AppendMenuW(m, MF_POPUP, (UINT_PTR)theme, L"界面主题样式");
    AppendMenuW(m, MF_STRING, UMC_CTX_FORCE, L"添加右键菜单强制卸载");
    AppendMenuW(m, MF_STRING, UMC_CTX_MONITOR, L"添加右键菜单安装监视");
    SetForegroundWindow(hwnd);
    const int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_NONOTIFY | TPM_LEFTALIGN | TPM_TOPALIGN,
                                   screenPt.x, screenPt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
    if (cmd <= 0) return;
    if (cmd >= UMC_THEME_BASE && cmd <= UMC_THEME_BASE + 2) {
        USetUninstallerTheme(cmd - UMC_THEME_BASE);
        return;
    }
    switch (cmd) {
    case UMC_FORCE: UninstallerDoForceUninstall(); break;
    case UMC_MONITOR: UninstallerStartInstallMonitor(); break;
    case UMC_APPX:
        g_uCat = 1; URebuildView(); UToast(L"已切换到「商店应用」分类"); break;
    case UMC_SHARED:
        g_uCat = 5; URebuildView(); UToast(L"已切换到「公用组件」分类"); break;
    case UMC_HOTFIX: UninstallerOpenHotfixManager(); break;
    case UMC_BROWSER_EXT: UninstallerOpenBrowserExtensions(); break;
    case UMC_REG_CLEAN: UninstallerDoRegistryClean(); break;
    case UMC_JUNK_CLEAN: UninstallerDoJunkFilesClean(); break;
    case UMC_EMPTY_DIRS: UninstallerDoEmptyDirsClean(); break;
    case UMC_FIX_SHORTCUTS: UninstallerDoFixShortcuts(); break;
    case UMC_SHRED: UninstallerDoShredFiles(); break;
    case UMC_PROCESS: UShellOpen(L"taskmgr.exe"); break;
    case UMC_STARTUP: ShellExecuteW(nullptr, L"open", L"taskmgr.exe", L"/0 /startup", nullptr, SW_SHOWNORMAL); break;
    case UMC_SERVICES: UShellOpen(L"services.msc"); break;
    case UMC_TASKS: UShellOpen(L"taskschd.msc"); break;
    case UMC_CONTEXTMENU: UninstallerOpenContextMenuManager(); break;
    case UMC_SYSRESTORE: UShellOpen(L"rstrui.exe"); break;
    case UMC_BACKUPS: UninstallerOpenBackups(); break;
    case UMC_TOOL_SHORTCUT: UninstallerCreateToolShortcut(); break;
    case UMC_CTX_FORCE:
        if (UInstallContextMenu(true)) UToast(L"已添加右键菜单：强制卸载");
        else MessageBoxW(hwnd, L"添加右键菜单失败。", L"右键菜单", MB_OK | MB_ICONWARNING);
        break;
    case UMC_CTX_MONITOR:
        if (UInstallContextMenu(false)) UToast(L"已添加右键菜单：安装监视");
        else MessageBoxW(hwnd, L"添加右键菜单失败。", L"右键菜单", MB_OK | MB_ICONWARNING);
        break;
    default: break;
    }
}

// ---------------------------------------------------------------- 自绘界面
struct UCols {
    int mainL, mainR, mainW;
    int cbX, iconX, nameX, sizeR, verX, pubX, dateX, typeX, right;
};

UCols UGetCols(int W) {
    UCols c = {};
    c.mainL = 10 + 162 + 8;
    c.mainR = W - 10;
    c.mainW = c.mainR - c.mainL;
    c.cbX = c.mainL + 16;
    c.iconX = c.mainL + 42;
    c.nameX = c.mainL + 70;
    c.sizeR = c.mainL + (int)(c.mainW * 0.465);
    c.verX = c.mainL + (int)(c.mainW * 0.495);
    c.pubX = c.mainL + (int)(c.mainW * 0.62);
    c.dateX = c.mainL + (int)(c.mainW * 0.805);
    c.typeX = c.mainL + (int)(c.mainW * 0.92);
    c.right = c.mainR - 14;
    return c;
}

RECT URectSearch(int W) {
    const int w = std::min(280, std::max(220, W - 660));
    RECT r = { W - 12 - w, 6, W - 12, 34 };
    return r;
}

struct UBtnDef { int id; const wchar_t* label; int icon; };
const UBtnDef kUBtns[] = {
    { UBTN_REFRESH,  L"刷新",         0 },
    { UBTN_UNINSTALL, L"卸载",        1 },
    { UBTN_CLEAN,    L"垃圾清理",     6 },
    { UBTN_TOOLS,    L"更多工具",     7 },
    { UBTN_DESKTOP,  L"发送到桌面",   2 },
    { UBTN_OPENLOC,  L"打开安装目录", 3 },
    { UBTN_COPYCMD,  L"复制卸载命令", 4 },
    { UBTN_EXPORT,   L"导出清单",     5 },
};

// 工具栏线性图标（GDI+ 抗锯齿）
void UDrawToolIcon(HDC dc, int icon, int cx, int cy, COLORREF col) {
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(col), 1.6f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy;
    switch (icon) {
    case 0: { // 刷新：圆形箭头
        g.DrawArc(&pen, fx - 6.5f, fy - 6.5f, 13.0f, 13.0f, -40.0f, 290.0f);
        const Gdiplus::PointF a[] = { { fx + 2.0f, fy - 6.6f }, { fx + 6.2f, fy - 4.4f }, { fx + 2.2f, fy - 1.6f } };
        g.DrawLines(&pen, a, 3);
        break;
    }
    case 1: // 卸载：垃圾桶
        g.DrawLine(&pen, fx - 6.0f, fy - 4.2f, fx + 6.0f, fy - 4.2f);
        g.DrawLine(&pen, fx - 2.2f, fy - 4.2f, fx - 2.2f, fy - 6.2f);
        g.DrawLine(&pen, fx - 2.2f, fy - 6.2f, fx + 2.2f, fy - 6.2f);
        g.DrawLine(&pen, fx + 2.2f, fy - 6.2f, fx + 2.2f, fy - 4.2f);
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 4.8f, fy - 3.4f, 9.6f, 10.0f, 1.6f);
            g.DrawPath(&pen, &p);
        }
        g.DrawLine(&pen, fx - 1.6f, fy - 1.2f, fx - 1.6f, fy + 4.2f);
        g.DrawLine(&pen, fx + 1.6f, fy - 1.2f, fx + 1.6f, fy + 4.2f);
        break;
    case 2: // 发送到桌面：显示器
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 6.6f, fy - 5.6f, 13.2f, 9.2f, 1.8f);
            g.DrawPath(&pen, &p);
        }
        g.DrawLine(&pen, fx, fy + 3.6f, fx, fy + 6.2f);
        g.DrawLine(&pen, fx - 3.4f, fy + 6.2f, fx + 3.4f, fy + 6.2f);
        break;
    case 3: // 打开安装目录：文件夹
        {
            const Gdiplus::PointF f[] = { { fx - 6.6f, fy - 5.0f }, { fx - 1.6f, fy - 5.0f }, { fx - 0.2f, fy - 3.0f },
                                          { fx + 6.6f, fy - 3.0f }, { fx + 6.6f, fy + 5.2f }, { fx - 6.6f, fy + 5.2f } };
            g.DrawPolygon(&pen, f, 6);
        }
        break;
    case 4: // 复制卸载命令：两张叠放的纸
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 6.4f, fy - 3.6f, 9.2f, 10.0f, 1.6f);
            g.DrawPath(&pen, &p);
            Gdiplus::GraphicsPath p2;
            GpRoundRect(p2, fx - 2.6f, fy - 6.4f, 9.2f, 10.0f, 1.6f);
            g.DrawPath(&pen, &p2);
        }
        break;
    case 5: // 导出清单：文档 + 向下箭头
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 5.4f, fy - 6.4f, 10.8f, 12.8f, 1.8f);
            g.DrawPath(&pen, &p);
        }
        g.DrawLine(&pen, fx - 2.6f, fy - 2.6f, fx + 2.6f, fy - 2.6f);
        g.DrawLine(&pen, fx - 2.6f, fy + 0.4f, fx + 2.6f, fy + 0.4f);
        g.DrawLine(&pen, fx, fy + 2.0f, fx, fy + 4.6f);
        g.DrawLine(&pen, fx - 1.8f, fy + 3.2f, fx, fy + 4.8f);
        g.DrawLine(&pen, fx + 1.8f, fy + 3.2f, fx, fy + 4.8f);
        break;
    case 6: // 垃圾清理：扫帚
        g.DrawLine(&pen, fx + 3.4f, fy - 6.4f, fx - 1.2f, fy - 1.0f);
        g.DrawLine(&pen, fx - 1.2f, fy - 1.0f, fx - 5.4f, fy + 4.8f);
        g.DrawLine(&pen, fx - 5.4f, fy + 4.8f, fx - 1.0f, fy + 6.2f);
        g.DrawLine(&pen, fx - 1.0f, fy + 6.2f, fx + 3.0f, fy + 1.2f);
        g.DrawLine(&pen, fx + 3.0f, fy + 1.2f, fx + 3.4f, fy - 6.4f);
        g.DrawLine(&pen, fx - 2.4f, fy + 2.6f, fx + 1.0f, fy + 4.8f);
        g.DrawLine(&pen, fx - 3.8f, fy + 4.2f, fx - 1.6f, fy + 5.8f);
        break;
    default: // 更多工具：三个滑块
        g.DrawLine(&pen, fx - 6.2f, fy - 4.2f, fx + 6.2f, fy - 4.2f);
        g.DrawLine(&pen, fx - 6.2f, fy, fx + 6.2f, fy);
        g.DrawLine(&pen, fx - 6.2f, fy + 4.2f, fx + 6.2f, fy + 4.2f);
        {
            Gdiplus::SolidBrush br(GpColor(col));
            g.FillEllipse(&br, fx - 4.4f, fy - 5.8f, 3.2f, 3.2f);
            g.FillEllipse(&br, fx + 0.8f, fy - 1.6f, 3.2f, 3.2f);
            g.FillEllipse(&br, fx - 2.2f, fy + 2.6f, 3.2f, 3.2f);
        }
        break;
    }
}

void UDrawNavGlyph(HDC dc, int idx, int cx, int cy, COLORREF col) {
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(col), 1.6f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy;
    switch (idx) {
    case 0: // 桌面软件：显示器
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 6.6f, fy - 5.6f, 13.2f, 9.2f, 1.8f);
            g.DrawPath(&pen, &p);
        }
        g.DrawLine(&pen, fx, fy + 3.6f, fx, fy + 6.0f);
        g.DrawLine(&pen, fx - 3.2f, fy + 6.0f, fx + 3.2f, fy + 6.0f);
        break;
    case 1: // 商店应用：购物袋
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 5.4f, fy - 3.2f, 10.8f, 9.6f, 1.8f);
            g.DrawPath(&pen, &p);
        }
        g.DrawArc(&pen, fx - 2.6f, fy - 6.4f, 5.2f, 6.4f, 180.0f, 180.0f);
        break;
    case 2: // 系统组件：田字格
        {
            Gdiplus::GraphicsPath p;
            GpRoundRect(p, fx - 6.2f, fy - 6.2f, 12.4f, 12.4f, 2.0f);
            g.DrawPath(&pen, &p);
        }
        g.DrawLine(&pen, fx, fy - 6.2f, fx, fy + 6.2f);
        g.DrawLine(&pen, fx - 6.2f, fy, fx + 6.2f, fy);
        break;
    case 3: // 残留项：警示三角
        {
            const Gdiplus::PointF t[] = { { fx, fy - 6.6f }, { fx + 6.8f, fy + 5.4f }, { fx - 6.8f, fy + 5.4f } };
            g.DrawPolygon(&pen, t, 3);
        }
        g.DrawLine(&pen, fx, fy - 1.6f, fx, fy + 1.8f);
        g.DrawLine(&pen, fx, fy + 3.6f, fx, fy + 3.8f);
        break;
    default: // 全部软件：列表
        g.DrawLine(&pen, fx - 6.4f, fy - 4.0f, fx + 6.4f, fy - 4.0f);
        g.DrawLine(&pen, fx - 6.4f, fy, fx + 6.4f, fy);
        g.DrawLine(&pen, fx - 6.4f, fy + 4.0f, fx + 6.4f, fy + 4.0f);
        break;
    }
}

void UDrawCheck(HDC dc, int x, int y, bool on, bool hot) {
    RECT r = { x, y, x + 15, y + 15 };
    FillRoundSolid(dc, r, 3, on ? kUAccent : RGB(255, 255, 255));
    StrokeRound(dc, r, 3, on ? kUAccent : (hot ? kUAccent : RGB(205, 210, 222)));
    if (on && DGpReady()) {
        const Gdiplus::PointF ck[] = { { (float)x + 3.4f, (float)y + 7.6f },
                                       { (float)x + 6.3f, (float)y + 10.5f },
                                       { (float)x + 11.4f, (float)y + 4.8f } };
        GpPolyline(dc, ck, 3, RGB(255, 255, 255), 1.8f);
    }
}

void UDrawAppIcon(HDC dc, const UApp& a, int x, int y, int size) {
    if (a.hIcon && DGpReady()) {
        Gdiplus::Bitmap bmp(a.hIcon);
        if (bmp.GetLastStatus() == Gdiplus::Ok) {
            Gdiplus::Graphics g(dc);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.DrawImage(&bmp, x, y, size, size);
            return;
        }
    }
    // 无图标时用圆角字母图块兜底
    FillRoundSolid(dc, { x, y, x + size, y + size }, 5, RGB(235, 238, 248));
    std::wstring ch = a.name.empty() ? L"?" : a.name.substr(0, 1);
    if (ch[0] >= L'a' && ch[0] <= L'z') ch[0] = (wchar_t)(ch[0] - 32);
    UTxt(dc, x, y, size, size, ch, g_uiBold ? g_uiBold : g_uiFont, RGB(110, 122, 146),
         DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void UDrawScrollbar(HDC dc, int x, int top, int bottom, int contentH) {
    const int trackH = bottom - top;
    if (contentH <= trackH || trackH < 30) return;
    const int thumbH = std::max(30, trackH * trackH / contentH);
    const int pos = g_uScrollMax > 0 ? (trackH - thumbH) * g_uScroll / g_uScrollMax : 0;
    FillRoundSolid(dc, { x, top + pos, x + 6, top + pos + thumbH }, 3, RGB(208, 213, 226));
}

void UDrawToast(HDC dc, int W, int H) {
    if (g_uToast.empty()) return;
    const int tw = UTxtW(dc, g_uToast, g_uiFont);
    const int w = std::min(W - 40, tw + 32), h = 34;
    const int x = W - w - 16, y = H - h - 40;
    RECT r = { x, y, x + w, y + h };
    FillRoundSolid(dc, r, 6, RGB(52, 58, 70));
    UTxt(dc, x + 16, y, w - 32, h, g_uToast, g_uiFont, RGB(255, 255, 255));
}

void UninstallerPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    MemPaint mp;
    mp.Begin(hwnd, ps);
    HDC dc = mp.dc;
    const int W = mp.w, H = mp.h;
    g_uHot.clear();
    UFill(dc, 0, 0, W, H, kUBg);

    // 标题
    UTxt(dc, 12, 4, 260, 28, L"卸载工具", g_uiH1 ? g_uiH1 : g_uiBold, RGB(28, 32, 42));

    // 顶部工具栏按钮（紧凑排列）
    int bx = 12;
    const int btnY = 36, btnH = 30;
    for (const auto& bd : kUBtns) {
        const int tw = UTxtW(dc, bd.label, g_uiFont);
        const int bw = 26 + tw + 11;
        const bool hot = UHot(bx, btnY, bx + bw, btnY + btnH, UID_BTN, bd.id);
        RECT r = { bx, btnY, bx + bw, btnY + btnH };
        FillRoundSolid(dc, r, 5, hot ? RGB(243, 246, 255) : RGB(255, 255, 255));
        StrokeRound(dc, r, 5, hot ? RGB(190, 200, 240) : RGB(228, 231, 240));
        UDrawToolIcon(dc, bd.icon, bx + 13, btnY + btnH / 2, hot ? kUAccent : RGB(88, 98, 118));
        UTxt(dc, bx + 25, btnY, tw + 4, btnH, bd.label, g_uiFont, hot ? kUAccent : RGB(66, 76, 96),
             DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        bx += bw + 6;
    }

    // 右上角搜索框（标题行右侧，EDIT 子控件覆盖在内部）
    {
        const RECT sb = URectSearch(W);
        const bool focused = (GetFocus() == g_uSearch);
        FillRoundSolid(dc, sb, 10, RGB(255, 255, 255));
        StrokeRound(dc, sb, 10, focused ? kUAccent : RGB(226, 229, 238));
        if (DGpReady()) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Pen pen(GpColor(RGB(150, 158, 174)), 1.6f);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            const float fx = (float)sb.left + 18.0f, fy = (float)(sb.top + sb.bottom) / 2.0f - 1.0f;
            g.DrawEllipse(&pen, fx - 4.6f, fy - 4.6f, 9.2f, 9.2f);
            g.DrawLine(&pen, fx + 3.4f, fy + 3.4f, fx + 7.6f, fy + 7.6f);
        }
    }

    const int cardTop = 72, cardBot = H - 24;

    // ---------- 左侧分类卡片
    const RECT side = { 10, cardTop, 172, cardBot };
    FillRoundSolid(dc, side, 8, RGB(255, 255, 255));
    StrokeRound(dc, side, 8, kUCardEdge);
    static const wchar_t* kCats[] = { L"桌面软件", L"商店应用", L"系统组件", L"残留项", L"全部软件", L"公用组件" };
    for (int i = 0; i < 6; ++i) {
        const int ry = cardTop + 8 + i * 36;
        const bool act = (g_uCat == i);
        const bool hot = UHot(16, ry, 166, ry + 34, UID_NAV, i);
        if (act) FillRoundSolid(dc, { 16, ry, 166, ry + 34 }, 6, kUAccentBg);
        else if (hot) FillRoundSolid(dc, { 16, ry, 166, ry + 34 }, 6, RGB(246, 248, 253));
        const COLORREF col = act ? kUAccent : RGB(74, 84, 102);
        UDrawNavGlyph(dc, i, 34, ry + 17, col);
        UTxt(dc, 48, ry, 92, 34, kCats[i], act ? g_uiBold : g_uiFont, col);
        wchar_t cnt[24] = {};
        swprintf_s(cnt, L"%d", UCatCount(i));
        UTxt(dc, 108, ry, 50, 34, cnt, g_uiFont, act ? kUAccent : RGB(126, 134, 152), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
    // 说明
    {
        const int dy = cardTop + 8 + 6 * 36 + 10;
        UTxt(dc, 24, dy, 130, 22, L"说明", g_uiBold, RGB(104, 114, 132));
        UFill(dc, 22, dy + 28, 160, dy + 29, kULine);
        const std::wstring note = g_uAppxLoading ? L"正在读取商店应用列表…\n数据来自于注册表与 Appx 包，卸载由软件自带的程序完成；卸载完成后会列出剩余项，可勾选清理。"
                                                 : L"数据来自于注册表与 Appx 包，卸载由软件自带的程序完成；卸载完成后会列出剩余项，可勾选清理。";
        RECT nr = { 22, dy + 36, 160, cardBot - 12 };
        HGDIOBJ of = SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(148, 156, 172));
        DrawTextW(dc, note.c_str(), (int)note.size(), &nr, DT_LEFT | DT_WORDBREAK | DT_EDITCONTROL);
        SelectObject(dc, of);
    }

    // ---------- 右侧主卡片
    const UCols c = UGetCols(W);
    const RECT mainc = { c.mainL, cardTop, c.mainR, cardBot };
    FillRoundSolid(dc, mainc, 8, RGB(255, 255, 255));
    StrokeRound(dc, mainc, 8, kUCardEdge);

    const int headTop = cardTop + 1, headBot = cardTop + 38;
    const int infoTop = cardBot - 36;
    const int rowsTop = headBot + 1, rowsBot = infoTop;

    // 表头
    UDrawCheck(dc, c.cbX, headTop + (headBot - headTop - 15) / 2, false, false);
    auto head = [&](int col, const wchar_t* t, int x, int w, UINT fmt) {
        const bool hot = UHot(x - 4, headTop, x + w + 4, headBot, UID_SORT, col);
        UTxt(dc, x, headTop, w, headBot - headTop, t, g_uiBold,
             col == g_uSortCol ? kUAccent : RGB(88, 98, 118), fmt);
        if (col == g_uSortCol) {
            const int tw = UTxtW(dc, t, g_uiBold);
            int ax = (fmt & DT_RIGHT) ? (x + w - tw - 14) : (x + tw + 5);
            const int ay = headTop + (headBot - headTop) / 2;
            if (DGpReady()) {
                Gdiplus::Graphics g(dc);
                g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                Gdiplus::SolidBrush br(GpColor(kUAccent));
                Gdiplus::PointF tri[3];
                if (g_uSortAsc) { tri[0] = { (float)ax, (float)ay + 2.5f }; tri[1] = { (float)ax + 8, (float)ay + 2.5f }; tri[2] = { (float)ax + 4, (float)ay - 3.5f }; }
                else { tri[0] = { (float)ax, (float)ay - 2.5f }; tri[1] = { (float)ax + 8, (float)ay - 2.5f }; tri[2] = { (float)ax + 4, (float)ay + 3.5f }; }
                g.FillPolygon(&br, tri, 3);
            }
        }
        (void)hot;
    };
    head(0, L"软件名称", c.nameX, c.sizeR - c.nameX - 96, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    head(1, L"大小", c.sizeR - 90, 90, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    head(2, L"版本", c.verX, c.pubX - c.verX - 10, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    head(3, L"发行商", c.pubX, c.dateX - c.pubX - 10, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    head(4, L"安装日期", c.dateX, c.typeX - c.dateX - 10, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    head(5, L"类型", c.typeX, c.right - c.typeX + 4, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // 行区域
    const int rowH = 34;
    const int total = (int)g_uView.size();
    const int contentH = total * rowH;
    g_uScrollMax = std::max(0, contentH - (rowsBot - rowsTop));
    if (g_uScroll < 0) g_uScroll = 0;
    if (g_uScroll > g_uScrollMax) g_uScroll = g_uScrollMax;
    const int saved = SaveDC(dc);
    IntersectClipRect(dc, c.mainL + 1, rowsTop, c.mainR - 1, rowsBot);
    for (int r = 0; r < total; ++r) {
        const int y = rowsTop - g_uScroll + r * rowH;
        if (y + rowH <= rowsTop || y >= rowsBot) continue;
        const int ai = g_uView[r];
        if (ai < 0 || ai >= (int)g_uApps.size()) continue;
        const UApp& a = g_uApps[ai];
        const bool sel = (ai == g_uSel);
        const bool hotRow = g_uMouseOn && g_uMouse.x >= c.mainL + 1 && g_uMouse.x < c.mainR - 1 &&
                            g_uMouse.y >= std::max(y, rowsTop) && g_uMouse.y < std::min(y + rowH, rowsBot);
        const int vt = std::max(y, rowsTop), vb = std::min(y + rowH, rowsBot);
        UHot(c.mainL + 1, vt, c.mainR - 1, vb, UID_ROW, ai);
        if (sel) UFill(dc, c.mainL + 1, y, c.mainR - 1, y + rowH, kUAccentBg);
        else if (hotRow) UFill(dc, c.mainL + 1, y, c.mainR - 1, y + rowH, RGB(248, 249, 254));
        const bool hotChk = UHot(c.cbX - 4, y + 5, c.cbX + 20, y + rowH - 5, UID_CHK, ai);
        UDrawCheck(dc, c.cbX, y + (rowH - 15) / 2, a.checked, hotChk);
        UDrawAppIcon(dc, a, c.iconX, y + (rowH - 20) / 2, 20);
        UTxt(dc, c.nameX, y, c.sizeR - 96 - c.nameX - 2, rowH, a.name, g_uiFont, kUText);
        UTxt(dc, c.sizeR - 90, y, 90, rowH, a.sizeText.empty() ? L"—" : a.sizeText, g_uiFont, RGB(70, 78, 94),
             DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        UTxt(dc, c.verX, y, c.pubX - c.verX - 10, rowH, a.version.empty() ? L"—" : a.version, g_uiFont, RGB(122, 130, 148));
        UTxt(dc, c.pubX, y, c.dateX - c.pubX - 10, rowH, a.publisher.empty() ? L"—" : a.publisher, g_uiFont, RGB(104, 114, 132));
        UTxt(dc, c.dateX, y, c.typeX - c.dateX - 10, rowH, a.date.empty() ? L"—" : a.date, g_uiFont, RGB(126, 134, 150));
        UTxt(dc, c.typeX, y, c.right - c.typeX + 4, rowH, UTypeText(a), g_uiFont, RGB(126, 134, 150));
        if (!sel) UFill(dc, c.mainL + 12, y + rowH - 1, c.mainR - 12, y + rowH, kULine);
    }
    if (total == 0) {
        const std::wstring empty = InterlockedCompareExchange(&g_uScanBusy, 0, 0) ? L"正在扫描已安装软件…"
                                  : (g_uAppxLoading && g_uCat == 1 ? L"正在读取商店应用列表…"
                                  : (g_uQuery.empty() ? L"当前分类下没有软件" : L"没有找到匹配的软件"));
        UTxt(dc, c.mainL, rowsTop, c.mainW, rowsBot - rowsTop, empty, g_uiFont, kUText3,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    RestoreDC(dc, saved);
    UDrawScrollbar(dc, c.mainR - 12, rowsTop, rowsBot, contentH);

    // 表头 / 底栏分隔线
    UFill(dc, c.mainL + 1, headBot, c.mainR - 1, headBot + 1, kULine);
    UFill(dc, c.mainL + 1, infoTop, c.mainR - 1, infoTop + 1, kULine);

    // 底栏：安装位置 + 卸载命令
    {
        const UApp* sel = (g_uSel >= 0 && g_uSel < (int)g_uApps.size()) ? &g_uApps[(size_t)g_uSel] : nullptr;
        int x = c.mainL + 16;
        const int barY = infoTop + 1, barH = cardBot - infoTop - 1;
        UTxt(dc, x, barY, 60, barH, L"安装位置", g_uiFont, kUText3);
        x += UTxtW(dc, L"安装位置", g_uiFont) + 10;
        std::wstring loc = L"—";
        if (sel) {
            if (!sel->installLoc.empty()) loc = sel->installLoc;
            else if (sel->isAppx) loc = L"（系统商店应用）";
        }
        const int locW = std::min(UTxtW(dc, loc, g_uiFont) + 4, std::max(60, (int)(c.mainW * 0.22)));
        UTxt(dc, x, barY, locW, barH, loc, g_uiFont, kUVal, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        x += locW + 26;
        UTxt(dc, x, barY, 60, barH, L"卸载命令", g_uiFont, kUText3);
        x += UTxtW(dc, L"卸载命令", g_uiFont) + 10;
        std::wstring cmd = L"—";
        if (sel) {
            cmd = UCommandOf(*sel);
            if (cmd.empty()) cmd = sel->cat == 3 ? L"（无卸载命令，将清理注册表残留登记）" : L"—";
        }
        UTxt(dc, x, barY, std::max(0, c.right - x), barH, cmd, g_uiFont, kUVal,
             DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
    }

    // 底部统计
    {
        wchar_t st[128] = {};
        swprintf_s(st, L"共 %d 个程序 · 当前显示 %d", UCatCount(4), total);
        UTxt(dc, 12, H - 24, 340, 22, st, g_uiFont, RGB(118, 126, 144));
    }

    UDrawToast(dc, W, H);

    // 后台任务进行中：界面仍可重绘/响应，中间显示轻量提示卡片（关闭窗口也允许）
    if (InterlockedCompareExchange(&g_uBusyTask, 0, 0)) {
        const std::wstring tip = g_uBusyText.empty() ? L"正在处理，请稍候…" : g_uBusyText;
        const int tw = UTxtW(dc, tip, g_uiBold ? g_uiBold : g_uiFont);
        const int bw = std::max(240, std::min(W - 60, tw + 56)), bh = 68;
        RECT br = { (W - bw) / 2, (H - bh) / 2, (W + bw) / 2, (H + bh) / 2 };
        FillRoundSolid(dc, br, 12, RGB(255, 255, 255));
        StrokeRound(dc, br, 12, RGB(196, 205, 224));
        UTxt(dc, br.left + 20, br.top, bw - 40, bh, tip, g_uiBold ? g_uiBold : g_uiFont, kUText,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // 记录当前悬停项（供鼠标移动时判断是否需要重绘）
    g_uHoverId = 0;
    g_uHoverParam = 0;
    if (g_uMouseOn) {
        for (int i = (int)g_uHot.size() - 1; i >= 0; --i) {
            if (PtInRect(&g_uHot[i].r, g_uMouse)) { g_uHoverId = g_uHot[i].id; g_uHoverParam = g_uHot[i].param; break; }
        }
    }
    mp.End();
    EndPaint(hwnd, &ps);
}

URegion* UHitHot(POINT p) {
    for (int i = (int)g_uHot.size() - 1; i >= 0; --i)
        if (PtInRect(&g_uHot[i].r, p)) return &g_uHot[i];
    return nullptr;
}

void UScrollBy(int delta) {
    g_uScroll = std::max(0, std::min(g_uScroll + delta, g_uScrollMax));
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

bool UOnThumb(POINT p, int W, int H, int& thumbTop, int& thumbH, int& trackTop, int& trackBot) {
    const UCols c = UGetCols(W);
    trackTop = 72 + 39;
    trackBot = (H - 24) - 36;
    const int trackH = trackBot - trackTop;
    if (g_uScrollMax <= 0 || trackH < 30) return false;
    thumbH = std::max(30, trackH * trackH / (trackH + g_uScrollMax));
    thumbTop = trackTop + (trackH - thumbH) * g_uScroll / g_uScrollMax;
    return p.x >= c.mainR - 16 && p.x <= c.mainR - 2 && p.y >= trackTop && p.y <= trackBot;
}

void UPlaceSearchEdit(int W) {
    if (!g_uSearch) return;
    const RECT sb = URectSearch(W);
    MoveWindow(g_uSearch, sb.left + 34, sb.top + 5, std::max(60, (int)(sb.right - sb.left) - 44), (int)(sb.bottom - sb.top) - 10, TRUE);
}

// ---------------------------------------------------------------- 窗口过程
LRESULT CALLBACK UninstallerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    {
        LRESULT capOut = 0;
        if (CaptionShortcutProc(hwnd, msg, wp, lp, 3, capOut)) return capOut;
    }
    switch (msg) {
    case WM_CREATE: {
        g_uHwnd = hwnd;
        EnsureUiFonts();
        g_uPlaceholder = true;
        g_uQuery.clear();
        g_uCat = 0;
        g_uSortCol = 0;
        g_uSortAsc = true;
        g_uSel = -1;
        g_uScroll = 0;
        g_uToast.clear();
        g_uDraggingThumb = false;
        g_uMouseOn = false;
        g_uRefreshAt = 0;
        g_uPendingAppxClean.clear();
        {
            std::lock_guard<std::mutex> lk(g_uMonMutex);
            g_uMonPendingReport.clear();
        }
        g_uSearch = CreateWindowExW(0, L"EDIT", L"在已安装软件中搜索...", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                    0, 0, 0, 0, hwnd, (HMENU)1001, nullptr, nullptr);
        if (g_uSearch) {
            SendMessageW(g_uSearch, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, 0);
            SetFont(g_uSearch, g_uiFont);
        }
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        UPlaceSearchEdit(std::max(900, (int)rc.right));
        SetTimer(hwnd, 3, 250, nullptr);
        UninstallerScan();
        PostMessageW(hwnd, WM_APP + 20, 0, 0);
        // --force-path / --monitor-path 需要等后台首次扫描完成后再定位软件（UApplyRegistryScan 里投递 WM_APP+25）
        return 0;
    }
    case WM_APP + 20:
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_APP + 30:
        UApplyRegistryScan((UScanOut*)lp);
        return 0;
    case WM_APP + 31: {
        auto* t = (UAsyncTask*)lp;
        InterlockedExchange(&g_uBusyTask, 0);
        g_uBusyText.clear();
        std::function<void()> done;
        if (t) { done = std::move(t->uiDone); delete t; }
        if (g_uHwnd == hwnd) InvalidateRect(hwnd, nullptr, FALSE);
        if (done) done();
        return 0;
    }
    case WM_APP + 21: {
        g_uAppxLoading = false;
        UApplyAppx();
        URebuildView(true);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_APP + 22: {
        const bool appxOk = g_uAppxUnResult.empty();
        if (appxOk) {
            if (!g_uPendingAppxClean.empty()) {
                auto targets = std::move(g_uPendingAppxClean);
                g_uPendingAppxClean.clear();
                UStartResidualScan(std::move(targets), {});
            } else {
                UToast(L"商店应用移除完成");
            }
        } else {
            g_uPendingAppxClean.clear();
            MessageBoxW(hwnd, (L"移除商店应用时出错：\n\n" + g_uAppxUnResult).c_str(), L"卸载失败",
                        MB_OK | MB_ICONWARNING);
        }
        g_uRefreshAt = GetTickCount64() + 600;
        return 0;
    }
    case WM_APP + 25: {
        if (!g_uMonitorPath.empty()) {
            const std::wstring p = g_uMonitorPath;
            g_uMonitorPath.clear();
            UStartInstallMonitor(p);
        }
        if (!g_uForcePath.empty()) {
            const std::wstring fp = LowerStr(g_uForcePath);
            g_uForcePath.clear();
            int found = -1;
            for (int i = 0; i < (int)g_uApps.size(); ++i) {
                const auto& a = g_uApps[(size_t)i];
                if (a.isAppx || a.installLoc.empty()) continue;
                std::wstring loc = LowerStr(UEnvExpand(a.installLoc));
                while (loc.size() > 3 && (loc.back() == L'\\' || loc.back() == L'/')) loc.pop_back();
                if (!loc.empty() && fp.rfind(loc + L"\\", 0) == 0) { found = i; break; }
            }
            if (found >= 0) {
                g_uCat = g_uApps[(size_t)found].cat;
                g_uSel = found;
                for (auto& a : g_uApps) a.checked = false;
                g_uApps[(size_t)found].checked = true;
                URebuildView();
                InvalidateRect(hwnd, nullptr, FALSE);
                UninstallerDoForceUninstall();
            } else {
                MessageBoxW(hwnd, L"未找到与右键文件关联的已安装软件。\n\n请在列表中手动选中软件后点击「更多工具 → 强制卸载」。",
                            L"强制卸载", MB_OK | MB_ICONINFORMATION);
            }
        }
        return 0;
    }
    case WM_APP + 26: {
        std::wstring rep;
        {
            std::lock_guard<std::mutex> lk(g_uMonMutex);
            rep.swap(g_uMonPendingReport);
        }
        if (!rep.empty()) {
            UToast(L"安装监视完成");
            MessageBoxW(hwnd, rep.c_str(), L"安装监视", MB_OK | MB_ICONINFORMATION);
            g_uRefreshAt = GetTickCount64() + 600;
        }
        return 0;
    }
    case WM_SIZE: {
        if (wp != SIZE_MINIMIZED) {
            RECT rc = {};
            GetClientRect(hwnd, &rc);
            UPlaceSearchEdit(std::max(900, (int)rc.right));
            LayoutToolShortcutButton(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 900;
        mmi->ptMinTrackSize.y = 580;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        UninstallerPaint(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == 3) {
            const ULONGLONG now = GetTickCount64();
            bool dirty = false;
            if (!g_uToast.empty() && now >= g_uToastUntil) { g_uToast.clear(); dirty = true; }
            if (g_uRefreshAt && now >= g_uRefreshAt) {
                g_uRefreshAt = 0;
                if (!g_uAppxLoading) UninstallerScan();
            }
            if (dirty) InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_uMouse = p;
        g_uMouseOn = true;
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        if (g_uDraggingThumb) {
            RECT rc = {};
            GetClientRect(hwnd, &rc);
            const int W = std::max(900, (int)rc.right), H = std::max(580, (int)rc.bottom);
            int thumbTop = 0, thumbH = 0, tt = 0, tb = 0;
            if (UOnThumb(p, W, H, thumbTop, thumbH, tt, tb) && (tb - tt - thumbH) > 0) {
                const int ns = g_uDragStartScroll + (p.y - g_uDragStartY) * g_uScrollMax / (tb - tt - thumbH);
                g_uScroll = std::max(0, std::min(ns, g_uScrollMax));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        URegion* h = UHitHot(p);
        const int nid = h ? h->id : 0, npar = h ? h->param : 0;
        if (nid != g_uHoverId || npar != g_uHoverParam) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_uMouseOn = false;
        g_uMouse.x = g_uMouse.y = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p = {};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            if (UHitHot(p)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN: {
        if (InterlockedCompareExchange(&g_uBusyTask, 0, 0)) return 0;   // 后台任务进行中，忽略重复点击
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        const int W = std::max(900, (int)rc.right), H = std::max(580, (int)rc.bottom);
        int thumbTop = 0, thumbH = 0, tt = 0, tb = 0;
        if (UOnThumb(p, W, H, thumbTop, thumbH, tt, tb)) {
            if (p.y >= thumbTop && p.y <= thumbTop + thumbH) {
                g_uDraggingThumb = true;
                g_uDragStartY = p.y;
                g_uDragStartScroll = g_uScroll;
                SetCapture(hwnd);
            } else if (tb - tt - thumbH > 0) {
                g_uScroll = std::max(0, std::min((int)((p.y - tt - thumbH / 2) * g_uScrollMax / (tb - tt - thumbH)), g_uScrollMax));
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        URegion* h = UHitHot(p);
        if (!h) return 0;
        const int id = h->id, par = h->param;
        if (id == UID_BTN) {
            const RECT btnRect = h->r;
            switch (par) {
            case UBTN_REFRESH: UninstallerScan(); UToast(L"正在刷新软件列表…"); break;
            case UBTN_UNINSTALL: UninstallerDoUninstall(); break;
            case UBTN_CLEAN: UninstallerDoJunkClean(); break;
            case UBTN_TOOLS: {
                POINT pt = { btnRect.left, btnRect.bottom };
                ClientToScreen(hwnd, &pt);
                UninstallerShowToolsMenu(hwnd, pt);
                break;
            }
            case UBTN_DESKTOP: UninstallerSendToDesktop(); break;
            case UBTN_OPENLOC: UninstallerOpenLocation(); break;
            case UBTN_COPYCMD: UninstallerCopyCommand(); break;
            case UBTN_EXPORT: UninstallerExportList(); break;
            default: break;
            }
        } else if (id == UID_NAV) {
            if (g_uCat != par) { g_uCat = par; URebuildView(); }
        } else if (id == UID_SORT) {
            if (g_uSortCol == par) g_uSortAsc = !g_uSortAsc;
            else { g_uSortCol = par; g_uSortAsc = true; }
            URebuildView(true);
        } else if (id == UID_CHK) {
            if (par >= 0 && par < (int)g_uApps.size()) {
                g_uApps[(size_t)par].checked = !g_uApps[(size_t)par].checked;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        } else if (id == UID_ROW) {
            if (par >= 0 && par < (int)g_uApps.size()) {
                g_uSel = par;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_uDraggingThumb) {
            g_uDraggingThumb = false;
            if (GetCapture() == hwnd) ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        URegion* h = UHitHot(p);
        if (h && h->id == UID_ROW) {
            if (h->param >= 0 && h->param < (int)g_uApps.size()) g_uSel = h->param;
            UninstallerOpenLocation();
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        UScrollBy(-(delta / 120) * 34 * 3);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, RGB(255, 255, 255));
        SetTextColor(dc, g_uPlaceholder ? RGB(158, 166, 180) : RGB(28, 36, 50));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == 1001) {
            if (code == EN_SETFOCUS) {
                if (g_uPlaceholder) {
                    g_uPlaceholder = false;
                    SetWindowTextW(g_uSearch, L"");
                    InvalidateRect(g_uSearch, nullptr, TRUE);
                }
                InvalidateRect(hwnd, nullptr, FALSE);   // 搜索框描边高亮
            } else if (code == EN_KILLFOCUS) {
                wchar_t buf[8] = {};
                GetWindowTextW(g_uSearch, buf, 8);
                if (!buf[0]) {
                    g_uPlaceholder = true;
                    SetWindowTextW(g_uSearch, L"在已安装软件中搜索...");
                    InvalidateRect(g_uSearch, nullptr, TRUE);
                }
                InvalidateRect(hwnd, nullptr, FALSE);
            } else if (code == EN_CHANGE) {
                if (!g_uPlaceholder) {
                    wchar_t buf[256] = {};
                    GetWindowTextW(g_uSearch, buf, 256);
                    g_uQuery = buf;
                    URebuildView();
                }
            }
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 3);
        UDestroyIcons();
        g_uApps.clear();
        if (g_uSearch) { g_uSearch = nullptr; }
        if (g_uHwnd == hwnd) g_uHwnd = nullptr;
        if (g_standaloneTool) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ================================================================ 驱动安装（3A 驱动大师）
// 界面与交互对齐 360 驱动大师：
//   左侧导航：全面诊断 / 驱动安装 / 驱动管理 / 驱动搜索 / 硬件信息
//   全面诊断：扫描进度 → 诊断结果（正常 / 修复 / 忽略 / 一键修复）
//   驱动安装：Windows Update 检测可升级驱动 → 勾选 / 单个升级 / 一键安装 / 稳定·最新模式
//   驱动管理：驱动备份 / 驱动还原 / 驱动卸载（导出、还原、删除第三方驱动包）
//   驱动搜索：按品牌或型号搜索驱动（本地缓存 + 微软更新目录）
//   硬件信息：系统、处理器、内存、显卡、主板、BIOS、系统盘
static const COLORREF kDTxt      = RGB(32, 38, 48);
static const COLORREF kDTxtSub   = RGB(128, 134, 144);
static const COLORREF kDLine     = RGB(238, 240, 243);
static const COLORREF kDSideBg   = RGB(247, 248, 250);
static const COLORREF kDBlue     = RGB(43, 146, 230);
static const COLORREF kDBlueTxt  = RGB(38, 128, 220);
static const COLORREF kDGreen    = RGB(31, 186, 110);
static const COLORREF kDGreenTxt = RGB(24, 168, 98);
static const COLORREF kDRed      = RGB(240, 82, 64);
static const COLORREF kDOrange   = RGB(255, 150, 44);
static const COLORREF kDTagBlue  = RGB(64, 150, 242);
static const int kDNavW = 190;

struct DDev {
    std::wstring name, cls, clsEn, version, provider, date, inf;
    ULONG problem = 0;
    int glyph = 10;
};
struct DUpd {
    std::wstring title, model, maker, clsEn, cls, version, tag, sizeText;
    unsigned long long sizeBytes = 0;
    double sizeMB = 0;
    bool selected = false;
    bool beta = false;
    int glyph = 10;
};
struct DPkg {
    std::wstring oem, infPath, clsEn, cls, desc, provider, version, backupInf;
    bool backedUp = false;
    bool selected = false;
};
struct DDiag {
    std::wstring title, desc, detail;
    int state = -1;   // -1 待检 / 0 正常 / 1 异常 / 2 已忽略
    bool fixable = true;
};
struct DRegion { RECT r; int id, param; };

const wchar_t* kDClass = L"WmDriverInstallerWnd";
HWND g_dHwnd = nullptr;
HWND g_dSearchEdit = nullptr;
WNDPROC g_dEditOldProc = nullptr;
HFONT g_dEditFont = nullptr;

int g_dPage = 0;              // 0 全面诊断 1 驱动安装 2 驱动管理 3 驱动搜索 4 硬件信息
int g_dMgrTab = 0;            // 0 驱动备份 1 驱动还原 2 驱动卸载
int g_dScroll[5] = { 0, 0, 0, 0, 0 };
int g_dMaxScroll[5] = { 0, 0, 0, 0, 0 };
std::vector<DRegion> g_dHot;
POINT g_dMouse = { -1, -1 };
bool g_dMouseOn = false;
int g_dHoverId = 0, g_dHoverParam = 0;

std::vector<DDev> g_dDevs;
std::vector<DUpd> g_dUpd;
std::vector<DPkg> g_dPkgs;
std::vector<DDiag> g_diag;

// 诊断扫描
bool g_diagScanning = false;
int g_diagProgress = 0;
int g_diagMode = 0;           // 0 扫描中 / 1 完成 / 2 已取消
ULONGLONG g_diagRecheckAt = 0;

// 驱动更新（Windows Update）
bool g_wuLoading = false, g_wuLoaded = false, g_wuAutoInstall = false, g_wuSearchAfter = false;
std::wstring g_wuErr;
std::vector<DUpd> g_wuTmpList;
std::wstring g_wuTmpErr;
bool g_dModeLatest = false;

// 搜索页
int g_dSearchCat = 0;
bool g_dSearchComboOpen = false;
bool g_dSearchBusy = false, g_dSearchDone = false;
std::wstring g_dSearchKw;
std::vector<int> g_dSearchRes;

// 后台操作（安装 / 备份 / 还原 / 卸载）
enum { OP_NONE = 0, OP_INSTALL, OP_BACKUP, OP_RESTORE, OP_UNINSTALL };
int g_dOp = OP_NONE;
std::wstring g_dOpLog, g_dOpDesc;
std::wstring g_dOpExit;                 // 提权辅助进程写回的退出结果文件
int g_dOpStage = 0;                     // 安装阶段：0 无 / 1 检索驱动更新 / 2 下载驱动 / 3 安装驱动
unsigned long long g_dOpGot = 0;        // 下载已获取字节
unsigned long long g_dOpTotal = 0;      // 下载总字节
ULONGLONG g_dOpStart = 0;
std::wstring g_dToast;
ULONGLONG g_dToastUntil = 0;

enum {
    ID_NAV = 100, ID_MGRTAB,
    ID_BTN_CANCEL_SCAN, ID_BTN_RESCAN_DIAG, ID_BTN_FIXALL, ID_ROW_FIX, ID_ROW_IGNORE,
    ID_BTN_INSTALL_ALL, ID_BTN_RECHECK, ID_CHK_ALL_UPD, ID_CHK_UPD, ID_BTN_UPGRADE, ID_DEV_FIX,
    ID_MODE_STABLE, ID_MODE_LATEST,
    ID_CHK_ALL_PKG, ID_CHK_PKG, ID_BTN_BACKUP_ONE, ID_BTN_BACKUP_ALL, ID_BTN_RESTORE, ID_BTN_DELBK,
    ID_BTN_UNINSTALL, ID_BTN_OPENBK, ID_BTN_DEVMGR,
    ID_BTN_SEARCH, ID_COMBO, ID_COMBO_ITEM, ID_BTN_DLDIR, ID_LINK_CATALOG, ID_BTN_RESULT_INSTALL,
    ID_BTN_HW_REFRESH
};

// ---------------------------------------------------------------- 基础绘制辅助
void DFill(HDC dc, int l, int t, int r, int b, COLORREF c) {
    RECT rc = { l, t, r, b };
    HBRUSH br = CreateSolidBrush(c);
    FillRect(dc, &rc, br);
    DeleteObject(br);
}

int DTxtW(HDC dc, const std::wstring& s, HFONT f) {
    HGDIOBJ of = SelectObject(dc, f ? f : g_uiFont);
    SIZE sz = {};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    if (of) SelectObject(dc, of);
    return sz.cx;
}

void DTxt(HDC dc, int x, int y, int w, int h, const std::wstring& s, HFONT f, COLORREF col,
          UINT fmt = DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS) {
    RECT rc = { x, y, x + w, y + h };
    HGDIOBJ of = SelectObject(dc, f ? f : g_uiFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, s.c_str(), (int)s.size(), &rc, fmt);
    if (of) SelectObject(dc, of);
}

bool DHot(int x, int y, int w, int h, int id, int param) {
    DRegion hh;
    hh.r = { x, y, x + w, y + h };
    hh.id = id; hh.param = param;
    g_dHot.push_back(hh);
    return g_dMouseOn && PtInRect(&hh.r, g_dMouse);
}

void DCircle(HDC dc, int cx, int cy, int r, COLORREF fill) {
    if (r <= 0) return;
    if (DGpReady()) {
        Gdiplus::Graphics g(dc);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
        Gdiplus::SolidBrush br(GpColor(fill));
        g.FillEllipse(&br, (float)(cx - r), (float)(cy - r), (float)(r * 2), (float)(r * 2));
        return;
    }
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pn = CreatePen(PS_SOLID, 1, fill);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pn);
    Ellipse(dc, cx - r, cy - r, cx + r + 1, cy + r + 1);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pn);
}

void DCheck(HDC dc, int x, int y, bool on, bool enabled, bool hot) {
    RECT r = { x, y, x + 18, y + 18 };
    if (!enabled) {
        FillRoundSolid(dc, r, 3, RGB(244, 246, 248));
        StrokeRound(dc, r, 3, RGB(220, 224, 230));
        return;
    }
    if (on) {
        FillRoundSolid(dc, r, 3, kDGreen);
        if (DGpReady()) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), 2.0f);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            pen.SetLineJoin(Gdiplus::LineJoinRound);
            const Gdiplus::PointF ck[] = { { (float)x + 4.5f, (float)y + 9.0f },
                                           { (float)x + 7.8f, (float)y + 12.6f },
                                           { (float)x + 13.4f, (float)y + 5.6f } };
            g.DrawLines(&pen, ck, 3);
        }
    } else {
        FillRoundSolid(dc, r, 3, RGB(255, 255, 255));
        StrokeRound(dc, r, 3, hot ? kDGreen : RGB(196, 201, 210));
    }
}

void DRadio(HDC dc, int x, int y, bool on, bool hot) {
    const int cx = x + 7, cy = y + 7;
    DCircle(dc, cx, cy, 7, on ? kDGreen : (hot ? RGB(150, 210, 180) : RGB(190, 196, 206)));
    DCircle(dc, cx, cy, 5, RGB(255, 255, 255));
    if (on) DCircle(dc, cx, cy, 4, kDGreen);
}

void DButton(HDC dc, int x, int y, int w, int h, const std::wstring& label, int style, bool enabled, bool hot) {
    // style: 0 主按钮(绿) 1 描边 2 红色描边 3 链接蓝 4 链接灰 5 淡绿禁用主按钮
    RECT r = { x, y, x + w, y + h };
    if (style == 0) {
        FillRoundSolid(dc, r, 4, hot ? RGB(24, 168, 96) : kDGreen);
        DTxt(dc, x, y, w, h, label, g_uiBody ? g_uiBody : g_uiFont, RGB(255, 255, 255),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (style == 5) {
        FillRoundSolid(dc, r, 4, RGB(160, 224, 190));
        DTxt(dc, x, y, w, h, label, g_uiBody ? g_uiBody : g_uiFont, RGB(255, 255, 255),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (style == 1) {
        FillRoundSolid(dc, r, 4, hot && enabled ? RGB(246, 252, 249) : RGB(255, 255, 255));
        StrokeRound(dc, r, 4, !enabled ? RGB(228, 231, 236) : (hot ? kDGreen : RGB(206, 211, 220)));
        DTxt(dc, x, y, w, h, label, g_uiBody ? g_uiBody : g_uiFont,
             !enabled ? RGB(176, 182, 192) : (hot ? kDGreenTxt : RGB(52, 60, 72)),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else if (style == 2) {
        FillRoundSolid(dc, r, 4, hot && enabled ? RGB(255, 244, 242) : RGB(255, 255, 255));
        StrokeRound(dc, r, 4, !enabled ? RGB(232, 214, 211) : (hot ? kDRed : RGB(238, 160, 150)));
        DTxt(dc, x, y, w, h, label, g_uiBody ? g_uiBody : g_uiFont,
             !enabled ? RGB(190, 176, 174) : kDRed, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    } else {
        const COLORREF c = !enabled ? RGB(180, 186, 196) : (style == 3 ? (hot ? RGB(20, 100, 200) : kDBlueTxt)
                                                                     : (hot ? RGB(84, 92, 106) : RGB(150, 156, 166)));
        DTxt(dc, x, y, w, h, label, g_uiBody ? g_uiBody : g_uiFont, c, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        if (hot && enabled && style == 3) {
            const int tw = DTxtW(dc, label, g_uiBody ? g_uiBody : g_uiFont);
            DFill(dc, x + (w - tw) / 2, y + h / 2 + 9, x + (w + tw) / 2, y + h / 2 + 10, c);
        }
    }
}

// 圆形底 + 白色设备图标（kind：0 主板 1 声卡 2 显卡 3 网卡 4 蓝牙 5 打印机 6 摄像头 7 USB 8 键鼠 9 磁盘 10 其他）
// 全部改用 GDI+ 抗锯齿描边（圆头圆角），消除 GDI 线条的阶梯毛边。
void DGlyph(HDC dc, int kind, int cx, int cy, COLORREF circle) {
    if (!DGpReady()) return;
    const int R = 19;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    {
        Gdiplus::SolidBrush br(GpColor(circle));
        g.FillEllipse(&br, (float)(cx - R), (float)(cy - R), (float)(R * 2), (float)(R * 2));
    }
    Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), 2.0f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    auto line = [&](float x1, float y1, float x2, float y2) { g.DrawLine(&pen, x1, y1, x2, y2); };
    auto rrect = [&](float x, float y, float w, float h, float r) {
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, x, y, w, h, r);
        g.DrawPath(&pen, &p);
    };
    auto ell = [&](float x, float y, float w, float h) { g.DrawEllipse(&pen, x, y, w, h); };
    auto poly = [&](const Gdiplus::PointF* pts, int n, bool closed) {
        if (closed) g.DrawPolygon(&pen, pts, n);
        else g.DrawLines(&pen, pts, n);
    };
    const float fx = (float)cx, fy = (float)cy;
    switch (kind) {
    case 0:   // 主板：芯片 + 两侧引脚
        rrect(fx - 8.5f, fy - 8.5f, 17, 17, 3.5f);
        rrect(fx - 3.5f, fy - 3.5f, 7, 7, 2.0f);
        line(fx - 8.5f, fy - 4.5f, fx - 11.5f, fy - 4.5f);
        line(fx - 8.5f, fy + 4.5f, fx - 11.5f, fy + 4.5f);
        line(fx + 8.5f, fy - 4.5f, fx + 11.5f, fy - 4.5f);
        line(fx + 8.5f, fy + 4.5f, fx + 11.5f, fy + 4.5f);
        break;
    case 1: { // 声卡：喇叭 + 声波
        const Gdiplus::PointF spk[] = { { fx - 9.0f, fy - 3.0f }, { fx - 4.5f, fy - 3.0f }, { fx + 0.5f, fy - 8.0f },
                                        { fx + 0.5f, fy + 8.0f }, { fx - 4.5f, fy + 3.0f } };
        poly(spk, 5, true);
        g.DrawArc(&pen, fx - 4.5f, fy - 6.0f, 9.0f, 12.0f, -48.0f, 96.0f);
        g.DrawArc(&pen, fx - 7.0f, fy - 10.0f, 15.0f, 20.0f, -48.0f, 96.0f);
        break;
    }
    case 2:   // 显卡：显示器
        rrect(fx - 10.5f, fy - 8.5f, 21, 13, 3.0f);
        line(fx, fy + 4.5f, fx, fy + 8.5f);
        line(fx - 5.5f, fy + 8.5f, fx + 5.5f, fy + 8.5f);
        break;
    case 3:   // 网卡：地球
        ell(fx - 8.5f, fy - 8.5f, 17, 17);
        ell(fx - 4.2f, fy - 8.5f, 8.4f, 17);
        line(fx - 8.5f, fy, fx + 8.5f, fy);
        break;
    case 4: { // 蓝牙
        const Gdiplus::PointF bt[] = { { fx - 4.0f, fy - 4.5f }, { fx + 5.0f, fy + 4.0f }, { fx, fy + 9.0f },
                                       { fx, fy - 9.0f }, { fx + 5.0f, fy - 4.0f }, { fx - 4.0f, fy + 4.5f } };
        poly(bt, 6, false);
        break;
    }
    case 5:   // 打印机
        rrect(fx - 9.5f, fy - 1.5f, 19, 8.0f, 2.0f);
        rrect(fx - 5.5f, fy - 8.5f, 11, 7.0f, 1.5f);
        rrect(fx - 5.5f, fy + 3.0f, 11, 5.5f, 1.5f);
        break;
    case 6: { // 摄像头
        rrect(fx - 9.5f, fy - 5.5f, 19, 12.5f, 3.5f);
        ell(fx - 4.0f, fy - 3.5f, 8.0f, 8.0f);
        const Gdiplus::PointF bump[] = { { fx - 4.0f, fy - 5.5f }, { fx - 2.0f, fy - 8.5f }, { fx + 2.0f, fy - 8.5f }, { fx + 4.0f, fy - 5.5f } };
        poly(bump, 4, false);
        break;
    }
    case 7: { // USB
        line(fx, fy + 9.0f, fx, fy - 9.0f);
        const Gdiplus::PointF ar[] = { { fx - 4.5f, fy - 4.5f }, { fx, fy - 9.0f }, { fx + 4.5f, fy - 4.5f } };
        poly(ar, 3, false);
        break;
    }
    case 8:   // 键盘
        rrect(fx - 10.0f, fy - 6.5f, 20, 13, 2.5f);
        line(fx - 5.0f, fy - 2.0f, fx + 5.0f, fy - 2.0f);
        line(fx - 5.0f, fy + 2.0f, fx + 5.0f, fy + 2.0f);
        break;
    case 9:   // 磁盘
        rrect(fx - 9.5f, fy - 7.5f, 19, 15, 3.5f);
        ell(fx - 3.0f, fy - 3.0f, 6.0f, 6.0f);
        line(fx + 5.0f, fy + 4.0f, fx + 7.0f, fy + 4.0f);
        break;
    default:  // 芯片 / 其他
        rrect(fx - 7.5f, fy - 7.5f, 15, 15, 3.0f);
        rrect(fx - 3.5f, fy - 3.5f, 7, 7, 1.5f);
        line(fx - 7.5f, fy - 3.5f, fx - 11.0f, fy - 3.5f);
        line(fx - 7.5f, fy + 3.5f, fx - 11.0f, fy + 3.5f);
        line(fx + 7.5f, fy - 3.5f, fx + 11.0f, fy - 3.5f);
        line(fx + 7.5f, fy + 3.5f, fx + 11.0f, fy + 3.5f);
        break;
    }
}

// 状态圆标：ok=true 绿色对勾；false 红色感叹号（GDI+ 抗锯齿）
void DStatusRound(HDC dc, int cx, int cy, int r, bool ok, bool neutral = false) {
    if (!DGpReady() || r <= 0) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    const COLORREF bg = neutral ? RGB(168, 176, 188) : (ok ? RGB(34, 180, 110) : kDRed);
    {
        Gdiplus::SolidBrush br(GpColor(bg));
        g.FillEllipse(&br, (float)(cx - r), (float)(cy - r), (float)(r * 2), (float)(r * 2));
    }
    Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), (float)std::max(2, r / 7));
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy, fr = (float)r;
    if (neutral) {
        g.DrawLine(&pen, fx - fr * 0.5f, fy, fx + fr * 0.5f, fy);
    } else if (ok) {
        const Gdiplus::PointF pts[] = { { fx - fr * 0.44f, fy + fr * 0.02f },
                                        { fx - fr * 0.10f, fy + fr * 0.36f },
                                        { fx + fr * 0.48f, fy - fr * 0.32f } };
        g.DrawLines(&pen, pts, 3);
    } else {
        g.DrawLine(&pen, fx, fy - fr * 0.46f, fx, fy + fr * 0.14f);
        Gdiplus::SolidBrush wb(Gdiplus::Color(255, 255, 255, 255));
        const float dr = std::max(1.4f, fr * 0.13f);
        g.FillEllipse(&wb, fx - dr, fy + fr * 0.38f - dr, dr * 2, dr * 2);
    }
}

void DTag(HDC dc, int x, int y, const std::wstring& text, COLORREF bg) {
    const int tw = DTxtW(dc, text, g_uiSmall ? g_uiSmall : g_uiFont);
    const int w = tw + 10, h = 17;
    FillRoundSolid(dc, { x, y, x + w, y + h }, 3, bg);
    DTxt(dc, x, y, w, h, text, g_uiSmall ? g_uiSmall : g_uiFont, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

void DScrollbar(HDC dc, int x, int top, int bottom, int contentH, int scroll) {
    if (contentH <= bottom - top || bottom - top < 40) return;
    const int trackH = bottom - top;
    const int thumbH = std::max(36, trackH * trackH / contentH);
    const int maxScroll = contentH - trackH;
    const int pos = maxScroll > 0 ? (trackH - thumbH) * scroll / maxScroll : 0;
    DFill(dc, x, top + pos, x + 6, top + pos + thumbH, RGB(214, 219, 227));
}

std::wstring DFmtSize(unsigned long long bytes) {
    wchar_t buf[64] = {};
    if (bytes == 0) return L"—";
    if (bytes >= 1024ULL * 1024ULL * 1024ULL) swprintf_s(buf, L"%.2f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ULL * 1024ULL) swprintf_s(buf, L"%.2f MB", (double)bytes / (1024.0 * 1024.0));
    else swprintf_s(buf, L"%.2f KB", (double)bytes / 1024.0);
    return buf;
}

std::wstring ClassCn(const std::wstring& cls) {
    struct M { const wchar_t* en; const wchar_t* cn; };
    static const M kMap[] = {
        { L"Display", L"显示适配器" }, { L"Net", L"网络适配器" }, { L"MEDIA", L"声音、视频和游戏控制器" },
        { L"USB", L"USB 控制器" }, { L"HIDClass", L"人体学输入设备" }, { L"Keyboard", L"键盘" },
        { L"Mouse", L"鼠标和其他指针设备" }, { L"Bluetooth", L"蓝牙" }, { L"Printer", L"打印机" },
        { L"System", L"系统设备" }, { L"Computer", L"计算机" }, { L"DiskDrive", L"磁盘驱动器" },
        { L"Volume", L"存储卷" }, { L"Monitor", L"监视器" }, { L"Camera", L"摄像头" },
        { L"Battery", L"电池" }, { L"Firmware", L"固件" }, { L"Ports", L"端口（COM 和 LPT）" },
        { L"Modem", L"调制解调器" }, { L"Processor", L"处理器" }, { L"SCSIAdapter", L"存储控制器" },
        { L"IDE", L"IDE ATA/ATAPI 控制器" }, { L"Image", L"图像设备" }, { L"SoftwareDevice", L"软件设备" },
        { L"SecurityDevices", L"安全设备" }, { L"AudioEndpoint", L"音频端点" }, { L"SmartCardReader", L"智能卡读卡器" },
        { L"Biometric", L"生物识别设备" }, { L"WPD", L"便携设备" }, { L"XnaComposite", L"Xbox 外设" }, { L"SoftwareComponent", L"软件组件" },
        { L"AudioProcessingObject", L"音频处理对象" }, { L"Extension", L"扩展" }, { L"AntiVirus", L"安全软件" },
    };
    for (const auto& m : kMap) if (lstrcmpiW(cls.c_str(), m.en) == 0) return m.cn;
    return cls.empty() ? L"其他设备" : cls;
}

std::wstring WholeFile(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return L"";
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return L""; }
    std::string s((size_t)n, '\0');
    fread(&s[0], 1, (size_t)n, f);
    fclose(f);
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    if (s.size() >= 2 && (unsigned char)s[0] == 0xFF && (unsigned char)s[1] == 0xFE) {
        const int wlen = (int)(s.size() - 2) / 2;
        std::wstring w((size_t)wlen, L'\0');
        memcpy(&w[0], s.data() + 2, (size_t)wlen * 2);
        return w;
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], len);
    return w;
}

bool WriteUtf8Bom(const std::wstring& path, const std::wstring& text) {
    const int len = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    if (len < 0) return false;
    std::string s((size_t)len, '\0');
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, text.c_str(), (int)text.size(), &s[0], len, nullptr, nullptr);
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return false;
    fwrite("\xEF\xBB\xBF", 1, 3, f);
    if (len > 0) fwrite(s.data(), 1, s.size(), f);
    fclose(f);
    return true;
}

std::wstring PsEscape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) { if (c == L'\'') out += L"''"; else out += c; }
    return out;
}

std::vector<std::wstring> SplitStr(const std::wstring& s, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t st = 0;
    while (true) {
        size_t p = s.find(sep, st);
        if (p == std::wstring::npos) { out.push_back(s.substr(st)); break; }
        out.push_back(s.substr(st, p - st));
        st = p + 1;
    }
    return out;
}

std::wstring TrimStr(const std::wstring& s) { return Trim(s); }

bool IsVersionText(const std::wstring& s) {
    if (s.empty() || s[0] < L'0' || s[0] > L'9') return false;
    int dots = 0;
    for (wchar_t c : s) {
        if (c == L'.') ++dots;
        else if (c < L'0' || c > L'9') return false;
    }
    return dots >= 1;
}

// ---------------------------------------------------------------- 设备类别 / 图标映射
int DGlyphFromClassEn(const std::wstring& en) {
    const std::wstring e = LowerStr(en);
    if (e == L"display" || e == L"video" || e == L"videocontroller" || e == L"monitor") return 2;
    if (e == L"media" || e == L"audioendpoint" || e == L"audioprocessingobject" || e == L"audio" || e == L"sound") return 1;
    if (e == L"net" || e == L"network") return 3;
    if (e == L"bluetooth") return 4;
    if (e == L"printer") return 5;
    if (e == L"camera" || e == L"image") return 6;
    if (e == L"usb" || e == L"usbdevice") return 7;
    if (e == L"keyboard" || e == L"mouse" || e == L"hidclass") return 8;
    if (e == L"diskdrive" || e == L"scsiadapter" || e == L"hdc" || e == L"volume" || e == L"ide") return 9;
    if (e == L"computer" || e == L"system" || e == L"processor") return 0;
    return 10;
}

std::wstring DClassShort(const std::wstring& en) {
    const std::wstring e = LowerStr(Trim(en));
    if (e == L"display") return L"显卡";
    if (e == L"media" || e == L"audioendpoint" || e == L"audioprocessingobject") return L"声卡";
    if (e == L"net") return L"网卡";
    if (e == L"bluetooth") return L"蓝牙";
    if (e == L"printer") return L"打印机";
    if (e == L"camera" || e == L"image") return L"摄像头";
    if (e == L"keyboard" || e == L"mouse" || e == L"hidclass") return L"键鼠";
    if (e == L"usb" || e == L"usbdevice") return L"USB";
    if (e == L"diskdrive" || e == L"scsiadapter" || e == L"hdc" || e == L"volume" || e == L"ide") return L"磁盘";
    if (e == L"monitor") return L"显示器";
    if (e == L"video" || e == L"videocontroller") return L"显卡";
    if (e == L"audio" || e == L"sound") return L"声卡";
    if (e == L"network") return L"网卡";
    if (e == L"battery") return L"电池";
    if (e == L"firmware") return L"固件";
    if (e == L"computer" || e == L"processor" || e == L"system") return L"主板";
    if (e == L"securitydevices" || e == L"antivirus") return L"安全设备";
    if (e == L"smartcardreader") return L"智能卡";
    if (e == L"biometric") return L"生物识别";
    if (e == L"ports" || e == L"modem") return L"端口";
    if (e == L"softwarecomponent" || e == L"softwaredevice" || e == L"extension") return L"系统设备";
    return e.empty() ? L"其他设备" : ClassCn(e);
}

std::wstring DProblemText(ULONG problem) {
    switch (problem) {
    case 0: return L"正常";
    case 1: return L"未配置驱动";
    case 3: return L"驱动已损坏";
    case 10: return L"无法启动";
    case 14: return L"需要重启";
    case 18: return L"需要重新安装";
    case 28: return L"缺少驱动";
    case 31: return L"驱动安装失败";
    case 43: return L"驱动程序问题";
    case 52: return L"数字签名异常";
    default: {
        wchar_t b[48] = {};
        swprintf_s(b, L"异常（代码 %lu）", (unsigned long)problem);
        return b;
    }
    }
}

std::wstring DFormatDate(std::wstring raw) {
    raw = Trim(raw);
    int a = 0, b = 0, c = 0;
    if (swscanf(raw.c_str(), L"%d-%d-%d", &a, &b, &c) == 3) {
        int y = c, m = a, d = b;
        if (c < 1990 && a >= 1990) { y = a; m = b; d = c; }
        if (y >= 1990 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
            wchar_t out[32] = {};
            swprintf_s(out, L"%04d-%02d-%02d", y, m, d);
            return out;
        }
    }
    return raw.empty() ? L"—" : raw;
}

std::wstring DWinVer() {
    HKEY h = nullptr;
    std::wstring prod, edition, build, disp;
    int buildNum = 0;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", 0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        RegQueryStr(h, L"ProductName", prod);
        RegQueryStr(h, L"EditionID", edition);
        RegQueryStr(h, L"CurrentBuildNumber", build);
        RegQueryStr(h, L"DisplayVersion", disp);
        RegCloseKey(h);
    }
    buildNum = _wtoi(build.c_str());
    std::wstring ed = LowerStr(edition);
    std::wstring edCn = edition;
    if (ed.find(L"professionalworkstation") != std::wstring::npos) edCn = L"专业工作站版";
    else if (ed.find(L"professionaleducation") != std::wstring::npos) edCn = L"教育版";
    else if (ed.find(L"professional") != std::wstring::npos) edCn = L"专业版";
    else if (ed.find(L"enterprise") != std::wstring::npos) edCn = L"企业版";
    else if (ed.find(L"education") != std::wstring::npos) edCn = L"教育版";
    else if (ed == L"coresinglelanguage") edCn = L"家庭中文版";
    else if (ed == L"core" || ed == L"corecountryspecific") edCn = L"家庭版";
    const wchar_t* fam = buildNum >= 22000 ? L"Windows 11" : L"Windows 10";
    std::wstring out = fam;
    if (!edCn.empty()) out += L" " + edCn;
    else if (!prod.empty()) out = prod;
#ifdef _WIN64
    out += L" 64位";
#else
    out += L" 32位";
#endif
    (void)disp;
    return out;
}

std::wstring DBackupRoot() {
    wchar_t base[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, base))) return L"";
    return std::wstring(base) + L"\\3A Wall Motion\\driver_backup";
}

std::wstring DDownloadRoot() {
    wchar_t base[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, base))) return L"";
    return std::wstring(base) + L"\\3A Wall Motion\\driver_download";
}

void DToast(const std::wstring& s) {
    g_dToast = s;
    g_dToastUntil = GetTickCount64() + 4500;
    if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
}

void DOpenFolder(const std::wstring& dir) {
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);
    ShellExecuteW(g_dHwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- 本地设备扫描
std::wstring DDevPropStr(HDEVINFO set, PSP_DEVINFO_DATA info, DWORD prop) {
    DWORD type = 0, size = 0;
    SetupDiGetDeviceRegistryPropertyW(set, info, prop, &type, nullptr, 0, &size);
    if (size == 0) return L"";
    std::vector<BYTE> buf(size + sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, info, prop, &type, buf.data(), size, &size)) return L"";
    return (const wchar_t*)buf.data();
}

void DScanDevices() {
    std::vector<DDev> list;
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set != INVALID_HANDLE_VALUE) {
        SP_DEVINFO_DATA info = {};
        info.cbSize = sizeof(info);
        for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
            std::wstring name = Trim(DDevPropStr(set, &info, SPDRP_FRIENDLYNAME));
            if (name.empty()) name = Trim(DDevPropStr(set, &info, SPDRP_DEVICEDESC));
            if (name.empty()) continue;
            DDev d;
            d.name = name;
            d.clsEn = Trim(DDevPropStr(set, &info, SPDRP_CLASS));
            d.cls = ClassCn(d.clsEn);
            d.glyph = DGlyphFromClassEn(d.clsEn);
            ULONG status = 0, problem = 0;
            if (CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) != CR_SUCCESS) problem = 0;
            d.problem = problem;
            const std::wstring drvKey = Trim(DDevPropStr(set, &info, SPDRP_DRIVER));
            if (!drvKey.empty()) {
                const std::wstring regPath = L"SYSTEM\\CurrentControlSet\\Control\\Class\\" + drvKey;
                HKEY h = nullptr;
                if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, regPath.c_str(), 0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
                    RegQueryStr(h, L"DriverVersion", d.version);
                    RegQueryStr(h, L"DriverDate", d.date);
                    RegQueryStr(h, L"ProviderName", d.provider);
                    RegCloseKey(h);
                }
            }
            d.version = Trim(d.version);
            d.provider = Trim(d.provider);
            d.date = DFormatDate(d.date);
            list.push_back(d);
        }
        SetupDiDestroyDeviceInfoList(set);
    }
    g_dDevs.swap(list);
}

// ---------------------------------------------------------------- 第三方驱动包扫描（解析 INF）
std::wstring ReadInfWide(const std::wstring& path) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return L"";
    fseek(f, 0, SEEK_END);
    const long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return L""; }
    std::string s((size_t)n, '\0');
    fread(&s[0], 1, (size_t)n, f);
    fclose(f);
    if (s.size() >= 2 && (unsigned char)s[0] == 0xFF && (unsigned char)s[1] == 0xFE) {
        const int wlen = (int)(s.size() - 2) / 2;
        std::wstring w((size_t)wlen, L'\0');
        memcpy(&w[0], s.data() + 2, (size_t)wlen * 2);
        return w;
    }
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF && (unsigned char)s[1] == 0xBB && (unsigned char)s[2] == 0xBF) s.erase(0, 3);
    const int len = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w((size_t)len, L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), &w[0], len);
    return w;
}

void DFillPkgFromInf(const std::wstring& infPath, DPkg& p) {
    p.infPath = infPath;
    p.version = L"—";
    p.desc = FileBaseName(infPath);
    const std::wstring txt = ReadInfWide(infPath);
    if (txt.empty()) { p.cls = L"其他设备"; return; }
    std::vector<std::wstring> lines;
    {
        size_t st = 0;
        while (st <= txt.size()) {
            size_t p2 = txt.find(L'\n', st);
            std::wstring ln = (p2 == std::wstring::npos) ? txt.substr(st) : txt.substr(st, p2 - st);
            if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
            lines.push_back(ln);
            if (p2 == std::wstring::npos) break;
            st = p2 + 1;
        }
    }
    std::wstring section;
    std::wstring providerRaw, classRaw, drvVer, firstModelVar;
    std::vector<std::pair<std::wstring, std::wstring>> strs;   // key(lower) -> value
    std::wstring modelSection;
    std::vector<std::pair<std::wstring, std::wstring>> models;
    bool modelsFilled = false;

    for (auto& raw : lines) {
        std::wstring ln = Trim(raw);
        if (ln.empty() || ln[0] == L';') continue;
        if (ln[0] == L'[') {
            size_t e = ln.find(L']');
            section = LowerStr(Trim(e == std::wstring::npos ? ln.substr(1) : ln.substr(1, e - 1)));
            continue;
        }
        size_t eq = ln.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring key = Trim(ln.substr(0, eq)), val = Trim(ln.substr(eq + 1));
        if (section == L"version") {
            const std::wstring kl = LowerStr(key);
            if (kl == L"provider") providerRaw = val;
            else if (kl == L"class") classRaw = val;
            else if (kl == L"driverver") drvVer = val;
        } else if (section.rfind(L"strings", 0) == 0) {
            std::wstring v = val;
            if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"') v = v.substr(1, v.size() - 2);
            strs.push_back({ LowerStr(key), v });
        } else if (section == L"manufacturer") {
            if (modelSection.empty()) {
                size_t comma = val.find(L',');
                modelSection = LowerStr(Trim(comma == std::wstring::npos ? val : val.substr(0, comma)));
            }
        } else if (!modelSection.empty() && (section == modelSection || section.rfind(modelSection + L".", 0) == 0)) {
            models.push_back({ key, val });
        }
    }
    auto resolve = [&](const std::wstring& s) -> std::wstring {
        std::wstring v = s;
        if (v.size() >= 2 && v.front() == L'%' && v.back() == L'%') {
            const std::wstring k = LowerStr(v.substr(1, v.size() - 2));
            for (const auto& kv : strs) if (kv.first == k) { v = kv.second; break; }
        }
        if (v.size() >= 2 && v.front() == L'"' && v.back() == L'"') v = v.substr(1, v.size() - 2);
        return v;
    };
    p.provider = resolve(providerRaw);
    p.clsEn = classRaw;
    p.cls = LowerStr(classRaw) == L"system" ? L"主板" : DClassShort(classRaw);
    // DriverVer = 06/21/2006,10.0.19041.1
    {
        size_t comma = drvVer.find(L',');
        std::wstring v = Trim(comma == std::wstring::npos ? drvVer : drvVer.substr(comma + 1));
        if (!v.empty()) p.version = v;
    }
    // 设备名称：取模型节第一条描述
    int modelCount = 0;
    std::wstring firstName;
    for (const auto& kv : models) {
        const std::wstring lhs = Trim(kv.first);
        if (lhs.empty() || lhs[0] == L';') continue;
        // 跳过 [xxx.NT*] 等装饰；每一行都是一个可安装设备
        std::wstring nm = resolve(lhs);
        if (nm.empty()) continue;
        ++modelCount;
        if (firstName.empty()) firstName = nm;
        if (modelCount >= 64) break;
        (void)firstModelVar;
    }
    if (!firstName.empty()) {
        if (modelCount > 1) {
            wchar_t tail[48] = {};
            swprintf_s(tail, L" 等%d个设备", modelCount);
            p.desc = firstName + tail;
        } else {
            p.desc = firstName;
        }
    }
}

void DScanPkgs() {
    std::vector<DPkg> list;
    wchar_t windir[MAX_PATH] = {};
    GetWindowsDirectoryW(windir, MAX_PATH);
    const std::wstring pattern = std::wstring(windir) + L"\\INF\\oem*.inf";
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW(pattern.c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            DPkg p;
            p.oem = fd.cFileName;
            DFillPkgFromInf(std::wstring(windir) + L"\\INF\\" + fd.cFileName, p);
            list.push_back(p);
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    // 查找备份目录中已有的 oemNN.inf（递归）
    const std::wstring root = DBackupRoot();
    std::vector<std::pair<std::wstring, std::wstring>> baks;   // 小写文件名 -> 完整路径
    {
        std::vector<std::wstring> stack;
        if (!root.empty()) stack.push_back(root);
        while (!stack.empty()) {
            const std::wstring dir = stack.back();
            stack.pop_back();
            WIN32_FIND_DATAW d2 = {};
            HANDLE h2 = FindFirstFileW((dir + L"\\*").c_str(), &d2);
            if (h2 == INVALID_HANDLE_VALUE) continue;
            do {
                if (wcscmp(d2.cFileName, L".") == 0 || wcscmp(d2.cFileName, L"..") == 0) continue;
                const std::wstring full = dir + L"\\" + d2.cFileName;
                if (d2.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) stack.push_back(full);
                else if (LowerStr(d2.cFileName).size() > 4 &&
                         LowerStr(d2.cFileName).substr(LowerStr(d2.cFileName).size() - 4) == L".inf") {
                    baks.push_back({ LowerStr(d2.cFileName), full });
                }
            } while (FindNextFileW(h2, &d2));
            FindClose(h2);
        }
    }
    struct OldSel { bool had = false, sel = false; };
    std::vector<std::pair<std::wstring, OldSel>> old;
    for (const auto& p : g_dPkgs) old.push_back({ p.oem, { true, p.selected } });
    for (auto& p : list) {
        const std::wstring lo = LowerStr(p.oem);
        // 优先读取备份脚本留下的精确路径标记
        {
            const std::wstring marker = root + L"\\" + p.oem + L".path";
            std::wstring mp = Trim(WholeFile(marker));
            if (!mp.empty() && GetFileAttributesW(mp.c_str()) != INVALID_FILE_ATTRIBUTES) {
                p.backedUp = true;
                p.backupInf = mp;
            }
        }
        if (!p.backedUp) {
            for (const auto& b : baks) {
                if (b.first == lo) { p.backedUp = true; p.backupInf = b.second; break; }
            }
        }
        p.selected = !p.backedUp;   // 默认勾选未备份驱动（对齐 360 驱动备份）
        for (const auto& o : old) if (o.first == p.oem) { p.selected = o.second.sel && !p.backedUp; break; }
    }
    g_dPkgs.swap(list);
}

// ---------------------------------------------------------------- 隐藏运行 PowerShell / 脚本
DWORD DRunHidden(const std::wstring& cmdLine, DWORD timeoutMs) {
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::wstring cmd = cmdLine;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    if (!CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) return 0xFFFFFFFF;
    const DWORD wr = WaitForSingleObject(pi.hProcess, timeoutMs);
    DWORD code = 0xFFFFFFFE;
    if (wr == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
    else TerminateProcess(pi.hProcess, 0xFFFFFFFE);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

std::wstring DPowerShellExe() {
    wchar_t sys[MAX_PATH] = {};
    GetSystemDirectoryW(sys, MAX_PATH);
    return std::wstring(sys) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
}

// ---------------------------------------------------------------- Windows Update 驱动更新检测
std::wstring DMakeWuListScript(const std::wstring& outPath) {
    std::wstring s;
    s += L"$ErrorActionPreference='SilentlyContinue'\r\n";
    s += L"$out = '" + PsEscape(outPath) + L"'\r\n";
    s += L"$lines = New-Object System.Collections.ArrayList\r\n";
    s += L"try {\r\n";
    s += L"  $ses = New-Object -ComObject Microsoft.Update.Session\r\n";
    s += L"  $se = $ses.CreateUpdateSearcher()\r\n";
    s += L"  try { $se.ServerSelection = 2 } catch {}\r\n";
    s += L"  $r = $se.Search(\"Type='Driver' AND IsInstalled=0\")\r\n";
    s += L"  foreach ($u in $r.Updates) {\r\n";
    s += L"    $cls=''; $man=''; $mod=''\r\n";
    s += L"    try { $cls = [string]$u.DriverClass } catch {}\r\n";
    s += L"    try { $man = [string]$u.DriverManufacturer } catch {}\r\n";
    s += L"    try { $mod = [string]$u.DriverModel } catch {}\r\n";
    s += L"    $t = ([string]$u.Title) -replace '\\|','/'\r\n";
    s += L"    $man = ($man -replace '\\|','/') -replace '[\\r\\n]',' '\r\n";
    s += L"    $mod = ($mod -replace '\\|','/') -replace '[\\r\\n]',' '\r\n";
    s += L"    $beta = 'False'; try { $beta = [string]$u.IsBeta } catch {}\r\n";

    s += L"    [void]$lines.Add('UPD|' + $t + '|' + [string]$u.MaxDownloadSize + '|' + $cls + '|' + $man + '|' + $mod + '|' + $beta)\r\n";
    s += L"  }\r\n";
    s += L"} catch { [void]$lines.Add('ERR|' + (($_.Exception.Message -replace '[\\r\\n\\|]',' '))) }\r\n";
    s += L"[void]$lines.Add('END')\r\n";
    s += L"$lines | Out-File -FilePath $out -Encoding utf8\r\n";
    return s;
}

std::wstring DClassTokenFromTitle(const std::wstring& title) {
    static const wchar_t* kKnown[] = {
        L"Display", L"Video", L"Monitor", L"System", L"SecurityDevices", L"Net", L"Network",
        L"MEDIA", L"Media", L"AudioProcessingObject", L"AudioEndpoint", L"Audio", L"Bluetooth",
        L"Printer", L"Image", L"Camera", L"HIDClass", L"Keyboard", L"Mouse", L"USB", L"USBDevice",
        L"DiskDrive", L"SCSIAdapter", L"HDC", L"Volume", L"Firmware", L"SoftwareComponent",
        L"SoftwareDevice", L"Extension", L"Battery", L"Modem", L"Ports", L"Processor", L"Computer"
    };
    auto matchKnown = [&](const std::wstring& tok) -> std::wstring {
        for (const auto* k : kKnown) if (lstrcmpiW(tok.c_str(), k) == 0) return k;
        return L"";
    };
    // 形如 "Dell Inc. - Monitor - 6/9/2018 12:00:00 AM - 1.0"
    if (title.find(L" - ") != std::wstring::npos) {
        std::vector<std::wstring> parts;
        size_t st = 0;
        while (st <= title.size()) {
            size_t p = title.find(L" - ", st);
            std::wstring seg = (p == std::wstring::npos) ? title.substr(st) : title.substr(st, p - st);
            parts.push_back(Trim(seg));
            if (p == std::wstring::npos) break;
            st = p + 3;
        }
        for (const auto& seg : parts) {
            const std::wstring m = matchKnown(seg);
            if (!m.empty()) return m;
        }
    }
    // 形如 "NVIDIA Display Driver Update (32.0.16.1088)" / "Microsoft Corporation AudioProcessingObject Driver Update (...)"
    std::wstring s = title;
    size_t p = s.find(L" Driver Update");
    if (p != std::wstring::npos) {
        s = Trim(s.substr(0, p));
        size_t sp = s.find_last_of(L" \t");
        const std::wstring tok = sp == std::wstring::npos ? s : s.substr(sp + 1);
        const std::wstring m = matchKnown(tok);
        if (!m.empty()) return m;
        if (!tok.empty()) return tok;
    }
    return L"";
}

void DGuessClassFromText(const std::wstring& text, std::wstring& cls, std::wstring& clsEn, int& glyph) {
    const std::wstring t = LowerStr(text);
    auto has = [&](const wchar_t* k) { return t.find(k) != std::wstring::npos; };
    if (has(L"audio") || has(L"sound") || has(L"voice") || has(L"speaker") || has(L"nahimic") || has(L"realtek high definition")) {
        cls = L"声卡"; clsEn = L"MEDIA"; glyph = 1;
    } else if (has(L"bluetooth")) {
        cls = L"蓝牙"; clsEn = L"Bluetooth"; glyph = 4;
    } else if (has(L"printer") || has(L"print queue")) {
        cls = L"打印机"; clsEn = L"Printer"; glyph = 5;
    } else if (has(L"camera") || has(L"webcam")) {
        cls = L"摄像头"; clsEn = L"Image"; glyph = 6;
    } else if (has(L"monitor") || has(L"displayport")) {
        cls = L"显示器"; clsEn = L"Monitor"; glyph = 2;
    } else if (has(L"ethernet") || has(L"wi-fi") || has(L"wifi") || has(L"wireless") || has(L"network") || has(L"gbe")) {
        cls = has(L"wireless") || has(L"wi-fi") || has(L"wifi") ? L"无线网卡" : L"有线网卡"; clsEn = L"Net"; glyph = 3;
    } else if (has(L"geforce") || has(L"radeon") || has(L"rtx") || has(L"gtx") || has(L"graphics") || has(L"video")) {
        cls = L"显卡"; clsEn = L"Display"; glyph = 2;
    } else if (has(L"keyboard") || has(L"mouse") || has(L"touchpad")) {
        cls = L"键鼠"; clsEn = L"HIDClass"; glyph = 8;
    } else if (has(L"nvme") || has(L"sata") || has(L"raid") || has(L"storage") || has(L"disk")) {
        cls = L"磁盘"; clsEn = L"DiskDrive"; glyph = 9;
    } else if (has(L"pci") || has(L"psp") || has(L"chipset") || has(L"gpio") || has(L"management engine") ||
               has(L"mei") || has(L"serial io") || has(L"smbus") || has(L"intel(r)") || has(L"amd ")) {
        cls = L"主板"; clsEn = L"System"; glyph = 0;
    } else {
        cls = L"系统设备"; glyph = 10;
    }
}

void DParseWuOut(const std::wstring& outPath, std::vector<DUpd>& list, std::wstring& err) {
    list.clear(); err.clear();
    const std::wstring txt = WholeFile(outPath);
    size_t st = 0;
    while (st < txt.size()) {
        size_t nl = txt.find(L'\n', st);
        std::wstring ln = nl == std::wstring::npos ? txt.substr(st) : txt.substr(st, nl - st);
        if (!ln.empty() && ln.back() == L'\r') ln.pop_back();
        st = nl == std::wstring::npos ? txt.size() : nl + 1;
        if (ln.empty()) continue;
        const auto f = SplitStr(ln, L'|');
        if (f.size() < 2) continue;
        if (f[0] == L"ERR") { err = f[1]; continue; }
        if (f[0] != L"UPD") continue;
        DUpd u;
        u.title = f[1];
        u.sizeBytes = f.size() > 2 ? _wcstoui64(f[2].c_str(), nullptr, 10) : 0;
        u.clsEn = f.size() > 3 ? Trim(f[3]) : L"";
        u.maker = f.size() > 4 ? Trim(f[4]) : L"";
        u.model = f.size() > 5 ? Trim(f[5]) : L"";
        u.beta = f.size() > 6 && Trim(f[6]) == L"True";
        u.sizeText = DFmtSize(u.sizeBytes);
        // 版本号：优先标题最后一段 " - 31.0.101.2130"；其次括号内 "(32.0.16.1088)"
        {
            size_t p = u.title.rfind(L" - ");
            if (p != std::wstring::npos) {
                const std::wstring tail = Trim(u.title.substr(p + 3));
                if (IsVersionText(tail)) u.version = tail;
            }
            if (u.version.empty()) {
                const size_t lp = u.title.rfind(L'('), rp = u.title.rfind(L')');
                if (lp != std::wstring::npos && rp != std::wstring::npos && rp > lp) {
                    const std::wstring inner = Trim(u.title.substr(lp + 1, rp - lp - 1));
                    if (IsVersionText(inner)) u.version = inner;
                }
            }
            if (u.version.empty()) u.version = L"—";
        }
        // 类别：标题中的 DriverClass 字段最准（如 Monitor / Video / AudioProcessingObject / SecurityDevices），其次 WMI 的 DriverClass
        {
            std::wstring tok = DClassTokenFromTitle(u.title);
            if (tok.empty()) tok = u.clsEn;
            if (!tok.empty()) u.clsEn = tok;
            u.cls = DClassShort(u.clsEn);
            u.glyph = DGlyphFromClassEn(u.clsEn);
            if (u.cls == L"其他设备" || u.cls.empty() || u.glyph == 10) {
                DGuessClassFromText(u.title + L" " + u.model, u.cls, u.clsEn, u.glyph);
            }
            if (u.cls == L"网卡") {
                const std::wstring t = LowerStr(u.title + L" " + u.model);
                u.cls = (t.find(L"wireless") != std::wstring::npos || t.find(L"wi-fi") != std::wstring::npos ||
                         t.find(L"wifi") != std::wstring::npos) ? L"无线网卡" : L"有线网卡";
            }
        }
        if (u.cls.empty()) u.cls = L"其他设备";
        const std::wstring mk = LowerStr(u.maker);
        u.tag = (!mk.empty() && mk != L"microsoft" && mk != L"microsoft corporation") ? L"公版" : L"兼容";
        list.push_back(u);
    }
}

struct DWuJob { HWND hwnd; std::wstring script, out; };

DWORD WINAPI DWuThread(LPVOID param) {
    auto* j = (DWuJob*)param;
    const std::wstring ps = DPowerShellExe();
    DeleteFileW(j->out.c_str());
    DRunHidden(L"\"" + ps + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -File \"" + j->script + L"\"", 120000);
    DParseWuOut(j->out, g_wuTmpList, g_wuTmpErr);
    PostMessageW(j->hwnd, WM_APP + 1, 0, 0);
    delete j;
    return 0;
}

void DStartWuQuery(bool autoInstall) {
    if (g_wuLoading) { g_wuAutoInstall = g_wuAutoInstall || autoInstall; return; }
    g_wuLoading = true;
    g_wuAutoInstall = autoInstall;
    g_wuErr.clear();
    const std::wstring script = TempFilePath(L"wm_drv_wu_list.ps1");
    const std::wstring out = TempFilePath(L"wm_drv_wu_list.txt");
    if (!WriteUtf8Bom(script, DMakeWuListScript(out))) {
        g_wuLoading = false; g_wuLoaded = true; g_wuErr = L"无法写入临时脚本";
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        return;
    }
    auto* j = new DWuJob();
    j->hwnd = g_dHwnd;
    j->script = script;
    j->out = out;
    HANDLE th = CreateThread(nullptr, 0, DWuThread, j, 0, nullptr);
    if (th) CloseHandle(th);
    else { delete j; g_wuLoading = false; g_wuLoaded = true; g_wuErr = L"无法启动检测线程"; }
    if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
}

bool DUpdVisible(const DUpd& u) {
    if (!g_dModeLatest) {
        if (u.beta) return false;
        const std::wstring t = LowerStr(u.title);
        if (t.find(L"preview") != std::wstring::npos || t.find(L"beta") != std::wstring::npos || t.find(L"insider") != std::wstring::npos)
            return false;
    }
    return true;
}

void DFinishSearch() {
    g_dSearchRes.clear();
    const std::wstring kw = LowerStr(Trim(g_dSearchKw));
    static const wchar_t* kCatClass[][4] = {
        { L"" },
        { L"printer", nullptr },
        { L"media", L"audioendpoint", nullptr },
        { L"display", nullptr },
        { L"net", nullptr },
        { L"system", L"softwarecomponent", nullptr },
        { L"bluetooth", nullptr },
        { L"image", L"camera", nullptr },
        { L"hidclass", L"keyboard", L"mouse" },
    };
    const int catN = (int)(sizeof(kCatClass) / sizeof(kCatClass[0]));
    for (int i = 0; i < (int)g_dUpd.size(); ++i) {
        const DUpd& u = g_dUpd[i];
        if (g_dSearchCat > 0 && g_dSearchCat < catN) {
            bool okc = false;
            const std::wstring ce = LowerStr(u.clsEn);
            for (int k = 0; k < 4 && kCatClass[g_dSearchCat][k]; ++k)
                if (ce == kCatClass[g_dSearchCat][k]) { okc = true; break; }
            if (!okc) continue;
        }
        if (!kw.empty()) {
            if (!ContainsI(u.title, kw) && !ContainsI(u.model, kw) && !ContainsI(u.maker, kw) && !ContainsI(u.cls, kw)) continue;
        }
        g_dSearchRes.push_back(i);
    }
    g_dSearchBusy = false;
    g_dSearchDone = true;
}

void DStartSearch() {
    if (!g_dSearchEdit) return;
    wchar_t buf[512] = {};
    GetWindowTextW(g_dSearchEdit, buf, 512);
    g_dSearchKw = Trim(buf);
    g_dSearchComboOpen = false;
    g_dSearchBusy = true;
    g_dSearchDone = false;
    g_dScroll[3] = 0;
    if (!g_wuLoaded || !g_wuErr.empty()) {
        g_wuSearchAfter = true;
        DStartWuQuery(false);
    } else {
        DFinishSearch();
    }
    if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 安装 / 备份 / 还原 / 卸载
std::wstring DOpLogPath() { return TempFilePath(L"wm_drv_op.log"); }

void DStartOpPoll() {
    g_dOpStart = GetTickCount64();
    if (g_dHwnd) SetTimer(g_dHwnd, 2, 200, nullptr);
}

// 通过提权的自身辅助进程隐藏执行 PowerShell 脚本（不弹黑色控制台窗口）
bool DLaunchOpScript(const std::wstring& prefix, const std::wstring& scriptText) {
    const std::wstring script = TempFilePath(prefix.c_str());
    if (!WriteUtf8Bom(script, scriptText)) {
        DToast(L"无法写入临时脚本，操作已取消");
        return false;
    }
    const std::wstring ps = DPowerShellExe();
    const std::wstring exitf = TempFilePath(L"wm_drv_op.exit");
    const bool ok = RunElevatedHidden(ps, L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -File " + WinQuoteArg(script), exitf);
    if (!ok) { DToast(L"未获得管理员权限，操作已取消"); return false; }
    g_dOpExit = exitf;
    return true;
}

// 读取 UTF-16 结果文件（RunElevatedHelper 写入的 "EXIT <code>" / "FAIL <err>"）
bool DReadExitFile(const std::wstring& path, std::wstring& out) {
    out.clear();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    const long sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz <= 0) { fclose(f); return true; }
    std::wstring buf((size_t)sz / sizeof(wchar_t), L'\0');
    const size_t rd = fread(&buf[0], 1, (size_t)sz, f);
    fclose(f);
    buf.resize(rd / sizeof(wchar_t));
    out = buf;
    return true;
}

std::wstring DProgPath() { return TempFilePath(L"wm_drv_prog.txt"); }
std::wstring DStopPath() { return TempFilePath(L"wm_drv_stop.txt"); }

bool DStartInstallTitles(const std::vector<std::wstring>& titles) {
    if (titles.empty()) { DToast(L"请先勾选要升级的驱动"); return false; }
    const std::wstring tfile = TempFilePath(L"wm_drv_titles.txt");
    std::wstring ttxt;
    for (const auto& t : titles) ttxt += t + L"\r\n";
    if (!WriteUtf8Bom(tfile, ttxt)) { DToast(L"无法写入安装清单"); return false; }
    const std::wstring log = DOpLogPath();
    DeleteFileW(log.c_str());
    DeleteFileW(DProgPath().c_str());
    DeleteFileW(DStopPath().c_str());
    unsigned long long totalHint = 0;
    for (const auto& u : g_dUpd) {
        for (const auto& t : titles) {
            if (lstrcmpiW(u.title.c_str(), t.c_str()) == 0) { totalHint += u.sizeBytes; break; }
        }
    }
    std::wstring s;
    s += L"$ErrorActionPreference='Stop'\r\n";
    s += L"$ProgressPreference='SilentlyContinue'\r\n";
    s += L"$log='" + PsEscape(log) + L"'\r\n";
    s += L"$prog='" + PsEscape(DProgPath()) + L"'\r\n";
    s += L"$stop='" + PsEscape(DStopPath()) + L"'\r\n";
    s += L"$dlDir='" + PsEscape(DDownloadRoot()) + L"'\r\n";
    s += L"$conns=8\r\n";
    s += L"$titles = @(Get-Content -LiteralPath '" + PsEscape(tfile) + L"' -Encoding UTF8 | Where-Object { $_ -ne '' })\r\n";
    s += LR"PSDL(
try { [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12 } catch {}
function W([string]$m) { $m | Out-File -FilePath $log -Append -Encoding utf8 }
'START' | Out-File -FilePath $log -Encoding utf8
$total = 0
try {
  W 'STAGE SEARCH 0 0'
  $ses = New-Object -ComObject Microsoft.Update.Session
  $se = $ses.CreateUpdateSearcher()
  try { $se.ServerSelection = 2 } catch {}
  $r = $se.Search("Type='Driver' AND IsInstalled=0")
  $coll = New-Object -ComObject Microsoft.Update.UpdateColl
  $todo = @()
  foreach ($u in $r.Updates) { if ($titles -contains [string]$u.Title) { [void]$coll.Add($u); $todo += $u } }
  if ($coll.Count -eq 0) { W 'ERROR 未找到可安装的驱动更新（可能已安装）' }
  else {
    foreach ($u in $todo) { try { $total += [int64]$u.MaxDownloadSize } catch {} }
    if ($total -le 0) { $total = 1 }
    W ('STAGE DOWNLOAD 0 ' + [string]$total)
    ('DL|0|' + [string]$total) | Out-File -FilePath $prog -Encoding ascii -Force
    New-Item -ItemType Directory -Force -Path $dlDir | Out-Null

    # ---- 多连接分段下载 + 断点续传（微软更新目录直链，8 线程 Range 并发） ----
    $cs = @'
using System;
using System.IO;
using System.Net;
using System.Text;
using System.Threading;

public static class WmDl {
    public static bool UseProxy = true;   // 系统没开代理时直连，省掉 WPAD 自动探测的几秒延迟
    static void WriteProg(string prog, long got, long total) {
        try { File.WriteAllText(prog, "DL|" + got + "|" + total); } catch { }
    }
    static bool Stopped(string stop) {
        try { return File.Exists(stop); } catch { return false; }
    }
    public static string Download(string url, string dest, string state, string prog, string stop, int conns, long baseBytes, long grandTotal) {
        try {
            ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072;
            ServicePointManager.DefaultConnectionLimit = 64;
        } catch { }
        string ua = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0 Safari/537.36";
        long total = 0;
        bool rangeOk = false;
        try {
            HttpWebRequest req = (HttpWebRequest)WebRequest.Create(url);
            req.UserAgent = ua;
            if (!UseProxy) req.Proxy = null;
            req.Timeout = 20000;
            req.ReadWriteTimeout = 15000;
            req.AddRange(0, 0);
            using (HttpWebResponse resp = (HttpWebResponse)req.GetResponse()) {
                if (resp.StatusCode == HttpStatusCode.PartialContent) {
                    string cr = resp.Headers["Content-Range"];
                    if (!string.IsNullOrEmpty(cr)) {
                        int sl = cr.LastIndexOf('/');
                        long t;
                        if (sl > 0 && long.TryParse(cr.Substring(sl + 1).Trim(), out t) && t > 0) { total = t; rangeOk = true; }
                    }
                } else if (resp.StatusCode == HttpStatusCode.OK) {
                    total = resp.ContentLength;
                }
            }
        } catch { }
        if (total <= 0) return "ERR 无法连接下载服务器";
        string part = dest + ".part";
        int nseg = rangeOk ? conns : 1;
        if (nseg < 1) nseg = 1;
        if (nseg > 16) nseg = 16;
        long per = (total + nseg - 1) / nseg;
        if (per < 1048576) {
            nseg = (int)((total + 1048575) / 1048576);
            if (nseg < 1) nseg = 1;
        }
        per = (total + nseg - 1) / nseg;
        long[] segStart = new long[nseg];
        long[] segEnd = new long[nseg];
        long[] segDone = new long[nseg];
        long pos = 0;
        for (int i = 0; i < nseg; ++i) {
            segStart[i] = pos;
            long e = pos + per - 1;
            if (e > total - 1) e = total - 1;
            segEnd[i] = e;
            segDone[i] = 0;
            pos = e + 1;
        }
        bool resume = false;
        try {
            if (File.Exists(state) && File.Exists(part)) {
                string[] lines = File.ReadAllLines(state);
                if (lines.Length >= 2 && lines[0] == url && lines[1] == total.ToString()) {
                    long flen = new FileInfo(part).Length;
                    int sn = 0;
                    if (flen == total && lines.Length >= 3 + nseg && int.TryParse(lines[2], out sn) && sn == nseg) {
                        resume = true;
                        for (int i = 0; i < nseg; ++i) {
                            long d;
                            long.TryParse(lines[i + 3], out d);
                            long len = segEnd[i] - segStart[i] + 1;
                            if (d < 0) d = 0;
                            if (d > len) d = len;
                            segDone[i] = d;
                        }
                    }
                }
            }
        } catch { }
        if (!resume) {
            try { if (File.Exists(part)) File.Delete(part); } catch { }
            for (int i = 0; i < nseg; ++i) segDone[i] = 0;
            try { if (File.Exists(dest)) File.Delete(dest); } catch { }
        }
        FileStream fs = null;
        try {
            fs = new FileStream(part, FileMode.OpenOrCreate, FileAccess.Write, FileShare.ReadWrite);
            if (fs.Length != total) fs.SetLength(total);
        } catch (Exception ex) {
            return "ERR 无法写入临时文件：" + ex.Message;
        }
        object lk = new object();
        string lastErr = "";
        bool cancelled = false;
        Thread[] ths = new Thread[nseg];
        for (int si = 0; si < nseg; ++si) {
            int idx = si;
            ths[si] = new Thread(delegate() {
                long s0 = segStart[idx], e = segEnd[idx];
                long len = e - s0 + 1;
                int tries = 0;
                while (segDone[idx] < len) {
                    if (Stopped(stop)) { cancelled = true; return; }
                    long from = s0 + segDone[idx];
                    bool progressed = false;
                    try {
                        HttpWebRequest rq = (HttpWebRequest)WebRequest.Create(url);
                        rq.UserAgent = ua;
                        if (!UseProxy) rq.Proxy = null;
                        rq.Timeout = 20000;
                        rq.ReadWriteTimeout = 12000;
                        rq.AddRange(from, e);
                        using (HttpWebResponse rs = (HttpWebResponse)rq.GetResponse())
                        using (Stream st = rs.GetResponseStream()) {
                            byte[] buf = new byte[65536];
                            int rd;
                            while ((rd = st.Read(buf, 0, buf.Length)) > 0) {
                                if (from + rd > e + 1) rd = (int)(e + 1 - from);
                                if (rd <= 0) break;
                                lock (lk) {
                                    fs.Position = from;
                                    fs.Write(buf, 0, rd);
                                }
                                from += rd;
                                Interlocked.Add(ref segDone[idx], rd);
                                progressed = true;
                                if (from > e) break;
                                if (Stopped(stop)) { cancelled = true; return; }
                            }
                        }
                        if (from > e) return;
                    } catch (Exception ex) {
                        lastErr = ex.Message;
                    }
                    if (!progressed) {
                        tries++;
                        if (tries > 40) return;
                        Thread.Sleep(700);
                    } else {
                        tries = 0;
                    }
                }
            });
            ths[si].IsBackground = true;
            ths[si].Start();
        }
        DateTime lastState = DateTime.MinValue;
        while (true) {
            bool alive = false;
            for (int i = 0; i < nseg; ++i) { if (ths[i].IsAlive) alive = true; }
            long got = 0;
            for (int i = 0; i < nseg; ++i) {
                long d = segDone[i];
                long len = segEnd[i] - segStart[i] + 1;
                if (d > len) d = len;
                got += d;
            }
            WriteProg(prog, baseBytes + got, grandTotal > 0 ? grandTotal : total);
            if ((DateTime.UtcNow - lastState).TotalMilliseconds > 800 || !alive) {
                lastState = DateTime.UtcNow;
                try {
                    StringBuilder sb = new StringBuilder();
                    sb.AppendLine(url);
                    sb.AppendLine(total.ToString());
                    sb.AppendLine(nseg.ToString());
                    for (int i = 0; i < nseg; ++i) sb.AppendLine(segDone[i].ToString());
                    File.WriteAllText(state, sb.ToString());
                } catch { }
            }
            if (!alive) break;
            if (Stopped(stop)) { cancelled = true; break; }
            Thread.Sleep(200);
        }
        for (int i = 0; i < nseg; ++i) { try { ths[i].Join(700); } catch { } }
        bool complete = true;
        for (int i = 0; i < nseg; ++i) {
            long len = segEnd[i] - segStart[i] + 1;
            if (segDone[i] < len) complete = false;
        }
        try { fs.Flush(); fs.Close(); } catch { }
        if (cancelled) return "CANCEL";
        if (!complete) return "ERR " + (lastErr.Length > 0 ? lastErr : "网络中断");
        try {
            if (File.Exists(dest)) File.Delete(dest);
            File.Move(part, dest);
            try { File.Delete(state); } catch { }
        } catch (Exception ex) {
            return "ERR 保存文件失败：" + ex.Message;
        }
        WriteProg(prog, baseBytes + total, grandTotal > 0 ? grandTotal : total);
        return "OK";
    }
}
'@
    Add-Type -TypeDefinition $cs -Language CSharp
    try {
      $ie = Get-ItemProperty 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Internet Settings' -ErrorAction SilentlyContinue
      if ($ie -and [int]$ie.ProxyEnable -eq 0) { [WmDl]::UseProxy = $false }
    } catch { }

    $UA = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0 Safari/537.36'
    function Test-Url([string]$u) {
      try {
        $rq = [System.Net.HttpWebRequest]::Create($u)
        $rq.AddRange(0, 0); $rq.Timeout = 20000; $rq.UserAgent = $UA
        $rp = $rq.GetResponse(); $ok = ([int]$rp.StatusCode -eq 206 -or [int]$rp.StatusCode -eq 200); $rp.Close(); return $ok
      } catch { return $false }
    }
    function Resolve-Urls([string]$t, [int64]$wantSize) {
      try {
        $se2 = New-Object Microsoft.PowerShell.Commands.WebRequestSession
        $html = (Invoke-WebRequest -UseBasicParsing -Uri ('https://www.catalog.update.microsoft.com/Search.aspx?q=' + [uri]::EscapeDataString($t)) -WebSession $se2 -UserAgent $UA -TimeoutSec 30).Content
        $rows = [regex]::Matches($html, '(?s)<tr id="([0-9a-fA-F\-]{36})_R\d+".*?</tr>')
        $want = ([System.Net.WebUtility]::HtmlDecode($t) -replace '\s+', ' ').Trim()
        $cands = New-Object System.Collections.ArrayList
        foreach ($m in $rows) {
          $row = $m.Value
          $lm = [regex]::Match($row, '(?s)<a [^>]*goToDetails\("([0-9a-fA-F\-]{36})"\)[^>]*>(.*?)</a>')
          if (-not $lm.Success) { continue }
          $rt = ([System.Net.WebUtility]::HtmlDecode(($lm.Groups[2].Value -replace '<[^>]+>', '')) -replace '\s+', ' ').Trim()
          if ($rt -ieq $want) {
            $sz = 0
            $sm = [regex]::Match($row, '_originalSize">(\d+)<')
            if ($sm.Success) { [void][int64]::TryParse($sm.Groups[1].Value, [ref]$sz) }
            $diff = [Math]::Abs($sz - $wantSize)
            if ($row -match 'ARM64') { $diff += 100000000000 }
            [void]$cands.Add([pscustomobject]@{ G = $lm.Groups[1].Value; D = $diff })
          }
        }
        $k = 0
        foreach ($c in ($cands | Sort-Object D)) {
          $k++
          if ($k -gt 6) { break }
          $j = '[{"size":0,"updateID":"' + $c.G + '","uidInfo":"' + $c.G + '"}]'
          $dlHtml = (Invoke-WebRequest -UseBasicParsing -Uri 'https://www.catalog.update.microsoft.com/DownloadDialog.aspx' -Method Post -Body ('updateIDs=' + [uri]::EscapeDataString($j)) -ContentType 'application/x-www-form-urlencoded' -WebSession $se2 -UserAgent $UA -Headers @{ Referer = 'https://www.catalog.update.microsoft.com/Search.aspx' } -TimeoutSec 30).Content
          $urls = @()
          foreach ($um in [regex]::Matches($dlHtml, "\.files\[\d+\]\.url\s*=\s*'([^']+)'")) { $urls += $um.Groups[1].Value }
          foreach ($uu in $urls) { if (Test-Url ([string]$uu)) { return @([string]$uu) } }
        }
        return @()
      } catch { return @() }
    }

    function Install-Pkg([string]$cab) {
      $dst = Join-Path $env:TEMP ('wm_drv_pkg_' + [guid]::NewGuid().ToString('N').Substring(0, 10))
      try {
        New-Item -ItemType Directory -Force -Path $dst | Out-Null
        & expand.exe -F:* $cab $dst | Out-Null
        $inf = Get-ChildItem -LiteralPath $dst -Recurse -Filter '*.inf' -ErrorAction SilentlyContinue | Select-Object -First 1
        if ($inf) {
          $out = (& pnputil.exe /add-driver (Join-Path $dst '*.inf') /subdirs /install 2>&1 | Out-String)
          $code = $LASTEXITCODE
          if ($code -eq 0 -or $code -eq 259 -or $code -eq 3010) {
            if ($code -eq 3010) { $script:reboot = $true }
            W ('PNP OK ' + [string]$code)
            return $true
          }
          W ('PNP ERR ' + [string]$code + ' ' + (($out -replace '[\r\n]+', ' ') -replace '\s+', ' '))
          return $false
        }
        W 'PKG 未找到 inf'
        return $false
      } catch {
        W ('PKG ERR ' + (($_.Exception.Message) -replace '[\r\n]+', ' '))
        return $false
      } finally {
        try { Remove-Item -LiteralPath $dst -Recurse -Force -ErrorAction SilentlyContinue } catch {}
      }
    }

    $base = [int64]0
    $cancelled = $false
    $failed = New-Object System.Collections.ArrayList
    $downloaded = New-Object System.Collections.ArrayList
    foreach ($u in $todo) {
      if (Test-Path -LiteralPath $stop) { $cancelled = $true; break }
      $t = [string]$u.Title
      $usize = 0; try { $usize = [int64]$u.MaxDownloadSize } catch {}
      $urls = @(Resolve-Urls $t $usize)
      $dest = ''
      if ($urls.Count -gt 0) {
        $sha = New-Object System.Security.Cryptography.SHA1Managed
        $hsh = [System.BitConverter]::ToString($sha.ComputeHash([Text.Encoding]::UTF8.GetBytes($t))).Replace('-', '').ToLower()
        $dest = Join-Path $dlDir ($hsh + '.cab')
        $state = $dest + '.state'
        $res = 'OK'
        if (-not (Test-Path -LiteralPath $dest)) {
          $res = [WmDl]::Download([string]$urls[0], $dest, $state, $prog, $stop, $conns, [int64]$base, [int64]$total)
        }
        if ($res -eq 'CANCEL') { $cancelled = $true; break }
        if ($res -ne 'OK') { W ('DL-ERR ' + $t + ' | ' + $res); $dest = '' }
      } else {
        W ('CAT-MISS ' + $t)
      }
      if ($dest -ne '') { [void]$downloaded.Add(@($dest, $u)) } else { [void]$failed.Add($u) }
      $base += $usize
      ('DL|' + [string]$base + '|' + [string]$total) | Out-File -FilePath $prog -Encoding ascii -Force
    }
    if ($cancelled) {
      W 'ERROR 已取消驱动安装'
    } else {
      $okCount = 0
      $reboot = $false
      if ($downloaded.Count -gt 0) {
        W ('STAGE INSTALL ' + [string]$total + ' ' + [string]$total)
        ('DL|' + [string]$total + '|' + [string]$total) | Out-File -FilePath $prog -Encoding ascii -Force
        foreach ($p in $downloaded) {
          if (Install-Pkg ([string]$p[0])) { $okCount++ } else { [void]$failed.Add($p[1]) }
        }
      }
      $code = 2
      if ($failed.Count -gt 0) {
        # 回退：直链/加速没走通的更新交给 Windows Update 自带通道下载安装
        $wua = New-Object -ComObject Microsoft.Update.UpdateColl
        foreach ($u in $failed) { try { [void]$wua.Add($u) } catch {} }
        if ($wua.Count -gt 0) {
          $dl = $ses.CreateUpdateDownloader(); $dl.Updates = $wua
          [void]$dl.Download()
          $inst = $ses.CreateUpdateInstaller(); $inst.Updates = $wua
          $ir = $inst.Install()
          $code = [int]$ir.ResultCode
          if ([bool]$ir.RebootRequired) { $reboot = $true }
          $okCount += [int]$ir.InstalledCount
        }
      }
      if ($okCount -eq 0) { $code = 4 } elseif ($failed.Count -gt 0) { $code = 3 }
      ('DONE ' + [string]$code + ' ' + [string]$reboot + ' ' + [string]$coll.Count) | Out-File -FilePath $log -Append -Encoding utf8
    }
  }
} catch { ('ERROR ' + (($_.Exception.Message) -replace '[\r\n]', ' ')) | Out-File -FilePath $log -Append -Encoding utf8 }
'END' | Out-File -FilePath $log -Append -Encoding utf8
)PSDL";
    if (!DLaunchOpScript(L"wm_drv_install.ps1", s)) return false;
    g_dOp = OP_INSTALL;
    g_dOpLog = log;
    g_dOpDesc = L"正在安装所选驱动，请稍候…";
    g_dOpStage = 1;
    g_dOpGot = 0;
    g_dOpTotal = totalHint;
    DStartOpPoll();
    DToast(L"已开始安装所选驱动，完成后会自动刷新");
    return true;
}

void DInstallSelected() {
    std::vector<std::wstring> titles;
    for (const auto& u : g_dUpd)
        if (u.selected && DUpdVisible(u)) titles.push_back(u.title);
    DStartInstallTitles(titles);
}

void DInstallOne(int idx) {
    if (idx < 0 || idx >= (int)g_dUpd.size()) return;
    std::vector<std::wstring> titles = { g_dUpd[idx].title };
    DStartInstallTitles(titles);
}

void DStartBackup(const std::vector<std::wstring>& oems) {
    if (oems.empty()) { DToast(L"请先勾选要备份的驱动"); return; }
    const std::wstring root = DBackupRoot();
    SHCreateDirectoryExW(nullptr, root.c_str(), nullptr);
    DeleteFileW((root + L"\\_op.done").c_str());
    std::wstring s;
    s += L"$ErrorActionPreference='SilentlyContinue'\r\n";
    s += L"$root='" + PsEscape(root) + L"'\r\n";
    s += L"New-Item -ItemType Directory -Force -Path $root | Out-Null\r\n";
    s += L"Remove-Item -LiteralPath (Join-Path $root '_op.done') -ErrorAction SilentlyContinue\r\n";
    std::wstring names;
    for (const auto& n : oems) { if (!names.empty()) names += L","; names += L"'" + PsEscape(n) + L"'"; }
    s += L"$names=@(" + names + L")\r\n";
    s += L"foreach ($n in $names) {\r\n";
    s += L"  $inf = Join-Path $env:WINDIR ('INF\\' + $n)\r\n";
    s += L"  & pnputil.exe /export-driver $inf $root | Out-Null\r\n";
    s += L"  if ($LASTEXITCODE -eq 0) {\r\n";
    s += L"    $dst = Join-Path $root $n\r\n";
    s += L"    $f2 = $null\r\n";
    s += L"    if (Test-Path -LiteralPath $dst -PathType Leaf) { $f2 = Get-Item -LiteralPath $dst }\r\n";
    s += L"    elseif (Test-Path -LiteralPath $dst) { $f2 = Get-ChildItem -LiteralPath $dst -Recurse -Filter '*.inf' -ErrorAction SilentlyContinue | Select-Object -First 1 }\r\n";
    s += L"    if ($f2) { Set-Content -LiteralPath (Join-Path $root ($n + '.path')) -Value $f2.FullName -Encoding UTF8 }\r\n";
    s += L"  }\r\n";
    s += L"}\r\n";
    s += L"Set-Content -LiteralPath (Join-Path $root '_op.done') -Value 'ok' -Encoding ASCII\r\n";
    if (!DLaunchOpScript(L"wm_drv_backup.ps1", s)) return;
    g_dOp = OP_BACKUP;
    g_dOpLog = root + L"\\_op.done";
    g_dOpDesc = L"正在备份所选驱动…";
    g_dOpStage = 0; g_dOpGot = 0; g_dOpTotal = 0;
    DStartOpPoll();
    DToast(L"正在备份所选驱动，完成后会自动刷新");
}

void DStartBackupOne(int pkgIdx) {
    if (pkgIdx < 0 || pkgIdx >= (int)g_dPkgs.size()) return;
    std::vector<std::wstring> oems = { g_dPkgs[pkgIdx].oem };
    DStartBackup(oems);
}

void DStartRestore(int pkgIdx) {
    if (pkgIdx < 0 || pkgIdx >= (int)g_dPkgs.size()) return;
    const DPkg& p = g_dPkgs[pkgIdx];
    if (p.backupInf.empty()) { DToast(L"未找到该驱动的备份文件"); return; }
    const std::wstring log = DOpLogPath();
    DeleteFileW(log.c_str());
    std::wstring s;
    s += L"$ErrorActionPreference='Continue'\r\n";
    s += L"$log='" + PsEscape(log) + L"'\r\n";
    s += L"'START' | Out-File -FilePath $log -Encoding utf8\r\n";
    s += L"& pnputil.exe /add-driver '" + PsEscape(p.backupInf) + L"' /install | Out-Null\r\n";
    s += L"('EXIT=' + [string]$LASTEXITCODE) | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    s += L"'END' | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    if (!DLaunchOpScript(L"wm_drv_restore.ps1", s)) return;
    g_dOp = OP_RESTORE;
    g_dOpLog = log;
    g_dOpDesc = L"正在还原驱动 " + p.cls + L" · " + p.desc;
    g_dOpStage = 0; g_dOpGot = 0; g_dOpTotal = 0;
    DStartOpPoll();
    DToast(L"正在还原所选驱动，完成后会自动刷新");
}

void DStartUninstall(int pkgIdx) {
    if (pkgIdx < 0 || pkgIdx >= (int)g_dPkgs.size()) return;
    const DPkg p = g_dPkgs[pkgIdx];
    const std::wstring msg = L"确定要卸载驱动包「" + p.cls + L" · " + p.desc + L"」吗？\n\n"
                             L"卸载会从系统中移除该驱动包（pnputil /delete-driver /uninstall），设备可能回退到系统自带驱动。\n"
                             L"建议先在「驱动备份」中备份；还原操作需要管理员权限。";
    if (MessageBoxW(g_dHwnd, msg.c_str(), L"驱动卸载", MB_YESNO | MB_ICONWARNING) != IDYES) return;
    const std::wstring log = DOpLogPath();
    DeleteFileW(log.c_str());
    std::wstring s;
    s += L"$ErrorActionPreference='Continue'\r\n";
    s += L"$log='" + PsEscape(log) + L"'\r\n";
    s += L"'START' | Out-File -FilePath $log -Encoding utf8\r\n";
    s += L"& pnputil.exe /delete-driver '" + PsEscape(p.oem) + L"' /uninstall /force | Out-Null\r\n";
    s += L"('EXIT=' + [string]$LASTEXITCODE) | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    s += L"'END' | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    if (!DLaunchOpScript(L"wm_drv_uninstall.ps1", s)) return;
    g_dOp = OP_UNINSTALL;
    g_dOpLog = log;
    g_dOpDesc = L"正在卸载驱动包 " + p.cls + L" · " + p.desc;
    g_dOpStage = 0; g_dOpGot = 0; g_dOpTotal = 0;
    DStartOpPoll();
    DToast(L"正在卸载所选驱动包，完成后会自动刷新");
}

void DDeleteTree(const std::wstring& dir) {
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        std::vector<std::wstring> files, dirs;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            const std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) dirs.push_back(full);
            else files.push_back(full);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
        for (const auto& f : files) DeleteFileW(f.c_str());
        for (const auto& d2 : dirs) DDeleteTree(d2);
    }
    RemoveDirectoryW(dir.c_str());
}

void DDeleteBackup(int pkgIdx) {
    if (pkgIdx < 0 || pkgIdx >= (int)g_dPkgs.size()) return;
    const std::wstring inf = g_dPkgs[pkgIdx].backupInf;
    if (inf.empty()) return;
    // 只允许删除备份根目录内的文件
    const std::wstring root = LowerStr(DBackupRoot());
    std::wstring dir = inf;
    size_t pos = dir.find_last_of(L"\\/");
    if (pos != std::wstring::npos) dir = dir.substr(0, pos);
    if (LowerStr(dir).rfind(root, 0) != 0 || LowerStr(dir).size() <= root.size()) return;
    if (MessageBoxW(g_dHwnd, L"确定要删除该驱动的备份文件吗？\n删除后需重新备份才能还原。", L"删除备份",
                    MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    DDeleteTree(dir);
    // 若是 pnputil 直接导出的单层文件，顺手清理空出来的层级
    DScanPkgs();
    DToast(L"已删除备份");
    InvalidateRect(g_dHwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 全面诊断
bool DServiceDisabled() {
    bool disabled = false;
    SC_HANDLE scm = OpenSCManagerW(nullptr, nullptr, SC_MANAGER_CONNECT);
    if (scm) {
        SC_HANDLE svc = OpenServiceW(scm, L"wuauserv", SERVICE_QUERY_CONFIG);
        if (svc) {
            std::vector<BYTE> buf(sizeof(QUERY_SERVICE_CONFIGW) + 512);
            DWORD need = 0;
            if (QueryServiceConfigW(svc, (LPQUERY_SERVICE_CONFIGW)buf.data(), (DWORD)buf.size(), &need)) {
                const auto* cfg = (LPQUERY_SERVICE_CONFIGW)buf.data();
                if (cfg->dwStartType == SERVICE_DISABLED) disabled = true;
            }
            CloseServiceHandle(svc);
        }
        CloseServiceHandle(scm);
    }
    return disabled;
}

void DEvalDiag(int i) {
    if (i < 0 || i >= (int)g_diag.size()) return;
    DDiag& d = g_diag[i];
    d.detail.clear();
    d.fixable = true;
    if (i == 0) {
        int bad = 0;
        for (const auto& dv : g_dDevs) if (dv.problem != 0) ++bad;
        if (bad > 0) {
            d.state = 1;
            wchar_t b[80] = {};
            swprintf_s(b, L"发现 %d 个设备驱动异常或缺失", bad);
            d.detail = b;
        } else {
            d.state = 0;
            d.detail = L"驱动状态正常";
        }
    } else if (i == 1) {
        std::wstring why;
        if (DServiceDisabled()) why = L"Windows Update 服务已禁用";
        wchar_t sys[MAX_PATH] = {};
        GetEnvironmentVariableW(L"SystemDrive", sys, MAX_PATH);
        std::wstring root = sys[0] ? std::wstring(sys) + L"\\" : L"C:\\";
        ULARGE_INTEGER avail = {}, total = {}, freeB = {};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeB)) {
            if (freeB.QuadPart < 2ULL * 1024 * 1024 * 1024)
                why = why.empty() ? L"系统盘可用空间不足 2 GB" : why + L"；系统盘可用空间不足 2 GB";
        }
        if (why.empty()) { d.state = 0; d.detail = L"系统环境正常"; }
        else { d.state = 1; d.detail = why; }
    } else if (i == 2) {
        wchar_t sys[MAX_PATH] = {};
        GetSystemDirectoryW(sys, MAX_PATH);
        const std::wstring sd = sys;
        std::vector<std::wstring> missing;
        auto exists = [&](const wchar_t* f) { return GetFileAttributesW((sd + L"\\" + f).c_str()) != INVALID_FILE_ATTRIBUTES; };
        if (!exists(L"d3d11.dll") || !exists(L"d3dcompiler_47.dll")) missing.push_back(L"DirectX 组件");
        bool vc = exists(L"vcruntime140.dll") || exists(L"vcruntime140_1.dll");
        if (vc) vc = exists(L"msvcp140.dll");
        if (!vc) missing.push_back(L"VC++ 运行库");
        if (missing.empty()) { d.state = 0; d.detail = L"必备组件齐全"; }
        else {
            d.state = 1;
            std::wstring w = L"缺少 ";
            for (size_t k = 0; k < missing.size(); ++k) { if (k) w += L"、"; w += missing[k]; }
            d.detail = w;
        }
    } else if (i == 3) {
        const LANGID lang = GetUserDefaultUILanguage();
        const WORD primary = PRIMARYLANGID(lang);
        if (primary == LANG_CHINESE) { d.state = 0; d.detail = L"系统语言正常"; }
        else { d.state = 1; d.detail = L"系统显示语言不是简体中文"; d.fixable = false; }
    }
}

void DStartDiag() {
    g_diag.clear();
    g_diag.push_back({ L"电脑驱动状态", L"驱动异常可能导致电脑功能异常", L"", -1, true });
    g_diag.push_back({ L"系统环境", L"环境异常可能导致驱动安装失败", L"", -1, true });
    g_diag.push_back({ L"系统、游戏必备组件", L"组件异常导致软件/游戏无法运行", L"", -1, true });
    g_diag.push_back({ L"系统语言", L"系统语言问题导致软件显示异常", L"", -1, false });
    g_diagScanning = true;
    g_diagProgress = 0;
    g_diagMode = 0;
    g_diagRecheckAt = 0;
    if (g_dHwnd) {
        SetTimer(g_dHwnd, 1, 40, nullptr);
        InvalidateRect(g_dHwnd, nullptr, FALSE);
    }
}

void DDiagTick() {
    if (!g_diagScanning) { if (g_dHwnd) KillTimer(g_dHwnd, 1); return; }
    g_diagProgress += 3;
    const int p = std::min(100, g_diagProgress);
    if (p >= 22 && g_diag[0].state == -1) DEvalDiag(0);
    if (p >= 52 && g_diag[1].state == -1) DEvalDiag(1);
    if (p >= 80 && g_diag[2].state == -1) DEvalDiag(2);
    if (p >= 100) {
        for (int i = 0; i < (int)g_diag.size(); ++i) if (g_diag[i].state == -1) DEvalDiag(i);
        g_diagProgress = 100;
        g_diagScanning = false;
        g_diagMode = 1;
        if (g_dHwnd) KillTimer(g_dHwnd, 1);
    }
    if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
}

void DDiagOpenOfficial() {
    ShellExecuteW(g_dHwnd, L"open", L"https://learn.microsoft.com/cpp/windows/latest-supported-vc-redist",
                  nullptr, nullptr, SW_SHOWNORMAL);
}

void DDiagFixEnv() {
    const std::wstring bat = TempFilePath(L"wm_drv_envfix.bat");
    std::wstring t = L"@echo off\r\n";
    t += L"sc config wuauserv start= demand >nul 2>nul\r\n";
    t += L"net start wuauserv >nul 2>nul\r\n";
    t += L"pnputil /scan-devices >nul 2>nul\r\n";
    t += L"exit /b 0\r\n";
    if (!WriteAnsiBat(bat, t)) { DToast(L"无法写入修复脚本"); return; }
    if (RunElevatedHidden(L"cmd.exe", L"/c " + WinQuoteArg(bat), TempFilePath(L"wm_drv_envfix.exit"))) {
        g_diagRecheckAt = GetTickCount64() + 2500;
        DToast(L"已执行系统环境修复，稍后自动重新诊断");
    }
}

void DDiagFixOne(int i) {
    if (i < 0 || i >= (int)g_diag.size()) return;
    DDiag& d = g_diag[i];
    if (d.state != 1) return;
    if (i == 0) {
        // 驱动异常：跳到驱动安装页并重新检测 / 扫描硬件
        g_dPage = 1;
        g_dScroll[1] = 0;
        SetWindowTextW(g_dSearchEdit, L"");
        g_diagScanning = false;
        if (g_dHwnd) KillTimer(g_dHwnd, 1);
        DScanDevices();
        DStartWuQuery(true);
        DToast(L"正在检测可升级驱动，检测完成后会自动安装");
    } else if (i == 1) {
        DDiagFixEnv();
    } else if (i == 2) {
        DDiagOpenOfficial();
        DToast(L"已在浏览器打开微软官方 VC++ 运行库下载页面，安装后请重新诊断");
    }
    InvalidateRect(g_dHwnd, nullptr, FALSE);
}

void DDiagFixAll() {
    bool any = false;
    int firstEnv = -1, firstComp = -1;
    for (int i = 0; i < (int)g_diag.size(); ++i) {
        if (g_diag[i].state != 1) continue;
        any = true;
        if (i == 1) firstEnv = i;
        if (i == 2) firstComp = i;
    }
    if (!any) return;
    if (g_diag[0].state == 1) {
        DDiagFixOne(0);
        if (firstEnv >= 0) DDiagFixEnv();
        if (firstComp >= 0) DDiagOpenOfficial();
        return;
    }
    if (firstEnv >= 0) DDiagFixEnv();
    if (firstComp >= 0) DDiagOpenOfficial();
    for (auto& d : g_diag) if (d.state == 1 && d.title == L"系统语言") d.state = 2;
    InvalidateRect(g_dHwnd, nullptr, FALSE);
}

// ---------------------------------------------------------------- 后台轮询（定时器 2）
void DPollTick() {
    const ULONGLONG now = GetTickCount64();
    if (!g_dToast.empty() && now >= g_dToastUntil) {
        g_dToast.clear();
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
    }
    if (g_diagRecheckAt && now >= g_diagRecheckAt) {
        g_diagRecheckAt = 0;
        DScanDevices();
        DScanPkgs();
        if (g_dPage == 0) DStartDiag();
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
    }
    if (g_dOp == OP_NONE) return;
    // 安装进行中：每拍重绘，驱赶进度条流动动画与文案刷新
    if (g_dOp == OP_INSTALL && g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
    const ULONGLONG limit = (g_dOp == OP_INSTALL) ? 40ull * 60 * 1000 : 15ull * 60 * 1000;
    if (now - g_dOpStart > limit) {
        g_dOp = OP_NONE;
        g_dOpStage = 0;
        DToast(L"操作等待超时，请点击「重新检测」刷新状态");
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
        return;
    }
    if (g_dOp == OP_BACKUP) {
        if (GetFileAttributesW(g_dOpLog.c_str()) == INVALID_FILE_ATTRIBUTES) {
            // 提权辅助进程退出后仍没有完成标记 → 备份脚本异常结束（不再干等超时）
            std::wstring ex;
            if (DReadExitFile(g_dOpExit, ex)) {
                g_dOp = OP_NONE;
                DToast(L"驱动备份失败，请确认管理员权限后重试");
                if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
            }
            return;
        }
        DeleteFileW(g_dOpLog.c_str());
        g_dOp = OP_NONE;
        DScanPkgs();
        DToast(L"驱动备份完成");
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
        return;
    }
    if (g_dOp == OP_INSTALL || g_dOp == OP_RESTORE || g_dOp == OP_UNINSTALL) {
        const std::wstring txt = WholeFile(g_dOpLog);
        if (g_dOp == OP_INSTALL) {
            // 1) 解析脚本写入的阶段行：STAGE SEARCH 0 0 / STAGE DOWNLOAD got total / STAGE INSTALL got total
            for (auto ln : SplitStr(txt, L'\n')) {
                ln = Trim(ln);
                if (ln.rfind(L"STAGE SEARCH", 0) == 0) {
                    g_dOpStage = 1;
                } else if (ln.rfind(L"STAGE DOWNLOAD", 0) == 0) {
                    if (g_dOpStage < 2) g_dOpStage = 2;
                    const auto f = SplitStr(ln, L' ');
                    if (f.size() > 2) {
                        const unsigned long long gt = _wcstoui64(f[2].c_str(), nullptr, 10);
                        const unsigned long long tt = f.size() > 3 ? _wcstoui64(f[3].c_str(), nullptr, 10) : 0;
                        if (tt > 0) g_dOpTotal = tt;
                        if (gt > g_dOpGot) g_dOpGot = gt;
                    }
                } else if (ln.rfind(L"STAGE INSTALL", 0) == 0) {
                    g_dOpStage = 3;
                    if (g_dOpTotal > 0) g_dOpGot = g_dOpTotal;
                }
            }
            // 2) 下载阶段读取进度文件：DL|已下载字节|总字节
            if (g_dOpStage == 2) {
                const std::wstring ptxt = Trim(WholeFile(DProgPath()));
                const auto pf = SplitStr(ptxt, L'|');
                if (pf.size() >= 3 && pf[0] == L"DL") {
                    const unsigned long long got = _wcstoui64(pf[1].c_str(), nullptr, 10);
                    const unsigned long long tot = _wcstoui64(pf[2].c_str(), nullptr, 10);
                    if (tot > 0) g_dOpTotal = tot;
                    g_dOpGot = got;
                }
                if (g_dOpTotal > 0 && g_dOpGot > g_dOpTotal) g_dOpGot = g_dOpTotal;
            }
        }
        const bool ended = txt.find(L"END") != std::wstring::npos;
        std::wstring exitInfo;
        bool helperDone = DReadExitFile(g_dOpExit, exitInfo);
        if (g_dOp != OP_INSTALL) helperDone = false;   // 还原/卸载保持原有 END 判断
        if (!ended && !helperDone) return;
        const auto lines = SplitStr(txt, L'\n');
        std::wstring result;
        for (auto ln : lines) {
            ln = Trim(ln);
            if (ln.rfind(L"DONE ", 0) == 0) result = ln;
            else if (ln.rfind(L"ERROR ", 0) == 0) result = ln;
        }
        if (result.empty() && helperDone && !ended)
            result = L"ERROR 安装脚本异常退出（" + exitInfo + L"）";
        const int op = g_dOp;
        g_dOp = OP_NONE;
        g_dOpStage = 0;
        g_dOpGot = 0;
        g_dOpTotal = 0;
        DeleteFileW(DProgPath().c_str());
        DeleteFileW(DStopPath().c_str());
        if (op == OP_INSTALL) {
            if (result.rfind(L"DONE", 0) == 0) {
                // DONE ResultCode RebootRequired Count
                const auto f = SplitStr(result, L' ');
                bool reboot = f.size() > 2 && f[2] == L"True";
                DToast(reboot ? L"驱动安装完成，需要重启电脑后生效" : L"驱动安装完成");
            } else if (!result.empty()) {
                DToast(L"驱动安装失败：" + result.substr(std::min<size_t>(6, result.size())));
            } else {
                DToast(L"驱动安装结束");
            }
            DScanDevices();
            DStartWuQuery(false);
        } else if (op == OP_RESTORE) {
            DToast(result == L"EXIT=0" ? L"驱动还原完成" : L"驱动还原失败（错误码 " + (result.size() > 5 ? result.substr(5) : L"?") + L"）");
            DScanDevices();
            DScanPkgs();
        } else if (op == OP_UNINSTALL) {
            DToast(result == L"EXIT=0" ? L"驱动包已卸载" : L"驱动卸载失败（错误码 " + (result.size() > 5 ? result.substr(5) : L"?") + L"）");
            DScanDevices();
            DScanPkgs();
        }
        DScanPkgs();
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
    }
}

// ---------------------------------------------------------------- 页面绘制：侧栏
// 3A 驱动大师 Logo：蓝色圆角方块 + 白色六边形芯片（GDI+ 抗锯齿）
void DDrawLogo(HDC dc, int x, int y, int s) {
    if (!DGpReady() || s <= 0) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    {
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, (float)x, (float)y, (float)s, (float)s, 8.0f);
        Gdiplus::SolidBrush br(GpColor(kDBlue));
        g.FillPath(&br, &p);
    }
    Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), (float)std::max(2, s / 13));
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    const float cx = (float)x + s * 0.5f, cy = (float)y + s * 0.5f, r = s * 0.30f;
    Gdiplus::PointF pts[6];
    for (int i = 0; i < 6; ++i) {
        const double a = 3.14159265358979 * (60.0 * i - 90.0) / 180.0;
        pts[i] = { cx + (float)(r * cos(a)), cy + (float)(r * sin(a)) };
    }
    g.DrawPolygon(&pen, pts, 6);
    const float ir = r * 0.36f;
    g.DrawEllipse(&pen, cx - ir, cy - ir, ir * 2, ir * 2);
}

// 左侧导航线性图标（GDI+ 抗锯齿，圆头圆角）
void DDrawNavIcon(HDC dc, int idx, int cx, int cy, COLORREF col) {
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    Gdiplus::Pen pen(GpColor(col), 1.9f);
    pen.SetStartCap(Gdiplus::LineCapRound);
    pen.SetEndCap(Gdiplus::LineCapRound);
    pen.SetLineJoin(Gdiplus::LineJoinRound);
    const float fx = (float)cx, fy = (float)cy;
    switch (idx) {
    case 0: { // 全面诊断：波形
        const Gdiplus::PointF pts[] = { { fx - 9.0f, fy + 2.0f }, { fx - 5.0f, fy + 2.0f }, { fx - 2.0f, fy - 6.0f },
                                        { fx + 2.0f, fy + 5.0f }, { fx + 5.0f, fy - 2.0f }, { fx + 9.0f, fy - 2.0f } };
        g.DrawLines(&pen, pts, 6);
        break;
    }
    case 1: { // 驱动安装：齿轮（外圈 + 8 个齿 + 中心孔）
        g.DrawEllipse(&pen, fx - 5.5f, fy - 5.5f, 11.0f, 11.0f);
        g.DrawEllipse(&pen, fx - 2.0f, fy - 2.0f, 4.0f, 4.0f);
        for (int i = 0; i < 8; ++i) {
            const double a = 3.14159265358979 * i / 4.0;
            const float ca = (float)cos(a), sa = (float)sin(a);
            g.DrawLine(&pen, fx + ca * 6.0f, fy + sa * 6.0f, fx + ca * 9.0f, fy + sa * 9.0f);
        }
        break;
    }
    case 2: { // 驱动管理：列表
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, fx - 8.5f, fy - 8.5f, 17, 17, 3.5f);
        g.DrawPath(&pen, &p);
        g.DrawLine(&pen, fx - 4.5f, fy - 3.0f, fx + 5.0f, fy - 3.0f);
        g.DrawLine(&pen, fx - 4.5f, fy + 2.5f, fx + 5.0f, fy + 2.5f);
        break;
    }
    case 3: // 驱动搜索：放大镜
        g.DrawEllipse(&pen, fx - 8.5f, fy - 8.5f, 12.0f, 12.0f);
        g.DrawLine(&pen, fx + 1.8f, fy + 1.8f, fx + 8.0f, fy + 8.0f);
        break;
    default: { // 硬件信息：芯片
        Gdiplus::GraphicsPath p;
        GpRoundRect(p, fx - 6.5f, fy - 6.5f, 13, 13, 2.8f);
        g.DrawPath(&pen, &p);
        g.DrawLine(&pen, fx - 6.5f, fy - 3.5f, fx - 10.5f, fy - 3.5f);
        g.DrawLine(&pen, fx - 6.5f, fy + 3.5f, fx - 10.5f, fy + 3.5f);
        g.DrawLine(&pen, fx + 6.5f, fy - 3.5f, fx + 10.5f, fy - 3.5f);
        g.DrawLine(&pen, fx + 6.5f, fy + 3.5f, fx + 10.5f, fy + 3.5f);
        break;
    }
    }
}

void DDrawSidebar(HDC dc, int W, int H) {
    DFill(dc, 0, 0, kDNavW, H, kDSideBg);
    DFill(dc, kDNavW, 0, kDNavW + 1, H, RGB(236, 238, 242));
    DDrawLogo(dc, 18, 16, 34);
    DTxt(dc, 60, 12, 126, 24, L"3A驱动安装", g_uiH1 ? g_uiH1 : g_uiBold, RGB(28, 34, 44));
    DTxt(dc, 61, 36, 126, 18, L"版本: 1.4.9", g_uiSmall, RGB(142, 148, 158));

    static const wchar_t* kNav[] = { L"全面诊断", L"驱动安装", L"驱动管理", L"驱动搜索", L"硬件信息" };
    for (int i = 0; i < 5; ++i) {
        const int y = 82 + i * 46;
        const bool hot = DHot(2, y, kDNavW - 4, 44, ID_NAV, i);
        const bool act = g_dPage == i;
        if (act) {
            DFill(dc, 0, y, kDNavW, y + 44, RGB(231, 236, 245));
            DFill(dc, 0, y, 3, y + 44, kDBlue);
        } else if (hot) {
            DFill(dc, 2, y, kDNavW - 4, y + 44, RGB(240, 243, 248));
        }
        const COLORREF col = act ? kDBlueTxt : RGB(104, 112, 124);
        DDrawNavIcon(dc, i, 31, y + 22, col);
        DTxt(dc, 54, y, kDNavW - 58, 44, kNav[i], act ? g_uiBold : g_uiBody, col);
    }
    // 底部说明卡片（替代 360 的广告位，保持克制）
    const int cy = H - 96;
    if (cy > 330) {
        RECT c = { 12, cy, kDNavW - 12, cy + 82 };
        FillRoundSolid(dc, c, 8, RGB(255, 255, 255));
        StrokeRound(dc, c, 8, RGB(230, 234, 240));
        DDrawLogo(dc, 24, cy + 12, 22);
        DTxt(dc, 52, cy + 10, 110, 24, L"3A 动态桌面", g_uiBold, RGB(38, 48, 66));
        DTxt(dc, 24, cy + 42, 146, 16, L"电脑工具 · 驱动安装", g_uiSmall, RGB(120, 128, 140));
        DTxt(dc, 24, cy + 58, 146, 16, L"备份还原 · 硬件信息", g_uiSmall, RGB(150, 156, 166));
    }
}

// ---------------------------------------------------------------- 页面 0：全面诊断
void DDrawDiag(HDC dc, int W, int H) {
    const int x0 = kDNavW, cw = W - kDNavW;
    const int bad = (int)std::count_if(g_diag.begin(), g_diag.end(), [](const DDiag& d) { return d.state == 1; });
    const bool scanning = g_diagMode == 0;

    int rowTop = 152;
    if (scanning) {
        // 绿色放大镜圆标
        const int cx = x0 + 66, cy = 88;
        DCircle(dc, cx, cy, 28, RGB(26, 180, 108));
        if (DGpReady()) {
            Gdiplus::Graphics g(dc);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
            Gdiplus::Pen pen(Gdiplus::Color(255, 255, 255, 255), 3.0f);
            pen.SetStartCap(Gdiplus::LineCapRound);
            pen.SetEndCap(Gdiplus::LineCapRound);
            g.DrawEllipse(&pen, (float)cx - 12.0f, (float)cy - 12.0f, 16.0f, 16.0f);
            g.DrawLine(&pen, (float)cx + 3.0f, (float)cy + 3.0f, (float)cx + 12.0f, (float)cy + 12.0f);
        }
        DTxt(dc, x0 + 110, 58, cw - 240, 30, L"正在诊断中...", g_uiH2 ? g_uiH2 : g_uiTitle, RGB(30, 36, 46));
        const int barL = x0 + 112, barR = W - 122, barY = 92;
        FillRoundSolid(dc, { barL, barY, barR, barY + 10 }, 5, RGB(226, 229, 234));
        const int fillW = (barR - barL) * std::max(6, std::min(100, g_diagProgress)) / 100;
        if (fillW > 8) FillRoundSolid(dc, { barL, barY, barL + fillW, barY + 10 }, 5, RGB(26, 180, 108));
        DTxt(dc, x0 + 112, 108, cw - 200, 20, L"正在扫描系统环境", g_uiBody ? g_uiBody : g_uiFont, RGB(120, 126, 136));
        const bool hotCancel = DHot(W - 24 - 92, 68, 92, 36, ID_BTN_CANCEL_SCAN, 0);
        DButton(dc, W - 24 - 92, 68, 92, 36, L"取消", 1, true, hotCancel);
        rowTop = 156;
    } else {
        const int cx = x0 + 62, cy = 86;
        if (g_diagMode == 2) {
            DStatusRound(dc, cx, cy, 24, false, true);
            DTxt(dc, x0 + 100, 68, cw - 140, 36, L"已取消诊断", g_uiH2 ? g_uiH2 : g_uiTitle, RGB(90, 98, 110));
            const bool hotRe = DHot(W - 24 - 112, 66, 112, 40, ID_BTN_RESCAN_DIAG, 0);
            DButton(dc, W - 24 - 112, 66, 112, 40, L"重新诊断", 0, true, hotRe);
        } else if (bad > 0) {
            DStatusRound(dc, cx, cy, 24, false);
            DTxt(dc, x0 + 100, 68, cw - 230, 36, L"诊断完成，您的电脑存在以下问题", g_uiH2 ? g_uiH2 : g_uiTitle, kDRed);
            const bool hotBack = DHot(W - 24 - 112 - 54, 68, 48, 36, ID_BTN_RESCAN_DIAG, 0);
            DButton(dc, W - 24 - 112 - 54, 68, 48, 36, L"返回", 4, true, hotBack);
            const bool hotFix = DHot(W - 24 - 112, 66, 112, 40, ID_BTN_FIXALL, 0);
            DButton(dc, W - 24 - 112, 66, 112, 40, L"一键修复", 0, true, hotFix);
        } else {
            DStatusRound(dc, cx, cy, 24, true);
            DTxt(dc, x0 + 100, 68, cw - 160, 36, L"诊断完成，您的电脑非常健康", g_uiH2 ? g_uiH2 : g_uiTitle, kDGreenTxt);
            const bool hotRe = DHot(W - 24 - 112, 66, 112, 40, ID_BTN_RESCAN_DIAG, 0);
            DButton(dc, W - 24 - 112, 66, 112, 40, L"重新诊断", 1, true, hotRe);
        }
        rowTop = 148;
    }
    DFill(dc, x0, rowTop - 8, W, rowTop - 7, kDLine);

    const int rowH = 56;
    for (int i = 0; i < (int)g_diag.size(); ++i) {
        const DDiag& d = g_diag[i];
        const int y = rowTop + i * rowH;
        const int cy = y + rowH / 2;
        // 状态图标
        const int icx = x0 + 40;
        if (d.state == 0) {
            DStatusRound(dc, icx, cy, 10, true);
        } else if (d.state == 1) {
            DStatusRound(dc, icx, cy, 10, false);
        } else if (d.state == 2) {
            DStatusRound(dc, icx, cy, 10, false, true);
        } else if (scanning) {
            const bool cur = (i == 0) || (i == 1 && g_diagProgress >= 22) || (i == 2 && g_diagProgress >= 52) || (i == 3 && g_diagProgress >= 80);
            if (cur) {
                const float ang = (float)((GetTickCount64() / 6) % 360);
                if (DGpReady()) {
                    Gdiplus::Graphics g(dc);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                    Gdiplus::Pen pen(GpColor(RGB(34, 180, 110)), 3.0f);
                    pen.SetStartCap(Gdiplus::LineCapRound);
                    pen.SetEndCap(Gdiplus::LineCapRound);
                    g.DrawArc(&pen, (float)icx - 10.0f, (float)cy - 10.0f, 20.0f, 20.0f, ang, 260.0f);
                }
            } else {
                if (DGpReady()) {
                    Gdiplus::Graphics g(dc);
                    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
                    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
                    Gdiplus::Pen pen(GpColor(RGB(206, 211, 220)), 2.0f);
                    g.DrawEllipse(&pen, (float)icx - 9.0f, (float)cy - 9.0f, 18.0f, 18.0f);
                }
            }
        }
        // 标题 + 描述
        DTxt(dc, x0 + 60, y, 150, rowH, d.title, g_uiBold, kDTxt);
        std::wstring desc = d.desc;
        if (d.state == 1 && !d.detail.empty()) desc += L"（" + d.detail + L"）";
        DTxt(dc, x0 + 214, y, W - (x0 + 214) - 190, rowH, desc, g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        // 右侧状态 / 操作
        if (scanning) {
            const bool cur = (d.state == -1) && ((i == 0) || (i == 1 && g_diagProgress >= 22) || (i == 2 && g_diagProgress >= 52) || (i == 3 && g_diagProgress >= 80));
            if (cur) DTxt(dc, W - 110, y, 86, rowH, L"诊断中", g_uiBody ? g_uiBody : g_uiFont, RGB(140, 146, 156), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        } else if (d.state == 0) {
            DTxt(dc, W - 110, y, 86, rowH, L"正常", g_uiBold, kDGreenTxt, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        } else if (d.state == 2) {
            DTxt(dc, W - 110, y, 86, rowH, L"已忽略", g_uiBody ? g_uiBody : g_uiFont, RGB(150, 156, 166), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        } else if (d.state == 1) {
            const int btnX = W - 24 - 78, btnY = cy - 15;
            if (d.fixable) {
                const bool hotFix = DHot(btnX, btnY, 78, 30, ID_ROW_FIX, i);
                DButton(dc, btnX, btnY, 78, 30, L"修复", 1, true, hotFix);
            }
            if (i != 3) {
                const int ignX = (d.fixable ? btnX : W - 24 - 48) - 52;
                const bool hotIgn = DHot(ignX, cy - 14, 44, 28, ID_ROW_IGNORE, i);
                DButton(dc, ignX, cy - 14, 44, 28, L"忽略", 3, true, hotIgn);
            }
        }
        DFill(dc, x0 + 24, y + rowH - 1, W - 24, y + rowH, kDLine);
    }
    // 右下角系统版本（对齐 360）
    const std::wstring ver = DWinVer();
    DTxt(dc, W - 28 - 300, H - 34, 300, 22, ver, g_uiFont, RGB(110, 118, 130), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    g_dMaxScroll[0] = 0;
}

// ---------------------------------------------------------------- 驱动列表行（安装 / 搜索共用）
struct DRowInst { int kind; int idx; };   // kind 0 = g_dUpd[idx]；kind 1 = g_dDevs[idx] 异常设备

void DDrawUpdateRow(HDC dc, int x, int y, int w, const DUpd& u, int idx, bool clickable, bool compact) {
    const int cy = y + 31;
    // 勾选
    const int chkW = compact ? 0 : 34;
    if (!compact) {
        const bool hotChk = DHot(x + 6, y + 14, 32, 34, ID_CHK_UPD, idx);
        DCheck(dc, x + 14, y + 22, u.selected, true, hotChk);
    }
    const int icx = x + (compact ? 34 : 66);
    DGlyph(dc, u.glyph, icx, cy, RGB(33, 182, 112));
    const int tx = icx + 30;
    const int rightBtnW = 74;
    const int btnX = x + w - rightBtnW - 12;
    const int chevX = x + std::max((int)(w * 0.725), 380);
    int verX = x + (int)(w * 0.535);
    if (verX < tx + 196) verX = tx + 196;
    if (verX > chevX - 140) verX = chevX - 140;
    const int verW = std::max(96, chevX - verX - 10);
    // 类别 + 标签
    DTxt(dc, tx, y + 10, verX - tx - 8, 20, u.cls, g_uiBold, kDTxt);
    {
        const int cw = DTxtW(dc, u.cls, g_uiBold);
        DTag(dc, tx + cw + 8, y + 12, u.tag, u.tag == L"公版" ? kDOrange : kDTagBlue);
    }
    // 第二行：型号 / 标题
    const std::wstring l2 = u.model.empty() ? u.title : u.model;
    DTxt(dc, tx, y + 31, verX - tx - 10, 20, l2, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    // 版本
    DTxt(dc, verX, y, verW, 62, L"版本: " + u.version, g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
    // 展开箭头
    {
        const int ax = chevX, ay = cy - 2;
        const Gdiplus::PointF pts[] = { { (float)ax - 5.0f, (float)ay }, { (float)ax, (float)ay + 5.0f }, { (float)ax + 5.0f, (float)ay } };
        GpPolyline(dc, pts, 3, RGB(136, 152, 176), 2.0f);
    }
    // 大小
    if (!u.sizeText.empty())
        DTxt(dc, btnX - 112, y, 100, 62, u.sizeText, g_uiBody ? g_uiBody : g_uiFont, RGB(70, 78, 90), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    // 操作按钮
    const bool hotBtn = DHot(btnX, y + 16, rightBtnW, 30, ID_BTN_UPGRADE, idx);
    DButton(dc, btnX, y + 16, rightBtnW, 30, L"升级", 1, clickable, hotBtn);
}

void DDrawDevFixRow(HDC dc, int x, int y, int w, const DDev& d, int idx) {
    const int cy = y + 31;
    DCheck(dc, x + 14, y + 22, false, false, false);
    DGlyph(dc, d.glyph, x + 66, cy, kDRed);
    const int tx = x + 96;
    const int btnX = x + w - 74 - 12;
    const int verX = x + std::max((int)(w * 0.535), 280);
    DTxt(dc, tx, y + 10, verX - tx - 8, 20, d.cls.empty() ? L"其他设备" : DClassShort(d.clsEn), g_uiBold, kDTxt);
    {
        const int cw = DTxtW(dc, d.cls.empty() ? L"其他设备" : DClassShort(d.clsEn), g_uiBold);
        DTag(dc, tx + cw + 8, y + 12, L"驱动异常", kDRed);
    }
    DTxt(dc, tx, y + 31, verX - tx - 10, 20, d.name, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    DTxt(dc, verX, y, std::max(96, btnX - verX - 10), 62, L"状态: " + DProblemText(d.problem), g_uiBody ? g_uiBody : g_uiFont, kDRed);
    const bool hotBtn = DHot(btnX, y + 16, 74, 30, ID_DEV_FIX, idx);
    DButton(dc, btnX, y + 16, 74, 30, L"修复", 2, true, hotBtn);
}

void DDrawHealthyRow(HDC dc, int x, int y, int w, const DDev& d) {
    const int cy = y + 31;
    DCheck(dc, x + 14, y + 22, false, false, false);
    DGlyph(dc, d.glyph, x + 66, cy, RGB(33, 182, 112));
    const int tx = x + 96;
    const int verX = x + std::max((int)(w * 0.535), 280);
    DTxt(dc, tx, y + 10, verX - tx - 8, 20, DClassShort(d.clsEn), g_uiBold, kDTxt);
    DTxt(dc, tx, y + 31, verX - tx - 10, 20, d.name, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    DTxt(dc, verX, y, std::max(100, (x + w - 116) - verX - 8), 62, L"版本: " + (d.version.empty() ? L"—" : d.version), g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
    DTxt(dc, x + w - 112, y, 98, 62, L"无需更新", g_uiBody ? g_uiBody : g_uiFont, RGB(128, 134, 144), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
}

// ---------------------------------------------------------------- 页面 1：驱动安装
int DVisibleUpdCount() {
    int n = 0;
    for (const auto& u : g_dUpd) if (DUpdVisible(u)) ++n;
    return n;
}

// ---- 驱动安装进度（阶段 + 百分比 + 已下载/总字节）
// 返回进度文案；pct 输出 0..100（-1 表示当前阶段无确定百分比，进度条流动）
std::wstring DOpProgressText(int& pct) {
    pct = -1;
    if (g_dOpStage == 1) return L"正在检索可安装的驱动更新…";
    if (g_dOpStage == 2) {
        if (g_dOpTotal > 0) {
            pct = (int)std::min<unsigned long long>(100, g_dOpGot * 100 / g_dOpTotal);
            return L"正在下载驱动 " + std::to_wstring(pct) + L"%  " + DFmtSize(g_dOpGot) + L" / " + DFmtSize(g_dOpTotal);
        }
        return L"正在下载驱动  " + DFmtSize(g_dOpGot);
    }
    if (g_dOpStage == 3) return L"正在安装驱动，请稍候…";
    return L"正在等待管理员授权并启动安装…";
}

// 圆角进度条：pct >= 0 按百分比填充；pct < 0 时在轨道内往返流动
void DDrawProgressBar(HDC dc, int x, int y, int w, int h, int pct) {
    if (w <= 0 || h <= 0) return;
    FillRoundSolid(dc, { x, y, x + w, y + h }, h / 2, RGB(224, 233, 246));
    if (!DGpReady()) return;
    Gdiplus::Graphics g(dc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);
    {
        Gdiplus::GraphicsPath clip;
        GpRoundRect(clip, (float)x, (float)y, (float)w, (float)h, (float)(h / 2));
        g.SetClip(&clip);
        Gdiplus::SolidBrush br(GpColor(kDBlue));
        if (pct >= 0) {
            const int fw = std::max(h, (int)((long long)w * std::max(0, std::min(100, pct)) / 100));
            g.FillRectangle(&br, x, y, std::min(w, fw), h);
        } else {
            const int segW = std::max(h * 3, w * 3 / 10);
            const int span = std::max(1, w - segW);
            const int period = 1500;
            const int t = (int)(GetTickCount64() % (ULONGLONG)period);
            const int pos = (int)((long long)span * (t < period / 2 ? t : period - t) / (period / 2));
            g.FillRectangle(&br, x + pos, y, segW, h);
        }
        g.ResetClip();
    }
}

void DDrawInstallProgress(HDC dc, int x, int y, int right, int h) {
    int pct = -1;
    const std::wstring t = DOpProgressText(pct);
    HFONT f = g_uiSmall ? g_uiSmall : g_uiFont;
    const int tw = std::min(DTxtW(dc, t, f) + 4, std::max(60, right - x - 120));
    DTxt(dc, x, y, tw, h, t, f, kDBlueTxt);
    const int bx = x + tw + 12;
    const int bw = right - bx;
    if (bw >= 46) DDrawProgressBar(dc, bx, y + h / 2 - 4, bw, 8, pct);
}

// 非安装页时的右下角进度卡片（安装过程中切换到其他页面也能看到进度）
void DDrawOpCard(HDC dc, int W, int H) {
    const int w = 316, h = 56;
    const int x = W - w - 16, y = H - h - 62;
    RECT r = { x, y, x + w, y + h };
    FillRoundSolid(dc, r, 8, RGB(255, 255, 255));
    StrokeRound(dc, r, 8, RGB(214, 224, 240));
    int pct = -1;
    const std::wstring t = DOpProgressText(pct);
    DTxt(dc, x + 16, y + 8, w - 32, 20, t, g_uiSmall ? g_uiSmall : g_uiFont, kDBlueTxt);
    DDrawProgressBar(dc, x + 16, y + 34, w - 32, 8, pct);
}

void DDrawInstall(HDC dc, int W, int H) {
    const int x0 = kDNavW, cw = W - kDNavW;
    int badDev = 0;
    for (const auto& d : g_dDevs) if (d.problem != 0) ++badDev;
    const int updN = DVisibleUpdCount();
    const int totalUpd = badDev + updN;
    const int totalDev = (int)g_dDevs.size();

    // 头部
    const int hcx = x0 + 58, hcy = 86;
    int selCount = 0;
    for (const auto& u : g_dUpd) if (u.selected && DUpdVisible(u)) ++selCount;
    std::wstring sub = L"共找到 " + std::to_wstring(totalDev) + L" 个驱动程序";
    int subLinkX = 0;
    if (g_wuLoading) {
        DCircle(dc, hcx, hcy, 24, kDBlue);
        DTxt(dc, hcx - 4, hcy - 14, 10, 28, L"!", g_uiH2 ? g_uiH2 : g_uiTitle, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DTxt(dc, x0 + 96, 62, cw - 140, 28, L"正在检测驱动更新…", g_uiH2 ? g_uiH2 : g_uiTitle, kDBlueTxt);
        DTxt(dc, x0 + 98, 92, cw - 140, 20, L"正在从 Windows Update 搜索可用驱动，请稍候", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        DButton(dc, W - 24 - 112, 66, 112, 40, L"一键安装", 5, false, false);
    } else {
        const bool err = !g_wuErr.empty();
        const bool has = totalUpd > 0;
        if (err && !has) {
            DStatusRound(dc, hcx, hcy, 24, false);
            DTxt(dc, x0 + 96, 62, cw - 140, 28, L"检测驱动更新失败", g_uiH2 ? g_uiH2 : g_uiTitle, kDRed);
            sub = L"共找到 " + std::to_wstring(totalDev) + L" 个驱动程序";
        } else if (has) {
            DCircle(dc, hcx, hcy, 24, kDBlue);
            DTxt(dc, hcx - 4, hcy - 13, 10, 28, L"!", g_uiH2 ? g_uiH2 : g_uiTitle, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            DTxt(dc, x0 + 96, 62, cw - 140, 28, L"发现 " + std::to_wstring(totalUpd) + L" 个设备的驱动可以升级",
                 g_uiH2 ? g_uiH2 : g_uiTitle, kDBlueTxt);
        } else {
            DStatusRound(dc, hcx, hcy, 24, true);
            DTxt(dc, x0 + 96, 62, cw - 140, 28, L"所有设备的驱动均为最新版本", g_uiH2 ? g_uiH2 : g_uiTitle, kDGreenTxt);
        }
        DTxt(dc, x0 + 98, 92, DTxtW(dc, sub, g_uiBody ? g_uiBody : g_uiFont) + 6, 20, sub, g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        subLinkX = x0 + 98 + DTxtW(dc, sub, g_uiBody ? g_uiBody : g_uiFont) + 12;
        const bool hotRe = DHot(subLinkX, 92, 56, 20, ID_BTN_RECHECK, 0);
        DButton(dc, subLinkX, 92, 56, 20, L"重新检测", 3, true, hotRe);
        if (err && !has) {
            DTxt(dc, subLinkX + 70, 92, W - subLinkX - 100, 20, g_wuErr, g_uiSmall, RGB(170, 120, 60));
        }
        if (selCount > 0) {
            const bool hotAll = DHot(W - 24 - 112, 66, 112, 40, ID_BTN_INSTALL_ALL, 0);
            DButton(dc, W - 24 - 112, 66, 112, 40, L"一键安装", 0, true, hotAll);
        } else {
            DButton(dc, W - 24 - 112, 66, 112, 40, L"一键安装", 5, false, false);
        }
    }

    // 列表（可滚动）
    const int listX = x0 + 8, listW = W - x0 - 16;
    const int listTop = 118, listBot = H - 40;
    if (g_wuLoading) {
        g_dMaxScroll[1] = 0;
        DTxt(dc, x0, listTop + 60, cw, 32, L"正在检测可升级的驱动，请稍候…", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub,
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        // 底部模式栏仍然绘制（见下）
        DFill(dc, x0, H - 38, W, H - 37, kDLine);
        const int ry = H - 28;
        const bool hotS = DHot(x0 + 18, ry - 6, 96, 26, ID_MODE_STABLE, 0);
        DRadio(dc, x0 + 24, ry, !g_dModeLatest, hotS);
        DTxt(dc, x0 + 44, ry - 5, 70, 24, L"稳定模式", g_uiBody ? g_uiBody : g_uiFont, !g_dModeLatest ? kDTxt : RGB(110, 118, 130));
        const bool hotL = DHot(x0 + 122, ry - 6, 96, 26, ID_MODE_LATEST, 0);
        DRadio(dc, x0 + 128, ry, g_dModeLatest, hotL);
        DTxt(dc, x0 + 148, ry - 5, 70, 24, L"最新模式", g_uiBody ? g_uiBody : g_uiFont, g_dModeLatest ? kDTxt : RGB(110, 118, 130));
        if (g_dOp == OP_INSTALL) DDrawInstallProgress(dc, x0 + 240, ry - 5, W - 24, 24);
        return;
    }
    int cur = listTop - g_dScroll[1];
    int contentH = 0;
    const int secH = 40, rowH = 62;
    // 更新区
    const int updRowCount = badDev + updN;
    if (updRowCount > 0) {
        contentH += secH + updRowCount * rowH + 4;
    }
    int healthyCount = 0;
    for (const auto& d : g_dDevs) if (d.problem == 0) ++healthyCount;
    if (healthyCount > 0) contentH += secH + healthyCount * rowH + 6;
    const int maxScroll = std::max(0, contentH - (listBot - listTop));
    g_dMaxScroll[1] = maxScroll;
    g_dScroll[1] = std::max(0, std::min(g_dScroll[1], maxScroll));

    const int saved = SaveDC(dc);
    IntersectClipRect(dc, x0 + 1, listTop, W, listBot);
    cur = listTop - g_dScroll[1];
    auto inView = [&](int y, int h) { return y + h > listTop && y < listBot; };

    if (updRowCount > 0) {
        if (inView(cur, secH)) {
            const bool allSel = updN > 0 && ([&]() { for (const auto& u : g_dUpd) if (DUpdVisible(u) && !u.selected) return false; return true; })();
            const bool hot = DHot(listX + 14, cur + 8, secH + 2, 26, ID_CHK_ALL_UPD, 0);
            DCheck(dc, listX + 14, cur + 11, allSel, updN > 0, hot);
            DTxt(dc, listX + 44, cur, 400, secH, L"下列驱动有新版本升级 (" + std::to_wstring(totalUpd) + L"个)", g_uiBold, kDTxt);
        }
        cur += secH;
        for (int i = 0; i < (int)g_dDevs.size(); ++i) {
            const DDev& d = g_dDevs[i];
            if (d.problem == 0) continue;
            if (inView(cur, rowH)) {
                DDrawDevFixRow(dc, listX, cur, listW, d, i);
                DFill(dc, listX + 12, cur + rowH - 1, listX + listW - 12, cur + rowH, kDLine);
            }
            cur += rowH;
        }
        for (int i = 0; i < (int)g_dUpd.size(); ++i) {
            const DUpd& u = g_dUpd[i];
            if (!DUpdVisible(u)) continue;
            if (inView(cur, rowH)) {
                DDrawUpdateRow(dc, listX, cur, listW, u, i, true, false);
                DFill(dc, listX + 12, cur + rowH - 1, listX + listW - 12, cur + rowH, kDLine);
            }
            cur += rowH;
        }
        cur += 4;
    }
    if (healthyCount > 0) {
        if (inView(cur, secH)) {
            DCheck(dc, listX + 14, cur + 11, false, false, false);
            DTxt(dc, listX + 44, cur, 400, secH, L"无需更新的驱动 (" + std::to_wstring(healthyCount) + L"个)", g_uiBold, kDTxt);
        }
        cur += secH;
        for (const auto& d : g_dDevs) {
            if (d.problem != 0) continue;
            if (inView(cur, rowH)) {
                DDrawHealthyRow(dc, listX, cur, listW, d);
                DFill(dc, listX + 12, cur + rowH - 1, listX + listW - 12, cur + rowH, kDLine);
            }
            cur += rowH;
        }
    }
    RestoreDC(dc, saved);
    DScrollbar(dc, W - 12, listTop, listBot, contentH, g_dScroll[1]);

    // 底部模式栏
    DFill(dc, x0, H - 38, W, H - 37, kDLine);
    {
        const int ry = H - 28;
        const bool hotS = DHot(x0 + 18, ry - 6, 96, 26, ID_MODE_STABLE, 0);
        DRadio(dc, x0 + 24, ry, !g_dModeLatest, hotS);
        DTxt(dc, x0 + 44, ry - 5, 70, 24, L"稳定模式", g_uiBody ? g_uiBody : g_uiFont, !g_dModeLatest ? kDTxt : RGB(110, 118, 130));
        const bool hotL = DHot(x0 + 122, ry - 6, 96, 26, ID_MODE_LATEST, 0);
        DRadio(dc, x0 + 128, ry, g_dModeLatest, hotL);
        DTxt(dc, x0 + 148, ry - 5, 70, 24, L"最新模式", g_uiBody ? g_uiBody : g_uiFont, g_dModeLatest ? kDTxt : RGB(110, 118, 130));
        if (!g_wuLoading && g_wuLoaded && g_wuErr.empty()) {
            DTxt(dc, W - 360, ry - 5, 336, 24, g_dModeLatest ? L"最新模式：包含预览版 / 测试版驱动" : L"稳定模式：仅推荐经过验证的公版驱动",
                 g_uiSmall, RGB(150, 156, 166), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }
        if (g_dOp == OP_INSTALL) {
            DDrawInstallProgress(dc, x0 + 240, ry - 5, W - 24, 24);
        }
    }
}

// ---------------------------------------------------------------- 页面 2：驱动管理
void DDrawManageRowBackup(HDC dc, int x, int y, int w, int idx, int countUnbacked) {
    (void)countUnbacked;
    const DPkg& p = g_dPkgs[idx];
    const int cy = y + 29;
    if (!p.backedUp) {
        const bool hotChk = DHot(x + 8, y + 12, 34, 34, ID_CHK_PKG, idx);
        DCheck(dc, x + 16, y + 20, p.selected, true, hotChk);
    } else {
        DCheck(dc, x + 16, y + 20, false, false, false);
    }
    DGlyph(dc, DGlyphFromClassEn(p.clsEn), x + 70, cy, p.backedUp ? RGB(34, 180, 110) : kDRed);
    const int tx = x + 100;
    const int verX = x + std::max((int)(w * 0.56), 330);
    const int bx = x + w - 74 - 12;
    DTxt(dc, tx, y + 8, verX - tx - 8, 22, p.cls, g_uiBold, kDTxt);
    DTxt(dc, tx, y + 30, verX - tx - 10, 20, p.desc, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    DTxt(dc, verX, y, std::max(120, bx - verX - 10), 58, L"版本: " + p.version, g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
    if (!p.backedUp) {
        const bool hot = DHot(bx, y + 14, 74, 30, ID_BTN_BACKUP_ONE, idx);
        DButton(dc, bx, y + 14, 74, 30, L"备份", 1, true, hot);
    } else {
        DTxt(dc, x + w - 112, y, 98, 58, L"已备份", g_uiBody ? g_uiBody : g_uiFont, RGB(128, 134, 144), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    }
}

void DDrawManageRowRestore(HDC dc, int x, int y, int w, int idx) {
    const DPkg& p = g_dPkgs[idx];
    const int cy = y + 29;
    DGlyph(dc, DGlyphFromClassEn(p.clsEn), x + 36, cy, RGB(34, 180, 110));
    const int tx = x + 66;
    const int verX = x + std::max((int)(w * 0.52), 320);
    const int bx = x + w - 74 - 12;
    DTxt(dc, tx, y + 8, verX - tx - 8, 22, p.cls, g_uiBold, kDTxt);
    DTxt(dc, tx, y + 30, verX - tx - 10, 20, p.desc, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    DTxt(dc, verX, y, std::max(110, bx - 56 - verX - 8), 58, L"版本: " + p.version, g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
    const bool hot = DHot(bx, y + 14, 74, 30, ID_BTN_RESTORE, idx);
    DButton(dc, bx, y + 14, 74, 30, L"还原", 1, true, hot);
    const int dx = bx - 56;
    const bool hotDel = DHot(dx, y + 14, 48, 30, ID_BTN_DELBK, idx);
    DButton(dc, dx, y + 14, 48, 30, L"删除", 4, true, hotDel);
}

void DDrawManageRowUninstall(HDC dc, int x, int y, int w, int idx) {
    const DPkg& p = g_dPkgs[idx];
    const int cy = y + 29;
    DGlyph(dc, DGlyphFromClassEn(p.clsEn), x + 36, cy, kDRed);
    const int tx = x + 66;
    const int verX = x + std::max((int)(w * 0.52), 320);
    const int bx = x + w - 74 - 12;
    DTxt(dc, tx, y + 8, verX - tx - 8, 22, p.cls, g_uiBold, kDTxt);
    DTxt(dc, tx, y + 30, verX - tx - 10, 20, p.desc + L"（" + p.oem + L"）", g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
    DTxt(dc, verX, y, std::max(110, bx - verX - 10), 58, L"版本: " + p.version, g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
    const bool hot = DHot(bx, y + 14, 74, 30, ID_BTN_UNINSTALL, idx);
    DButton(dc, bx, y + 14, 74, 30, L"卸载", 2, true, hot);
}

void DDrawManage(HDC dc, int W, int H) {
    const int x0 = kDNavW, cw = W - kDNavW;
    // 顶部页签：驱动备份 / 驱动还原 / 驱动卸载
    static const wchar_t* kTabs[] = { L"驱动备份", L"驱动还原", L"驱动卸载" };
    const int tabW = 96, tabH = 38, tabY = 8, tabX0 = x0 + 14;
    DFill(dc, x0, tabY + tabH, W, tabY + tabH + 1, RGB(232, 235, 240));
    for (int i = 0; i < 3; ++i) {
        const int tx = tabX0 + i * (tabW + 4);
        const bool act = g_dMgrTab == i;
        const bool hot = DHot(tx, tabY, tabW, tabH + 1, ID_MGRTAB, i);
        RECT tr = { tx, tabY, tx + tabW, tabY + tabH };
        if (act) {
            DFill(dc, tx, tabY + 1, tx + tabW, tabY + tabH, RGB(255, 255, 255));
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(226, 230, 236));
            HPEN op = (HPEN)SelectObject(dc, pen);
            MoveToEx(dc, tx, tabY + tabH, nullptr); LineTo(dc, tx, tabY + 2);
            LineTo(dc, tx + 2, tabY); LineTo(dc, tx + tabW - 2, tabY);
            LineTo(dc, tx + tabW, tabY + 2); LineTo(dc, tx + tabW, tabY + tabH);
            SelectObject(dc, op);
            DeleteObject(pen);
        } else if (hot) {
            DFill(dc, tx, tabY, tx + tabW, tabY + tabH, RGB(244, 247, 251));
        }
        DTxt(dc, tx, tabY, tabW, tabH, kTabs[i], act ? g_uiBold : g_uiBody, act ? kDTxt : RGB(110, 118, 130),
             DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    if (g_dMgrTab != 2) DFill(dc, tabX0 + (g_dMgrTab == 0 ? 0 : tabW + 4), tabY + tabH, tabX0 + (g_dMgrTab == 0 ? tabW : tabW * 2 + 4), tabY + tabH + 1, RGB(255, 255, 255));

    const int total = (int)g_dPkgs.size();
    int unbacked = 0, backed = 0, selUnbacked = 0;
    for (const auto& p : g_dPkgs) {
        if (p.backedUp) ++backed;
        else { ++unbacked; if (p.selected) ++selUnbacked; }
    }

    const int hcx = x0 + 58, hcy = 98;
    // 头部
    if (g_dMgrTab == 0) {
        if (unbacked > 0) {
            DStatusRound(dc, hcx, hcy, 24, false);
            DTxt(dc, x0 + 96, 74, cw - 160, 30, L"目前有" + std::to_wstring(unbacked) + L"个驱动没有备份，建议立即备份",
                 g_uiH2 ? g_uiH2 : g_uiTitle, kDRed);
        } else {
            DStatusRound(dc, hcx, hcy, 24, true);
            DTxt(dc, x0 + 96, 74, cw - 160, 30, L"所有驱动均已完成备份", g_uiH2 ? g_uiH2 : g_uiTitle, kDGreenTxt);
        }
        DTxt(dc, x0 + 98, 106, 300, 20, L"共找到" + std::to_wstring(total) + L"个驱动程序", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        if (selUnbacked > 0) {
            const bool hot = DHot(W - 24 - 112, 78, 112, 40, ID_BTN_BACKUP_ALL, 0);
            DButton(dc, W - 24 - 112, 78, 112, 40, L"开始备份", 0, true, hot);
        } else {
            DButton(dc, W - 24 - 112, 78, 112, 40, L"开始备份", 5, false, false);
        }
    } else if (g_dMgrTab == 1) {
        if (backed > 0) {
            DStatusRound(dc, hcx, hcy, 24, true);
            DTxt(dc, x0 + 96, 74, cw - 260, 30, L"已备份驱动共 " + std::to_wstring(backed) + L" 个", g_uiH2 ? g_uiH2 : g_uiTitle, kDGreenTxt);
            DTxt(dc, x0 + 98, 106, cw - 140, 20, L"可将备份还原到系统，或删除不再需要的备份", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        } else {
            DStatusRound(dc, hcx, hcy, 24, false, true);
            DTxt(dc, x0 + 96, 74, cw - 160, 30, L"还没有已备份的驱动", g_uiH2 ? g_uiH2 : g_uiTitle, kDTxt);
            DTxt(dc, x0 + 98, 106, cw - 140, 20, L"请先在「驱动备份」中备份当前驱动，备份后可在此还原", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        }
        const bool hot = DHot(W - 24 - 108, 80, 108, 36, ID_BTN_OPENBK, 0);
        DButton(dc, W - 24 - 108, 80, 108, 36, L"打开备份目录", 1, backed > 0, hot);
    } else {
        DCircle(dc, hcx, hcy, 24, kDBlue);
        DTxt(dc, hcx - 4, hcy - 13, 10, 28, L"!", g_uiH2 ? g_uiH2 : g_uiTitle, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DTxt(dc, x0 + 96, 74, cw - 260, 30, L"已安装的第三方驱动包共 " + std::to_wstring(total) + L" 个", g_uiH2 ? g_uiH2 : g_uiTitle, kDBlueTxt);
        DTxt(dc, x0 + 98, 106, cw - 140, 20, L"卸载会将驱动包从系统中移除，操作前建议先备份", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        const bool hot = DHot(W - 24 - 108, 80, 108, 36, ID_BTN_DEVMGR, 0);
        DButton(dc, W - 24 - 108, 80, 108, 36, L"设备管理器", 1, true, hot);
    }

    // 列表
    const int listX = x0 + 8, listW = W - x0 - 16;
    const int listTop = 148, listBot = H - 18;
    const int secH = 38, rowH = 58;
    struct Item { int kind; int idx; };   // kind 0 段落标题 1 行
    std::vector<Item> items;
    if (g_dMgrTab == 0) {
        if (unbacked > 0) {
            items.push_back({ 0, 0 });
            for (int i = 0; i < total; ++i) if (!g_dPkgs[i].backedUp) items.push_back({ 1, i });
        }
        if (backed > 0) {
            items.push_back({ 0, 1 });
            for (int i = 0; i < total; ++i) if (g_dPkgs[i].backedUp) items.push_back({ 1, i });
        }
    } else if (g_dMgrTab == 1) {
        if (backed > 0) {
            items.push_back({ 0, 2 });
            for (int i = 0; i < total; ++i) if (g_dPkgs[i].backedUp) items.push_back({ 1, i });
        }
    } else {
        if (total > 0) {
            items.push_back({ 0, 3 });
            for (int i = 0; i < total; ++i) items.push_back({ 1, i });
        }
    }
    int contentH = 0;
    for (const auto& it : items) contentH += it.kind == 0 ? secH : rowH;
    contentH += 8;
    const int maxScroll = std::max(0, contentH - (listBot - listTop));
    g_dMaxScroll[2] = maxScroll;
    g_dScroll[2] = std::max(0, std::min(g_dScroll[2], maxScroll));

    const int saved = SaveDC(dc);
    IntersectClipRect(dc, x0 + 1, listTop, W, listBot);
    int cur = listTop - g_dScroll[2];
    auto inView = [&](int y, int h) { return y + h > listTop && y < listBot; };
    for (const auto& it : items) {
        if (it.kind == 0) {
            if (inView(cur, secH)) {
                std::wstring label;
                COLORREF col = kDTxt;
                if (it.idx == 0) { label = L"下列设备驱动未备份 (" + std::to_wstring(unbacked) + L"个)"; col = kDRed; }
                else if (it.idx == 1) label = L"下列设备驱动已备份 (" + std::to_wstring(backed) + L"个)";
                else if (it.idx == 2) label = L"已备份的驱动 (" + std::to_wstring(backed) + L"个)";
                else label = L"已安装的第三方驱动包 (" + std::to_wstring(total) + L"个)";
                if (it.idx == 0) {
                    const bool allSel = selUnbacked == unbacked && unbacked > 0;
                    const bool hot = DHot(listX + 16, cur + 6, secH + 2, 26, ID_CHK_ALL_PKG, 0);
                    DCheck(dc, listX + 16, cur + 9, allSel, unbacked > 0, hot);
                    DTxt(dc, listX + 46, cur, 420, secH, label, g_uiBold, col);
                } else {
                    DTxt(dc, listX + 16, cur, 420, secH, label, g_uiBold, col);
                }
            }
            cur += secH;
        } else {
            if (inView(cur, rowH)) {
                if (g_dMgrTab == 0) DDrawManageRowBackup(dc, listX, cur, listW, it.idx, unbacked);
                else if (g_dMgrTab == 1) DDrawManageRowRestore(dc, listX, cur, listW, it.idx);
                else DDrawManageRowUninstall(dc, listX, cur, listW, it.idx);
                DFill(dc, listX + 12, cur + rowH - 1, listX + listW - 12, cur + rowH, kDLine);
            }
            cur += rowH;
        }
    }
    RestoreDC(dc, saved);
    DScrollbar(dc, W - 12, listTop, listBot, contentH, g_dScroll[2]);

    if (g_dOp == OP_BACKUP || g_dOp == OP_RESTORE || g_dOp == OP_UNINSTALL) {
        DTxt(dc, x0 + 24, H - 30, cw - 48, 20, g_dOpDesc, g_uiSmall, kDBlueTxt);
    }
}

// ---------------------------------------------------------------- 页面 3：驱动搜索
void DSearchBarLayout(int W, int& comboX, int& comboW, int& editX, int& editW, int& btnX, int& btnW, int& y, int& h) {
    const int x0 = kDNavW;
    y = 226; h = 38;
    comboX = x0 + 44; comboW = 118;
    btnW = 98;
    const int right = W - 28;
    btnX = right - btnW;
    editX = comboX + comboW;
    editW = std::max(160, btnX - editX);
}

void DPlaceSearchEdit(int W, int H) {
    if (!g_dSearchEdit) return;
    if (g_dPage != 3) { ShowWindow(g_dSearchEdit, SW_HIDE); return; }
    int cx, cw, ex, ew, bx, bw, y, h;
    DSearchBarLayout(W, cx, cw, ex, ew, bx, bw, y, h);
    MoveWindow(g_dSearchEdit, ex + 10, y + 6, std::max(80, ew - 20), h - 12, TRUE);
    ShowWindow(g_dSearchEdit, SW_SHOW);
    (void)H;
}

void DDrawSearch(HDC dc, int W, int H) {
    const int x0 = kDNavW, cw = W - kDNavW;
    // 大标题（绿色高亮“品牌或型号”）
    {
        const std::wstring p1 = L"请输入驱动设备的";
        const std::wstring p2 = L"品牌或型号";
        HFONT f1 = g_uiH0N ? g_uiH0N : g_uiTitle;
        HFONT f2 = g_uiH0 ? g_uiH0 : g_uiTitle;
        const int w1 = DTxtW(dc, p1, f1), w2 = DTxtW(dc, p2, f2);
        const int sx = x0 + (cw - (w1 + w2)) / 2;
        const int ty = 146;
        DTxt(dc, sx, ty, w1 + 4, 40, p1, f1, RGB(34, 40, 50), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DTxt(dc, sx + w1 + 2, ty, w2 + 4, 40, p2, f2, kDGreen, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
    int cmbX, cmbW, editX, editW, btnX, btnW, by, bh;
    DSearchBarLayout(W, cmbX, cmbW, editX, editW, btnX, btnW, by, bh);
    // 下拉类别
    {
        const bool hot = DHot(cmbX, by, cmbW, bh, ID_COMBO, 0);
        RECT r = { cmbX, by, cmbX + cmbW, by + bh };
        FillRoundSolid(dc, r, 2, RGB(255, 255, 255));
        StrokeRound(dc, r, 2, hot ? kDGreen : RGB(214, 219, 226));
        static const wchar_t* kCats[] = { L"全部驱动", L"打印机驱动", L"声卡驱动", L"显卡驱动", L"网卡驱动", L"主板驱动", L"蓝牙驱动", L"摄像头驱动", L"键鼠驱动" };
        const int ci = (g_dSearchCat >= 0 && g_dSearchCat < 9) ? g_dSearchCat : 0;
        DTxt(dc, cmbX + 14, by, cmbW - 36, bh, kCats[ci], g_uiBody ? g_uiBody : g_uiFont, RGB(52, 60, 72));
        const Gdiplus::PointF arrows[] = { { (float)(cmbX + cmbW - 22), (float)(by + bh / 2 - 2) },
                                           { (float)(cmbX + cmbW - 17), (float)(by + bh / 2 + 3) },
                                           { (float)(cmbX + cmbW - 12), (float)(by + bh / 2 - 2) } };
        GpPolyline(dc, arrows, 3, RGB(96, 104, 118), 2.0f);
    }
    // 输入框外框（真实的 EDIT 子控件覆盖在其上）
    {
        RECT er = { editX, by, editX + editW, by + bh };
        FillRoundSolid(dc, er, 2, RGB(255, 255, 255));
        StrokeRound(dc, er, 2, kDGreen, 2);
    }
    // 搜索按钮
    {
        const bool hot = DHot(btnX, by - 2, btnW, bh + 4, ID_BTN_SEARCH, 0);
        RECT br = { btnX, by - 2, btnX + btnW, by + bh + 2 };
        FillRoundSolid(dc, br, 2, hot ? RGB(24, 168, 96) : kDGreen);
        DTxt(dc, btnX, by - 2, btnW, bh + 4, L"搜索驱动", g_uiBold, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
    // 微软更新目录搜索链接
    {
        const bool hot = DHot(editX, by + bh + 10, 180, 24, ID_LINK_CATALOG, 0);
        DButton(dc, editX, by + bh + 10, 180, 24, L"在微软更新目录中搜索 ›", 3, true, hot);
    }
    // 下载目录
    {
        const bool hot = DHot(W - 28 - 92, H - 22 - 34, 92, 34, ID_BTN_DLDIR, 0);
        DButton(dc, W - 28 - 92, H - 22 - 34, 92, 34, L"下载目录", 1, true, hot);
    }
    // 结果区域
    const int listX = x0 + 40, listW = W - x0 - 68;
    const int listTop = 322, listBot = H - 70;
    const int rowH = 62;
    if (g_dSearchBusy) {
        DTxt(dc, listX, listTop, listW, 40, L"正在搜索驱动，请稍候…", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
        g_dMaxScroll[3] = 0;
    } else if (g_dSearchDone) {
        const int total = (int)g_dSearchRes.size();
        if (total == 0) {
            const std::wstring msg = (g_wuErr.empty() ? L"未找到匹配的驱动，"
                                                      : (L"驱动更新服务暂不可用：" + g_wuErr + L"；")) +
                                     L"可点击上方「在微软更新目录中搜索」试试";
            DTxt(dc, listX, listTop, listW, 40, msg, g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
            g_dMaxScroll[3] = 0;
        } else {
            const int contentH = total * rowH + 6;
            const int maxScroll = std::max(0, contentH - (listBot - listTop));
            g_dMaxScroll[3] = maxScroll;
            g_dScroll[3] = std::max(0, std::min(g_dScroll[3], maxScroll));
            const int saved = SaveDC(dc);
            IntersectClipRect(dc, x0 + 20, listTop, W, listBot);
            int cur = listTop - g_dScroll[3];
            for (int k = 0; k < total; ++k) {
                const int ui = g_dSearchRes[k];
                if (ui < 0 || ui >= (int)g_dUpd.size()) continue;
                if (cur + rowH > listTop && cur < listBot) {
                    const DUpd& u = g_dUpd[ui];
                    DGlyph(dc, u.glyph, listX + 28, cur + 31, RGB(33, 182, 112));
                    const int tx = listX + 58;
                    const int btnX2 = listX + listW - 74 - 10;
                    const int verX = listX + std::max((int)(listW * 0.52), 270);
                    DTxt(dc, tx, cur + 10, verX - tx - 8, 20, u.cls, g_uiBold, kDTxt);
                    {
                        const int cwd = DTxtW(dc, u.cls, g_uiBold);
                        DTag(dc, tx + cwd + 8, cur + 12, u.tag, u.tag == L"公版" ? kDOrange : kDTagBlue);
                    }
                    DTxt(dc, tx, cur + 31, verX - tx - 10, 20, u.model.empty() ? u.title : u.model, g_uiBody ? g_uiBody : g_uiFont, RGB(122, 128, 138));
                    DTxt(dc, verX, cur, std::max(96, btnX2 - 100 - verX - 8), 62, L"版本: " + u.version, g_uiBody ? g_uiBody : g_uiFont, RGB(64, 72, 84));
                    DTxt(dc, btnX2 - 100, cur, 88, 62, u.sizeText, g_uiBody ? g_uiBody : g_uiFont, RGB(70, 78, 90), DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                    const bool hot = DHot(btnX2, cur + 16, 74, 30, ID_BTN_RESULT_INSTALL, ui);
                    DButton(dc, btnX2, cur + 16, 74, 30, L"安装", 1, true, hot);
                    DFill(dc, listX + 4, cur + rowH - 1, listX + listW - 4, cur + rowH, kDLine);
                }
                cur += rowH;
            }
            RestoreDC(dc, saved);
            DScrollbar(dc, W - 14, listTop, listBot, contentH, g_dScroll[3]);
        }
    } else {
        g_dMaxScroll[3] = 0;
    }
    // 下拉浮层（最后绘制，保证在其它元素之上）
    if (g_dSearchComboOpen) {
        static const wchar_t* kCats[] = { L"全部驱动", L"打印机驱动", L"声卡驱动", L"显卡驱动", L"网卡驱动", L"主板驱动", L"蓝牙驱动", L"摄像头驱动", L"键鼠驱动" };
        const int n = 9, ih = 30, pw = 150;
        const int px = cmbX, py = by + bh + 2, ph = n * ih;
        // 阴影
        FillRoundSolid(dc, { px + 3, py + 3, px + pw + 3, py + ph + 3 }, 3, RGB(226, 230, 236));
        RECT pr = { px, py, px + pw, py + ph };
        FillRoundSolid(dc, pr, 3, RGB(255, 255, 255));
        StrokeRound(dc, pr, 3, RGB(210, 216, 224));
        for (int i = 0; i < n; ++i) {
            const int iy = py + i * ih;
            const bool hot = DHot(px, iy, pw, ih, ID_COMBO_ITEM, i);
            if (hot) DFill(dc, px + 1, iy, px + pw - 1, iy + ih, RGB(240, 246, 253));
            DTxt(dc, px + 14, iy, pw - 20, ih, kCats[i], g_uiBody ? g_uiBody : g_uiFont,
                 i == g_dSearchCat ? kDGreenTxt : RGB(52, 60, 72));
        }
    }
}

// ---------------------------------------------------------------- 页面 4：硬件信息
std::wstring DRegStr(HKEY root, const wchar_t* sub, const wchar_t* name) {
    HKEY h = nullptr;
    std::wstring out;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ | KEY_WOW64_64KEY, &h) == ERROR_SUCCESS) {
        RegQueryStr(h, name, out);
        RegCloseKey(h);
    }
    return Trim(out);
}

void DDrawHardware(HDC dc, int W, int H) {
    const int x0 = kDNavW, cw = W - kDNavW;
    DTxt(dc, x0 + 28, 22, cw - 260, 34, L"硬件信息", g_uiH2 ? g_uiH2 : g_uiTitle, kDTxt);
    DTxt(dc, x0 + 29, 54, cw - 260, 20, L"查看当前电脑的硬件配置与系统信息", g_uiBody ? g_uiBody : g_uiFont, kDTxtSub);
    {
        const bool hotR = DHot(W - 24 - 100 - 96, 30, 96, 34, ID_BTN_HW_REFRESH, 0);
        DButton(dc, W - 24 - 100 - 96, 30, 96, 34, L"重新扫描", 1, true, hotR);
        const bool hotD = DHot(W - 24 - 100, 30, 100, 34, ID_BTN_DEVMGR, 0);
        DButton(dc, W - 24 - 100, 30, 100, 34, L"设备管理器", 1, true, hotD);
    }
    struct KV { std::wstring k, v; };
    std::vector<KV> rows;
    rows.push_back({ L"操作系统", DWinVer() + L"（内部版本 " + DRegStr(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion", L"CurrentBuildNumber") + L"）" });
    std::wstring cpu = DRegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
    rows.push_back({ L"处理器", cpu.empty() ? L"未知" : cpu });
    {
        MEMORYSTATUSEX ms = {};
        ms.dwLength = sizeof(ms);
        if (GlobalMemoryStatusEx(&ms)) {
            wchar_t b[64] = {};
            swprintf_s(b, L"%.1f GB（可用 %.1f GB）", (double)ms.ullTotalPhys / (1024.0 * 1024.0 * 1024.0),
                       (double)ms.ullAvailPhys / (1024.0 * 1024.0 * 1024.0));
            rows.push_back({ L"内存", b });
        }
    }
    {
        std::wstring gpus;
        for (const auto& d : g_dDevs) {
            if (LowerStr(d.clsEn) != L"display") continue;
            if (!gpus.empty()) gpus += L" / ";
            gpus += d.name;
            if (!d.provider.empty()) gpus += L"（" + d.provider + L"）";
        }
        rows.push_back({ L"显卡", gpus.empty() ? L"未检测到" : gpus });
    }
    {
        const std::wstring bm = DRegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BaseBoardManufacturer");
        const std::wstring bp = DRegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BaseBoardProduct");
        rows.push_back({ L"主板", (bm + L" " + bp).empty() ? L"未知" : (bm + L" " + bp) });
    }
    {
        const std::wstring bv = DRegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BIOSVendor");
        const std::wstring bver = DRegStr(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\BIOS", L"BIOSVersion");
        rows.push_back({ L"BIOS", (bv + L" " + bver).empty() ? L"未知" : (bv + L" " + bver) });
    }
    {
        wchar_t sys[MAX_PATH] = {};
        GetEnvironmentVariableW(L"SystemDrive", sys, MAX_PATH);
        const std::wstring root = std::wstring(sys[0] ? sys : L"C:") + L"\\";
        ULARGE_INTEGER avail = {}, total = {}, freeB = {};
        if (GetDiskFreeSpaceExW(root.c_str(), &avail, &total, &freeB)) {
            wchar_t b[128] = {};
            swprintf_s(b, L"共 %.1f GB，可用 %.1f GB", (double)total.QuadPart / 1073741824.0, (double)freeB.QuadPart / 1073741824.0);
            rows.push_back({ L"系统盘", b });
        }
    }
    {
        int bad = 0;
        for (const auto& d : g_dDevs) if (d.problem != 0) ++bad;
        rows.push_back({ L"设备状态", L"共 " + std::to_wstring(g_dDevs.size()) + L" 个设备" +
            (bad ? (L"，" + std::to_wstring(bad) + L" 个驱动异常") : std::wstring(L"，驱动状态全部正常")) });
    }
    int cur = 96;
    const int rowH = 50;
    RECT card = { x0 + 24, cur, W - 24, std::min(H - 16, cur + (int)rows.size() * rowH + 8) };
    FillRoundSolid(dc, card, 8, RGB(250, 251, 253));
    StrokeRound(dc, card, 8, RGB(234, 238, 243));
    cur += 4;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (cur + rowH > H - 16) break;
        DTxt(dc, x0 + 48, cur, 110, rowH, rows[i].k, g_uiBold, kDTxtSub);
        DTxt(dc, x0 + 158, cur, W - 24 - 22 - (x0 + 158), rowH, rows[i].v, g_uiBody ? g_uiBody : g_uiFont, kDTxt);
        if (i + 1 < rows.size()) DFill(dc, x0 + 48, cur + rowH - 1, W - 48, cur + rowH, kDLine);
        cur += rowH;
    }
}

// ---------------------------------------------------------------- 主绘制 / 交互
void DDrawToast(HDC dc, int W, int H) {
    if (g_dToast.empty()) return;
    const int tw = DTxtW(dc, g_dToast, g_uiBody ? g_uiBody : g_uiFont);
    const int w = std::min(W - 40, tw + 32), h = 36;
    const bool card = (g_dOp == OP_INSTALL && g_dPage != 1);
    const int x = W - w - 20, y = H - h - 20 - (card ? 66 : 0);
    RECT r = { x, y, x + w, y + h };
    FillRoundSolid(dc, r, 6, RGB(52, 58, 70));
    DTxt(dc, x + 16, y, w - 32, h, g_dToast, g_uiBody ? g_uiBody : g_uiFont, RGB(255, 255, 255));
}

void DDriverPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    MemPaint mp;
    mp.Begin(hwnd, ps);
    HDC dc = mp.dc;
    const int W = mp.w, H = mp.h;
    g_dHot.clear();
    DFill(dc, 0, 0, W, H, RGB(255, 255, 255));
    DDrawSidebar(dc, W, H);
    switch (g_dPage) {
    case 0: DDrawDiag(dc, W, H); break;
    case 1: DDrawInstall(dc, W, H); break;
    case 2: DDrawManage(dc, W, H); break;
    case 3: DDrawSearch(dc, W, H); break;
    default: DDrawHardware(dc, W, H); break;
    }
    if (g_dOp == OP_INSTALL && g_dPage != 1) DDrawOpCard(dc, W, H);
    DDrawToast(dc, W, H);
    // 记录当前悬停，用于鼠标变更时决定是否重绘
    g_dHoverId = 0; g_dHoverParam = 0;
    if (g_dMouseOn) {
        for (int i = (int)g_dHot.size() - 1; i >= 0; --i) {
            if (PtInRect(&g_dHot[i].r, g_dMouse)) { g_dHoverId = g_dHot[i].id; g_dHoverParam = g_dHot[i].param; break; }
        }
    }
    mp.End();
    EndPaint(hwnd, &ps);
}

DRegion* DHitHot(POINT p) {
    for (int i = (int)g_dHot.size() - 1; i >= 0; --i)
        if (PtInRect(&g_dHot[i].r, p)) return &g_dHot[i];
    return nullptr;
}

void DRescanAll() {
    DScanDevices();
    DScanPkgs();
}

void DOpenCatalog() {
    std::wstring q = Trim(g_dSearchKw);
    if (q.empty()) {
        static const wchar_t* kQ[] = { L"", L"printer", L"audio", L"display", L"net", L"chipset", L"bluetooth", L"camera", L"keyboard" };
        const int ci = (g_dSearchCat >= 0 && g_dSearchCat < 9) ? g_dSearchCat : 0;
        q = kQ[ci];
    }
    std::wstring enc;
    {
        const int len = WideCharToMultiByte(CP_UTF8, 0, q.c_str(), (int)q.size(), nullptr, 0, nullptr, nullptr);
        std::string u8((size_t)std::max(0, len), '\0');
        if (len > 0) WideCharToMultiByte(CP_UTF8, 0, q.c_str(), (int)q.size(), &u8[0], len, nullptr, nullptr);
        for (unsigned char c : u8) {
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.') enc += (wchar_t)c;
            else { wchar_t b[8] = {}; swprintf_s(b, L"%%%02X", (unsigned)c); enc += b; }
        }
    }
    const std::wstring url = L"https://www.catalog.update.microsoft.com/Search.aspx?q=" + enc;
    ShellExecuteW(g_dHwnd, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void DTrimAll(bool select) {
    for (auto& u : g_dUpd) if (DUpdVisible(u)) u.selected = select;
    InvalidateRect(g_dHwnd, nullptr, FALSE);
}

void DOnClick(int id, int param) {
    switch (id) {
    case ID_NAV:
        if (param >= 0 && param <= 4 && param != g_dPage) {
            g_dPage = param;
            g_dSearchComboOpen = false;
            RECT rc = {};
            GetClientRect(g_dHwnd, &rc);
            DPlaceSearchEdit(rc.right, rc.bottom);
            if (g_dPage == 1 && !g_wuLoaded && !g_wuLoading) DStartWuQuery(false);
            if (g_dPage == 3 && g_dSearchEdit) SetFocus(g_dSearchEdit);
            InvalidateRect(g_dHwnd, nullptr, FALSE);
        }
        break;
    case ID_MGRTAB:
        if (g_dMgrTab != param) { g_dMgrTab = param; g_dScroll[2] = 0; InvalidateRect(g_dHwnd, nullptr, FALSE); }
        break;
    case ID_BTN_CANCEL_SCAN:
        g_diagScanning = false;
        g_diagMode = 2;
        KillTimer(g_dHwnd, 1);
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        break;
    case ID_BTN_RESCAN_DIAG:
        DRescanAll();
        DStartDiag();
        break;
    case ID_BTN_FIXALL:
        DDiagFixAll();
        break;
    case ID_ROW_FIX:
        DDiagFixOne(param);
        break;
    case ID_ROW_IGNORE:
        if (param >= 0 && param < (int)g_diag.size()) { g_diag[param].state = 2; InvalidateRect(g_dHwnd, nullptr, FALSE); }
        break;
    case ID_BTN_RECHECK:
        DRescanAll();
        DStartWuQuery(false);
        DToast(L"正在重新检测驱动更新…");
        break;
    case ID_CHK_ALL_UPD: {
        bool allSel = true;
        for (const auto& u : g_dUpd) if (DUpdVisible(u) && !u.selected) { allSel = false; break; }
        DTrimAll(!allSel);
        break;
    }
    case ID_CHK_UPD:
        if (param >= 0 && param < (int)g_dUpd.size()) {
            g_dUpd[param].selected = !g_dUpd[param].selected;
            InvalidateRect(g_dHwnd, nullptr, FALSE);
        }
        break;
    case ID_BTN_UPGRADE:
        DInstallOne(param);
        break;
    case ID_BTN_INSTALL_ALL:
        DInstallSelected();
        break;
    case ID_DEV_FIX:
        if (RunElevatedHidden(L"pnputil.exe", L"/scan-devices", TempFilePath(L"wm_drv_scan.exit"))) {
            DToast(L"已请求系统重新扫描硬件，稍后点击「重新检测」");
            g_diagRecheckAt = GetTickCount64() + 3000;
        }
        break;
    case ID_MODE_STABLE:
        if (g_dModeLatest) { g_dModeLatest = false; for (auto& u : g_dUpd) u.selected = false; g_dScroll[1] = 0; InvalidateRect(g_dHwnd, nullptr, FALSE); }
        break;
    case ID_MODE_LATEST:
        if (!g_dModeLatest) { g_dModeLatest = true; for (auto& u : g_dUpd) u.selected = false; g_dScroll[1] = 0; InvalidateRect(g_dHwnd, nullptr, FALSE); }
        break;
    case ID_CHK_ALL_PKG: {
        int unbacked = 0, sel = 0;
        for (const auto& p : g_dPkgs) { if (!p.backedUp) { ++unbacked; if (p.selected) ++sel; } }
        const bool target = !(unbacked > 0 && sel == unbacked);
        for (auto& p : g_dPkgs) if (!p.backedUp) p.selected = target;
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        break;
    }
    case ID_CHK_PKG:
        if (param >= 0 && param < (int)g_dPkgs.size() && !g_dPkgs[param].backedUp) {
            g_dPkgs[param].selected = !g_dPkgs[param].selected;
            InvalidateRect(g_dHwnd, nullptr, FALSE);
        }
        break;
    case ID_BTN_BACKUP_ONE:
        DStartBackupOne(param);
        break;
    case ID_BTN_BACKUP_ALL: {
        std::vector<std::wstring> oems;
        for (const auto& p : g_dPkgs) if (!p.backedUp && p.selected) oems.push_back(p.oem);
        DStartBackup(oems);
        break;
    }
    case ID_BTN_RESTORE:
        DStartRestore(param);
        break;
    case ID_BTN_DELBK:
        DDeleteBackup(param);
        break;
    case ID_BTN_UNINSTALL:
        DStartUninstall(param);
        break;
    case ID_BTN_OPENBK:
        DOpenFolder(DBackupRoot());
        break;
    case ID_BTN_DEVMGR:
        ShellExecuteW(g_dHwnd, L"open", L"devmgmt.msc", nullptr, nullptr, SW_SHOWNORMAL);
        break;
    case ID_BTN_HW_REFRESH:
        DRescanAll();
        DToast(L"硬件信息已刷新");
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        break;
    case ID_COMBO:
        g_dSearchComboOpen = !g_dSearchComboOpen;
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        break;
    case ID_COMBO_ITEM:
        g_dSearchCat = param;
        g_dSearchComboOpen = false;
        if (g_dSearchDone || g_dSearchBusy) DStartSearch();
        InvalidateRect(g_dHwnd, nullptr, FALSE);
        break;
    case ID_BTN_SEARCH:
        DStartSearch();
        break;
    case ID_BTN_DLDIR:
        DOpenFolder(DDownloadRoot());
        break;
    case ID_LINK_CATALOG:
        DOpenCatalog();
        break;
    case ID_BTN_RESULT_INSTALL:
        DInstallOne(param);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK DSearchEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) { DStartSearch(); return 0; }
    if (msg == WM_CHAR && wp == L'\r') return 0;
    return CallWindowProcW(g_dEditOldProc, hwnd, msg, wp, lp);
}

LRESULT CALLBACK DriverProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    {
        LRESULT capOut = 0;
        if (CaptionShortcutProc(hwnd, msg, wp, lp, 4, capOut)) return capOut;
    }
    switch (msg) {
    case WM_CREATE: {
        g_dHwnd = hwnd;
        g_dPage = 0;
        g_dMgrTab = 0;
        g_dScroll[0] = g_dScroll[1] = g_dScroll[2] = g_dScroll[3] = 0;
        g_dHoverId = 0; g_dMouseOn = false;
        g_dOp = OP_NONE;
        g_dToast.clear();
        g_dSearchComboOpen = false;
        g_dSearchBusy = g_dSearchDone = false;
        g_dSearchRes.clear();
        g_dSearchCat = 0;
        g_dSearchKw.clear();
        g_wuLoading = false; g_wuLoaded = false; g_wuAutoInstall = false; g_wuSearchAfter = false; g_wuErr.clear();
        g_dModeLatest = false;
        for (auto& u : g_dUpd) u.selected = false;
        {
            HDC sdc = GetDC(nullptr);
            const int dpi = GetDeviceCaps(sdc, LOGPIXELSY);
            ReleaseDC(nullptr, sdc);
            g_dEditFont = CreateFontW(-MulDiv(11, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                      DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                      DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        }
        g_dSearchEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | ES_LEFT,
                                        0, 0, 100, 24, hwnd, nullptr, nullptr, nullptr);
        if (g_dSearchEdit) {
            SendMessageW(g_dSearchEdit, WM_SETFONT, (WPARAM)g_dEditFont, TRUE);
            SendMessageW(g_dSearchEdit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
            g_dEditOldProc = (WNDPROC)SetWindowLongPtrW(g_dSearchEdit, GWLP_WNDPROC, (LONG_PTR)DSearchEditProc);
            ShowWindow(g_dSearchEdit, SW_HIDE);
        }
        DRescanAll();
        DStartDiag();
        DStartWuQuery(false);
        SetTimer(hwnd, 2, 200, nullptr);
        return 0;
    }
    case WM_SIZE: {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        DPlaceSearchEdit(rc.right, rc.bottom);
        LayoutToolShortcutButton(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 900;
        mmi->ptMinTrackSize.y = 580;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        DDriverPaint(hwnd);
        return 0;
    case WM_TIMER:
        if (wp == 1) DDiagTick();
        else if (wp == 2) DPollTick();
        return 0;
    case WM_APP + 1: {
        g_wuLoading = false;
        g_wuLoaded = true;
        g_wuErr = g_wuTmpErr;
        g_dUpd.swap(g_wuTmpList);
        g_wuTmpList.clear();
        for (auto& u : g_dUpd) u.selected = false;
        g_dScroll[1] = 0;
        if (g_wuAutoInstall) {
            g_wuAutoInstall = false;
            for (auto& u : g_dUpd) if (DUpdVisible(u)) u.selected = true;
            if (DVisibleUpdCount() > 0) DInstallSelected();
            else DToast(L"未检测到可升级的驱动，当前驱动均为最新");
        }
        if (g_wuSearchAfter) {
            g_wuSearchAfter = false;
            g_dSearchBusy = true;
            DFinishSearch();
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g_dMouse = p;
        g_dMouseOn = true;
        TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        DRegion* h = DHitHot(p);
        const int nid = h ? h->id : 0, npar = h ? h->param : 0;
        if (nid != g_dHoverId || npar != g_dHoverParam) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_dMouseOn = false;
        g_dMouse.x = g_dMouse.y = -1;
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT p = {};
            GetCursorPos(&p);
            ScreenToClient(hwnd, &p);
            if (DHitHot(p)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        }
        break;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        DRegion* h = DHitHot(p);
        if (h) {
            const int id = h->id, par = h->param;
            DOnClick(id, par);
        } else if (g_dSearchComboOpen) {
            g_dSearchComboOpen = false;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (g_dPage >= 1 && g_dPage <= 3) {
            const int step = (g_dPage == 2) ? 58 : 62;
            g_dScroll[g_dPage] -= (delta / 120) * step * 2;
            if (g_dScroll[g_dPage] < 0) g_dScroll[g_dPage] = 0;
            if (g_dScroll[g_dPage] > g_dMaxScroll[g_dPage]) g_dScroll[g_dPage] = g_dMaxScroll[g_dPage];
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_COMMAND: {
        // EDIT 的 EN_CHANGE 等无需处理
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        g_diagScanning = false;
        if (g_dSearchEdit) { DestroyWindow(g_dSearchEdit); g_dSearchEdit = nullptr; g_dEditOldProc = nullptr; }
        if (g_dEditFont) { DeleteObject(g_dEditFont); g_dEditFont = nullptr; }
        if (g_dHwnd == hwnd) g_dHwnd = nullptr;
        if (g_standaloneTool) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ================================================================ 定时关机
const wchar_t* kSClass = L"WmShutdownWnd";
HWND g_sHwnd = nullptr;
HWND g_sTitle = nullptr, g_sSub = nullptr, g_sNote = nullptr, g_sMsg = nullptr;
HWND g_sLblMin = nullptr, g_sLblMinUnit = nullptr, g_sLblTime = nullptr, g_sLblTimeHint = nullptr;
HWND g_sMinEdit = nullptr, g_sTimeEdit = nullptr;
HWND g_sBtnMin = nullptr, g_sBtnTime = nullptr, g_sBtnCancel = nullptr;
HWND g_sBtnQuick[4] = {};
long long g_sAt = 0;   // 定时关机/重启 Unix 时间戳（一次性任务，0 = 未设置）
int g_sAction = 0;     // 0 = 关机  1 = 重启
bool g_sRepeat = false; // 每日循环开关：界面上的「每日循环」是否勾选
bool g_sDailyOn = false; // 每日循环计划任务是否已创建并生效
int g_sRepH = 3, g_sRepM = 0;

enum {
    IDS_TITLE = 1201, IDS_SUB, IDS_NOTE, IDS_MSG,
    IDS_LBL_MIN, IDS_LBL_MIN_UNIT, IDS_LBL_TIME, IDS_LBL_TIME_HINT,
    IDS_MIN_EDIT, IDS_TIME_EDIT, IDS_BTN_MIN, IDS_BTN_TIME, IDS_BTN_CANCEL,
    IDS_QUICK_BASE = 1220,
    IDS_SEG_SHUT, IDS_SEG_REST, IDS_REPEAT_TOGGLE
};

long long NowUnix() {
    FILETIME ft = {};
    GetSystemTimeAsFileTime(&ft);
    ULARGE_INTEGER u = {};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (long long)((u.QuadPart - 116444736000000000ULL) / 10000000ULL);
}

std::wstring FormatLocalUnix(long long at) {
    const unsigned long long ticks = (unsigned long long)at * 10000000ULL + 116444736000000000ULL;
    FILETIME ft = {};
    ft.dwLowDateTime = (DWORD)(ticks & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ticks >> 32);
    FILETIME lf = {};
    FileTimeToLocalFileTime(&ft, &lf);
    SYSTEMTIME st = {};
    FileTimeToSystemTime(&lf, &st);
    wchar_t buf[64] = {};
    swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}

std::wstring FormatCountdown(long long sec) {
    if (sec < 0) sec = 0;
    int hh = (int)(sec / 3600);
    const int mm = (int)((sec % 3600) / 60);
    const int ss = (int)(sec % 60);
    if (hh > 999) hh = 999;
    wchar_t buf[48] = {};
    swprintf_s(buf, L"%02d:%02d:%02d", hh, mm, ss);
    return buf;
}

std::wstring ShutdownStatePath() {
    wchar_t base[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, SHGFP_TYPE_CURRENT, base))) return L"";
    const std::wstring root = std::wstring(base) + L"\\3A Wall Motion";
    const std::wstring cfg = root + L"\\config";
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW(cfg.c_str(), nullptr);
    return cfg + L"\\shutdown_at.txt";
}

// 状态文件：at|action|repeatToggle|dailyOn|hh|mm
void SaveShutdownAt(long long at) {
    const std::wstring path = ShutdownStatePath();
    if (path.empty()) return;
    if (at <= 0 && !g_sDailyOn && g_sAction == 0 && !g_sRepeat) {
        DeleteFileW(path.c_str());
        return;
    }
    char buf[128] = {};
    snprintf(buf, sizeof(buf), "%lld|%d|%d|%d|%d|%d", at, g_sAction, g_sRepeat ? 1 : 0,
             g_sDailyOn ? 1 : 0, g_sRepH, g_sRepM);
    const std::string s(buf);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, s.data(), (DWORD)s.size(), &wr, nullptr);
    CloseHandle(h);
}

void LoadShutdownState() {
    g_sAt = 0; g_sAction = 0; g_sRepeat = false; g_sDailyOn = false; g_sRepH = 3; g_sRepM = 0;
    const std::wstring path = ShutdownStatePath();
    if (path.empty()) return;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[128] = {};
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(h);
    if (rd == 0) return;
    std::string s(buf);
    std::vector<std::string> tok;
    size_t p = 0;
    while (p <= s.size()) {
        const size_t q = s.find('|', p);
        tok.push_back(s.substr(p, q == std::string::npos ? std::string::npos : q - p));
        if (q == std::string::npos) break;
        p = q + 1;
    }
    const long long v = _strtoi64(tok[0].c_str(), nullptr, 10);
    if (v > 0) g_sAt = v;
    if (tok.size() > 1) g_sAction = (_strtoi64(tok[1].c_str(), nullptr, 10) != 0) ? 1 : 0;
    if (tok.size() > 2) g_sRepeat = (_strtoi64(tok[2].c_str(), nullptr, 10) != 0);
    if (tok.size() > 3) g_sDailyOn = (_strtoi64(tok[3].c_str(), nullptr, 10) != 0);
    if (tok.size() > 4) { const long long hh = _strtoi64(tok[4].c_str(), nullptr, 10); if (hh >= 0 && hh <= 23) g_sRepH = (int)hh; }
    if (tok.size() > 5) { const long long mm = _strtoi64(tok[5].c_str(), nullptr, 10); if (mm >= 0 && mm <= 59) g_sRepM = (int)mm; }
}

// 下一次出现 hh:mm（本地时间）的 Unix 时间戳：今天已过就顺延到明天
long long NextDailyUnix(int hh, int mm) {
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    SYSTEMTIME tgt = now;
    tgt.wHour = (WORD)hh;
    tgt.wMinute = (WORD)mm;
    tgt.wSecond = 0;
    tgt.wMilliseconds = 0;
    FILETIME fn = {}, ft = {};
    SystemTimeToFileTime(&now, &fn);
    SystemTimeToFileTime(&tgt, &ft);
    ULARGE_INTEGER un = {}, ut = {};
    un.LowPart = fn.dwLowDateTime; un.HighPart = fn.dwHighDateTime;
    ut.LowPart = ft.dwLowDateTime; ut.HighPart = ft.dwHighDateTime;
    long long diff = (long long)((ut.QuadPart - un.QuadPart) / 10000000ULL);
    if (diff < 1) diff += 86400;
    return NowUnix() + diff;
}

const wchar_t* kDailyTaskName = L"WallMotion_DailyPower";
bool ShutdownActive() { return g_sDailyOn || g_sAt > NowUnix(); }
long long ShutdownTargetUnix() {
    if (g_sDailyOn) return NextDailyUnix(g_sRepH, g_sRepM);
    return g_sAt;
}
const wchar_t* ShutdownVerb() { return g_sAction == 1 ? L"重启" : L"关机"; }

// 调用系统程序（Created without window）并等待退出，返回退出码；CreateProcess 失败时返回 0xFFFFFFFE
DWORD RunExeWait(const std::wstring& exe, const std::wstring& args) {
    std::wstring cmd = L"\"" + exe + L"\" " + args;
    std::vector<wchar_t> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back(0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(exe.c_str(), cmdbuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                        nullptr, nullptr, &si, &pi))
        return 0xFFFFFFFE;
    WaitForSingleObject(pi.hProcess, 8000);
    DWORD code = 0xFFFFFFFF;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return code;
}

// 调用系统 shutdown.exe，返回其退出码（0 成功）；CreateProcess 失败时返回 0xFFFFFFFE
DWORD RunShutdownCmd(const std::wstring& args) {
    wchar_t sys[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0) return 0xFFFFFFFE;
    return RunExeWait(std::wstring(sys) + L"\\shutdown.exe", args);
}

// 调用 schtasks.exe（每日循环的长期任务落到 Windows 计划任务里，本程序退出后仍会按时执行）
DWORD RunSchtasks(const std::wstring& args) {
    wchar_t sys[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0) return 0xFFFFFFFE;
    return RunExeWait(std::wstring(sys) + L"\\schtasks.exe", args);
}

bool ParseIntExact(const std::wstring& s, int& out) {
    if (s.empty() || s.size() > 5) return false;
    for (wchar_t c : s) if (c < L'0' || c > L'9') return false;
    out = (int)wcstol(s.c_str(), nullptr, 10);
    return true;
}

void ShutdownRefresh();

// ---- 定时关机界面（自绘卡片、圆角按钮与内联状态提示，跟随浅色卡片风格）
struct ShutdownUIState {
    RECT hero = {};
    RECT quick[4] = {};
    RECT cardMin = {}, cardTime = {};
    RECT fieldMin = {}, fieldTime = {};
    RECT btnMin = {}, btnTime = {}, btnCancel = {}, msg = {};
    RECT seg[2] = {};        // 顶部「关机 / 重启」分段选择
    RECT repeatRow = {};     // 每日循环（长期任务）设置行
    RECT repeatToggle = {};  // 该行右侧开关
    bool tracking = false;
    int hover = 0;
    int press = 0;
};
ShutdownUIState g_sUI;
HFONT g_sfTitle = nullptr, g_sfSection = nullptr, g_sfLabel = nullptr, g_sfBody = nullptr;
HFONT g_sfSmall = nullptr, g_sfBig = nullptr, g_sfBtn = nullptr, g_sfEdit = nullptr;
HBRUSH g_sEditBrush = nullptr;
std::wstring g_sStatusMsg;
int g_sStatusKind = 0;   // 0 普通 1 错误 2 成功
int g_sQuickSel = -1;

void EnsureShutdownFonts() {
    EnsureUiFonts();
    if (g_sfTitle) return;
    HDC dc = GetDC(nullptr);
    const int dpi = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    auto mk = [&](int pt, int weight) {
        return CreateFontW(-MulDiv(pt, dpi, 72), 0, 0, 0, weight, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    g_sfTitle = mk(17, FW_BOLD);
    g_sfSection = mk(11, FW_SEMIBOLD);
    g_sfLabel = mk(9, FW_SEMIBOLD);
    g_sfBody = mk(9, FW_NORMAL);
    g_sfSmall = mk(8, FW_NORMAL);
    g_sfBig = mk(25, FW_BOLD);
    g_sfBtn = mk(10, FW_SEMIBOLD);
    g_sfEdit = mk(12, FW_SEMIBOLD);
    if (!g_sEditBrush) g_sEditBrush = CreateSolidBrush(RGB(244, 248, 254));
}

void FillShutdownRound(HDC dc, const RECT& r, int rad, COLORREF fill) {
    HBRUSH br = CreateSolidBrush(fill);
    HBRUSH old = (HBRUSH)SelectObject(dc, br);
    if (rad > 0) {
        HPEN pen = CreatePen(PS_SOLID, 1, fill);
        HPEN op = (HPEN)SelectObject(dc, pen);
        RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
        SelectObject(dc, op);
        DeleteObject(pen);
    } else {
        FillRect(dc, &r, br);
    }
    SelectObject(dc, old);
    DeleteObject(br);
}

void StrokeShutdownRound(HDC dc, const RECT& r, int rad, COLORREF col, int width = 1) {
    HPEN pen = CreatePen(PS_SOLID, width, col);
    HPEN op = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    if (rad > 0) RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    else Rectangle(dc, r.left, r.top, r.right, r.bottom);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}

void FillShutdownGradient(HDC dc, const RECT& r, int rad, COLORREF top, COLORREF bottom) {
    HRGN rgn = rad > 0 ? CreateRoundRectRgn(r.left - 1, r.top - 1, r.right + 1, r.bottom + 1, rad * 2 + 1, rad * 2 + 1) : nullptr;
    const int saved = SaveDC(dc);
    if (rgn) SelectClipRgn(dc, rgn);
    const int h = std::max(1, (int)(r.bottom - r.top));
    const int bands = std::min(48, std::max(8, h));
    for (int i = 0; i < bands; ++i) {
        const int y1 = r.top + h * i / bands;
        const int y2 = r.top + h * (i + 1) / bands;
        COLORREF c = RGB(
            GetRValue(top) + (GetRValue(bottom) - GetRValue(top)) * i / std::max(1, bands - 1),
            GetGValue(top) + (GetGValue(bottom) - GetGValue(top)) * i / std::max(1, bands - 1),
            GetBValue(top) + (GetBValue(bottom) - GetBValue(top)) * i / std::max(1, bands - 1));
        RECT band = { r.left, y1, r.right, y2 + 1 };
        HBRUSH br = CreateSolidBrush(c);
        FillRect(dc, &band, br);
        DeleteObject(br);
    }
    RestoreDC(dc, saved);
    if (rgn) DeleteObject(rgn);
}

void DrawShutdownLabel(HDC dc, const std::wstring& s, HFONT font, COLORREF col, RECT r, UINT flags) {
    HFONT old = (HFONT)SelectObject(dc, font ? font : g_uiFont);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    DrawTextW(dc, s.c_str(), (int)s.size(), &r, flags);
    if (old) SelectObject(dc, old);
}

void DrawShutdownClock(HDC dc, int cx, int cy, int rad, COLORREF col) {
    HPEN pen = CreatePen(PS_SOLID, 2, col);
    HPEN op = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    Ellipse(dc, cx - rad, cy - rad, cx + rad + 1, cy + rad + 1);
    MoveToEx(dc, cx, cy, nullptr);
    LineTo(dc, cx, cy - rad + 3);
    MoveToEx(dc, cx, cy, nullptr);
    LineTo(dc, cx + rad - 3, cy + 1);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(pen);
}

int ShutdownHitTest(int x, int y) {
    POINT pt = { x, y };
    for (int i = 0; i < 4; ++i)
        if (PtInRect(&g_sUI.quick[i], pt)) return IDS_QUICK_BASE + i;
    if (PtInRect(&g_sUI.seg[0], pt)) return IDS_SEG_SHUT;
    if (PtInRect(&g_sUI.seg[1], pt)) return IDS_SEG_REST;
    if (PtInRect(&g_sUI.repeatRow, pt)) return IDS_REPEAT_TOGGLE;
    if (PtInRect(&g_sUI.btnMin, pt)) return IDS_BTN_MIN;
    if (PtInRect(&g_sUI.btnTime, pt)) return IDS_BTN_TIME;
    if (PtInRect(&g_sUI.btnCancel, pt)) return IDS_BTN_CANCEL;
    return 0;
}

void ShutdownSetStatus(const std::wstring& msg, int kind = 0) {
    g_sStatusMsg = msg;
    g_sStatusKind = kind;
    if (g_sHwnd) InvalidateRect(g_sHwnd, nullptr, FALSE);
}

// 设置一次性定时（延时 sec 秒后关机/重启）；会顺带清掉每日循环任务，避免两套计划互相打架
void ShutdownApplySeconds(long long sec) {
    if (sec < 1) return;
    // 覆盖已有系统计划：先撤销旧计划，再提交新计划
    RunShutdownCmd(L"/a");
    if (g_sDailyOn) {
        RunSchtasks(std::wstring(L"/Delete /TN \"") + kDailyTaskName + L"\" /F");
        g_sDailyOn = false;
    }
    const std::wstring verb = ShutdownVerb();
    const std::wstring args = std::wstring(L"/") + (g_sAction == 1 ? L"r" : L"s") + L" /f /t " + std::to_wstring(sec) +
                              L" /c \"3A动态桌面：定时" + verb + L"\"";
    const DWORD code = RunShutdownCmd(args);
    if (code == 0) {
        g_sAt = NowUnix() + sec;
        SaveShutdownAt(g_sAt);
        ShutdownSetStatus(L"已设置定时" + verb + L"：" + FormatLocalUnix(g_sAt), 2);
        ShutdownRefresh();
        return;
    }
    wchar_t msg[256] = {};
    if (code == 0xFFFFFFFE) {
        swprintf_s(msg, L"设置定时%ls失败：无法启动系统关机程序。", verb.c_str());
    } else {
        swprintf_s(msg, L"设置定时%ls失败（系统返回代码 %lu），请确认当前账户有权限关机/重启。", verb.c_str(), (unsigned long)code);
    }
    ShutdownSetStatus(msg, 1);
}

// 每日循环（长期任务）：注册 Windows 计划任务，每天 hh:mm 执行关机 / 重启
void ShutdownApplyDaily(int hh, int mm) {
    wchar_t sys[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0) { ShutdownSetStatus(L"创建每日任务失败：找不到系统目录。", 1); return; }
    const std::wstring exe = std::wstring(sys) + L"\\shutdown.exe";
    const std::wstring verb = ShutdownVerb();
    wchar_t st[16] = {};
    swprintf_s(st, L"%02d:%02d", hh, mm);
    const std::wstring tr = exe + (g_sAction == 1 ? L" /r /f /t 0" : L" /s /f /t 0");
    // 覆盖旧任务：先撤销一次性系统计划 & 删除同名任务，再创建
    RunShutdownCmd(L"/a");
    RunSchtasks(std::wstring(L"/Delete /TN \"") + kDailyTaskName + L"\" /F");
    const std::wstring args = std::wstring(L"/Create /TN \"") + kDailyTaskName + L"\" /TR \"" + tr +
                              L"\" /SC DAILY /ST " + st + L" /F";
    const DWORD code = RunSchtasks(args);
    if (code == 0) {
        g_sAt = 0;
        g_sDailyOn = true;
        g_sRepeat = true;
        g_sRepH = hh;
        g_sRepM = mm;
        SaveShutdownAt(0);
        ShutdownSetStatus(L"已创建每日定时" + verb + L"任务：每天 " + st + L" 自动" + verb + L"（长期任务）", 2);
        ShutdownRefresh();
        return;
    }
    wchar_t msg[256] = {};
    if (code == 0xFFFFFFFE) {
        swprintf_s(msg, L"创建每日任务失败：无法启动系统计划任务程序。");
    } else {
        swprintf_s(msg, L"创建每日任务失败（系统返回代码 %lu），请确认当前账户有权限创建计划任务。", (unsigned long)code);
    }
    ShutdownSetStatus(msg, 1);
}

void ShutdownSetMinutes(int mins) {
    if (mins < 1 || mins > 10080) {
        ShutdownSetStatus(L"请输入 1–10080 之间的分钟数（最长 7 天）。", 1);
        if (g_sMinEdit) { SetFocus(g_sMinEdit); SendMessageW(g_sMinEdit, EM_SETSEL, 0, -1); }
        return;
    }
    ShutdownApplySeconds((long long)mins * 60);
}

void ShutdownCustomMinutes() {
    wchar_t buf[64] = {};
    if (g_sMinEdit) GetWindowTextW(g_sMinEdit, buf, 64);
    int mins = 0;
    if (!ParseIntExact(Trim(buf), mins) || mins < 1 || mins > 10080) {
        ShutdownSetStatus(L"请输入 1–10080 之间的分钟数（最长 7 天）。", 1);
        if (g_sMinEdit) { SetFocus(g_sMinEdit); SendMessageW(g_sMinEdit, EM_SETSEL, 0, -1); }
        return;
    }
    ShutdownApplySeconds((long long)mins * 60);
}

void ShutdownSetAtClock() {
    wchar_t buf[64] = {};
    if (g_sTimeEdit) GetWindowTextW(g_sTimeEdit, buf, 64);
    std::wstring s = Trim(buf);
    for (auto& ch : s) if (ch == L'：') ch = L':';
    const size_t pos = s.find(L':');
    int h = -1, m = -1;
    if (pos == std::wstring::npos || s.find(L':', pos + 1) != std::wstring::npos ||
        !ParseIntExact(Trim(s.substr(0, pos)), h) || !ParseIntExact(Trim(s.substr(pos + 1)), m) ||
        h < 0 || h > 23 || m < 0 || m > 59) {
        ShutdownSetStatus(L"请输入正确的时间，格式为 时:分（24 小时制），例如 23:30。", 1);
        if (g_sTimeEdit) { SetFocus(g_sTimeEdit); SendMessageW(g_sTimeEdit, EM_SETSEL, 0, -1); }
        return;
    }
    if (g_sRepeat) {   // 每日循环：注册长期计划任务
        ShutdownApplyDaily(h, m);
        return;
    }
    SYSTEMTIME now = {};
    GetLocalTime(&now);
    SYSTEMTIME tgt = now;
    tgt.wHour = (WORD)h;
    tgt.wMinute = (WORD)m;
    tgt.wSecond = 0;
    tgt.wMilliseconds = 0;
    FILETIME fn = {}, ft = {};
    SystemTimeToFileTime(&now, &fn);
    SystemTimeToFileTime(&tgt, &ft);
    ULARGE_INTEGER un = {}, ut = {};
    un.LowPart = fn.dwLowDateTime; un.HighPart = fn.dwHighDateTime;
    ut.LowPart = ft.dwLowDateTime; ut.HighPart = ft.dwHighDateTime;
    long long diff = (long long)((ut.QuadPart - un.QuadPart) / 10000000ULL);
    if (diff < 1) diff += 86400;   // 该时刻今天已过，顺延到明天
    ShutdownApplySeconds(diff);
}

void ShutdownCancel() {
    const bool hadAt = g_sAt > 0;
    const bool hadDaily = g_sDailyOn;
    const std::wstring verb = ShutdownVerb();
    const DWORD code = RunShutdownCmd(L"/a");
    if (hadDaily) RunSchtasks(std::wstring(L"/Delete /TN \"") + kDailyTaskName + L"\" /F");
    g_sAt = 0;
    g_sDailyOn = false;
    SaveShutdownAt(0);
    if (hadDaily) ShutdownSetStatus(L"已取消每日定时" + verb + L"任务", 0);
    else if (hadAt) ShutdownSetStatus(L"已取消定时" + verb, 0);
    else ShutdownSetStatus(code == 0 ? L"已取消系统关机计划" : L"当前没有正在进行的定时任务", 0);
    g_sQuickSel = -1;
    ShutdownRefresh();
}

void ShutdownRefresh() {
    if (!g_sHwnd) return;
    const long long now = NowUnix();
    if (!g_sDailyOn && g_sAt > 0 && g_sAt <= now) {
        g_sAt = 0;
        SaveShutdownAt(0);
        g_sStatusMsg = std::wstring(L"定时") + ShutdownVerb() + L"时间已到，Windows 正在执行。";
        g_sStatusKind = 0;
        g_sQuickSel = -1;
    }
    InvalidateRect(g_sHwnd, nullptr, FALSE);
}

void ShutdownLayout(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = std::max(320, (int)rc.right);
    const int H = std::max(260, (int)rc.bottom);
    const int m = (W < 640) ? 20 : 26;
    const int inner = std::max(280, W - m * 2);

    // 顶部「关机 / 重启」分段切换
    {
        const int sy = 16, sh = 32, sw = 72, sgap = 4;
        const int sx = m + inner - (sw * 2 + sgap);
        g_sUI.seg[0] = { sx, sy, sx + sw, sy + sh };
        g_sUI.seg[1] = { sx + sw + sgap, sy, sx + sw * 2 + sgap, sy + sh };
    }

    const int bottomY = H - 48;
    g_sUI.btnCancel = { m, bottomY, m + 150, bottomY + 34 };
    g_sUI.msg = { g_sUI.btnCancel.right + 16, bottomY + 6, m + inner, bottomY + 34 };

    const int rowsBottom = bottomY - 14;
    const int rowH = 64, rowGap = 9;
    const int timeY = rowsBottom - rowH;
    const int minY = timeY - rowGap - rowH;
    const int repH = 44;
    const int repY = minY - rowGap - repH;

    const int chipsH = 52, chipGap = 12;
    const int chipsY = repY - 12 - chipsH;
    const int cw = std::max(88, (inner - chipGap * 3) / 4);
    for (int i = 0; i < 4; ++i) {
        const int x = m + i * (cw + chipGap);
        g_sUI.quick[i] = { x, chipsY, x + cw, chipsY + chipsH };
    }

    g_sUI.repeatRow = { m, repY, m + inner, repY + repH };
    g_sUI.repeatToggle = { g_sUI.repeatRow.right - 16 - 48, repY + (repH - 26) / 2,
                           g_sUI.repeatRow.right - 16, repY + (repH - 26) / 2 + 26 };

    const int quickLabelY = chipsY - 24;
    const int heroY = 74;
    const int heroB = std::max(heroY + 86, quickLabelY - 8);
    g_sUI.hero = { m, heroY, m + inner, heroB };

    g_sUI.cardMin = { m, minY, m + inner, minY + rowH };
    g_sUI.cardTime = { m, timeY, m + inner, timeY + rowH };

    const int fw = 104, fh = 34;
    g_sUI.fieldMin = { g_sUI.cardMin.left + 176, minY + (rowH - fh) / 2,
                       g_sUI.cardMin.left + 176 + fw, minY + (rowH - fh) / 2 + fh };
    g_sUI.fieldTime = { g_sUI.cardTime.left + 176, timeY + (rowH - fh) / 2,
                        g_sUI.cardTime.left + 176 + fw, timeY + (rowH - fh) / 2 + fh };

    const int bw = 140, bh = 38;
    g_sUI.btnMin = { g_sUI.cardMin.right - 16 - bw, minY + (rowH - bh) / 2,
                     g_sUI.cardMin.right - 16, minY + (rowH - bh) / 2 + bh };
    const int bwt = 150;
    g_sUI.btnTime = { g_sUI.cardTime.right - 16 - bwt, timeY + (rowH - bh) / 2,
                      g_sUI.cardTime.right - 16, timeY + (rowH - bh) / 2 + bh };

    auto placeEdit = [&](HWND e, const RECT& f) {
        if (!e) return;
        MoveWindow(e, f.left + 8, f.top + 3, std::max(20, (int)(f.right - f.left) - 16),
                   std::max(18, (int)(f.bottom - f.top) - 6), TRUE);
    };
    placeEdit(g_sMinEdit, g_sUI.fieldMin);
    placeEdit(g_sTimeEdit, g_sUI.fieldTime);
}

void ShutdownInvoke(int id) {
    static const int kQuickMins[4] = { 15, 30, 60, 120 };
    if (id >= IDS_QUICK_BASE && id < IDS_QUICK_BASE + 4) {
        const int idx = id - IDS_QUICK_BASE;
        g_sQuickSel = idx;
        if (g_sMinEdit) SetWindowTextW(g_sMinEdit, std::to_wstring(kQuickMins[idx]).c_str());
        ShutdownSetMinutes(kQuickMins[idx]);
    } else if (id == IDS_SEG_SHUT || id == IDS_SEG_REST) {
        g_sAction = (id == IDS_SEG_REST) ? 1 : 0;
        SaveShutdownAt(g_sAt);
        ShutdownSetStatus(L"当前模式：" + std::wstring(ShutdownVerb()) + L"（再点下方按钮即可设置）", 0);
    } else if (id == IDS_REPEAT_TOGGLE) {
        g_sRepeat = !g_sRepeat;
        if (!g_sRepeat) {
            if (g_sDailyOn) {
                RunSchtasks(std::wstring(L"/Delete /TN \"") + kDailyTaskName + L"\" /F");
                g_sDailyOn = false;
                ShutdownSetStatus(L"已关闭每日循环并删除长期任务", 0);
            } else {
                ShutdownSetStatus(L"已关闭每日循环 · 改为一次性定时", 0);
            }
        } else {
            ShutdownSetStatus(L"每日循环已开启：填入时刻后点「每日定时执行」创建长期任务", 0);
        }
        SaveShutdownAt(g_sAt);
    } else if (id == IDS_BTN_MIN) {
        g_sQuickSel = -1;
        ShutdownCustomMinutes();
    } else if (id == IDS_BTN_TIME) {
        g_sQuickSel = -1;
        ShutdownSetAtClock();
    } else if (id == IDS_BTN_CANCEL) {
        g_sQuickSel = -1;
        ShutdownCancel();
    }
    if (g_sHwnd) InvalidateRect(g_sHwnd, nullptr, FALSE);
}

void ShutdownPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC dc0 = BeginPaint(hwnd, &ps);
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = std::max(1, (int)rc.right), H = std::max(1, (int)rc.bottom);

    HDC dc = CreateCompatibleDC(dc0);
    HBITMAP bmp = CreateCompatibleBitmap(dc0, W, H);
    HGDIOBJ oldBmp = SelectObject(dc, bmp);
    SetBkMode(dc, TRANSPARENT);

    // 页面背景：极浅蓝白渐变，保持与白色卡片协调
    RECT full = { 0, 0, W, H };
    FillShutdownGradient(dc, full, 0, RGB(251, 253, 255), RGB(240, 246, 253));

    const int m = (W < 640) ? 20 : 26;
    const int inner = std::max(280, W - m * 2);
    const long long now = NowUnix();
    const bool active = g_sDailyOn || g_sAt > now;
    const std::wstring verb = ShutdownVerb();
    const long long tgtAt = g_sDailyOn ? NextDailyUnix(g_sRepH, g_sRepM) : g_sAt;

    // 顶部标题区
    DrawShutdownLabel(dc, g_sAction == 1 ? L"定时重启" : L"定时关机", g_sfTitle, RGB(22, 32, 51),
                      RECT{ m, 16, W - m, 48 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawShutdownLabel(dc, g_sAction == 1 ? L"延时、指定时刻或每日循环自动重启电脑 · 可随时取消"
                                         : L"延时、指定时刻或每日循环自动关闭电脑 · 可随时取消",
                      g_sfBody, RGB(119, 132, 152),
                      RECT{ m + 1, 46, W - m, 66 }, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 顶部「关机 / 重启」分段切换
    for (int i = 0; i < 2; ++i) {
        const RECT& sr = g_sUI.seg[i];
        const bool cur = (g_sAction == i);
        const bool hot = (g_sUI.hover == (i == 0 ? IDS_SEG_SHUT : IDS_SEG_REST));
        FillShutdownRound(dc, sr, 14, cur ? RGB(37, 99, 235) : (hot ? RGB(224, 235, 253) : RGB(233, 240, 250)));
        if (cur) StrokeShutdownRound(dc, sr, 14, RGB(30, 86, 220));
        DrawShutdownLabel(dc, i == 0 ? L"关机" : L"重启", g_sfBtn,
                          cur ? RGB(255, 255, 255) : RGB(66, 82, 108), sr,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // 状态主卡片
    const RECT& hero = g_sUI.hero;
    if (active) {
        FillShutdownGradient(dc, hero, 16, RGB(47, 112, 246), RGB(29, 86, 220));
        StrokeShutdownRound(dc, hero, 16, RGB(37, 99, 235));
    } else {
        FillShutdownGradient(dc, hero, 16, RGB(255, 255, 255), RGB(239, 245, 253));
        StrokeShutdownRound(dc, hero, 16, RGB(220, 229, 242));
    }

    // 左上角状态胶囊
    RECT pill = { hero.left + 18, hero.top + 15, hero.left + 168, hero.top + 41 };
    FillShutdownRound(dc, pill, 13, active ? RGB(86, 133, 250) : RGB(235, 241, 250));
    {
        const int dotCx = pill.left + 14, dotCy = (pill.top + pill.bottom) / 2;
        HBRUSH dotBr = CreateSolidBrush(active ? RGB(255, 255, 255) : RGB(158, 170, 188));
        HBRUSH od = (HBRUSH)SelectObject(dc, dotBr);
        HPEN pen = CreatePen(PS_SOLID, 1, active ? RGB(255, 255, 255) : RGB(158, 170, 188));
        HPEN op = (HPEN)SelectObject(dc, pen);
        Ellipse(dc, dotCx - 3, dotCy - 3, dotCx + 4, dotCy + 4);
        SelectObject(dc, op);
        SelectObject(dc, od);
        DeleteObject(pen);
        DeleteObject(dotBr);
    }
    const wchar_t* pillText = active
        ? (g_sDailyOn ? (g_sAction == 1 ? L"每日定时重启中" : L"每日定时关机中")
                      : (g_sAction == 1 ? L"定时重启已设置" : L"定时关机已设置"))
        : (g_sAction == 1 ? L"尚未设置定时重启" : L"尚未设置定时关机");
    DrawShutdownLabel(dc, pillText, g_sfLabel,
                      active ? RGB(255, 255, 255) : RGB(73, 88, 110),
                      RECT{ pill.left + 26, pill.top, pill.right - 8, pill.bottom },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT detail = { hero.left + 19, pill.bottom + 7, hero.right - 230, hero.bottom - 8 };
    std::wstring detailText;
    if (active) {
        if (g_sDailyOn) {
            wchar_t tb[16] = {};
            swprintf_s(tb, L"%02d:%02d", g_sRepH, g_sRepM);
            detailText = std::wstring(L"每天 ") + tb + L" 自动" + verb + L"（长期任务）";
        } else {
            detailText = L"将在 " + FormatLocalUnix(g_sAt) + L" 自动" + verb;
        }
    } else {
        detailText = L"选择下方延时或指定时刻，即可开始倒计时";
    }
    DrawShutdownLabel(dc, detailText, g_sfBody,
                      active ? RGB(220, 233, 255) : RGB(118, 131, 150),
                      detail, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 右侧倒计时区
    RECT rLabel = { hero.right - 230, hero.top + 13, hero.right - 20, hero.top + 33 };
    DrawShutdownLabel(dc, active ? (g_sDailyOn ? L"距下次执行" : L"剩余时间") : L"当前状态", g_sfSmall,
                      active ? RGB(214, 228, 255) : RGB(138, 150, 170),
                      rLabel, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
    RECT rBig = { hero.right - 260, hero.top + 31, hero.right - 16, hero.bottom - 6 };
    std::wstring bigText = active ? FormatCountdown(tgtAt - now) : std::wstring(L"未开始");
    DrawShutdownLabel(dc, bigText, g_sfBig,
                      active ? RGB(255, 255, 255) : RGB(164, 176, 194),
                      rBig, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // 快捷延时标题
    const int chipsY = g_sUI.quick[0].top;
    DrawShutdownLabel(dc, L"快捷延时", g_sfSection, RGB(68, 82, 105),
                      RECT{ m + 2, chipsY - 26, m + 180, chipsY - 4 },
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    DrawShutdownLabel(dc, L"点击即可立即设置", g_sfSmall, RGB(147, 160, 179),
                      RECT{ W - m - 160, chipsY - 26, W - m - 2, chipsY - 4 },
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    // 四个快捷延时按钮
    static const wchar_t* kQuickLabels[4] = { L"15 分钟", L"30 分钟", L"1 小时", L"2 小时" };
    for (int i = 0; i < 4; ++i) {
        const RECT& r = g_sUI.quick[i];
        const bool selected = (g_sQuickSel == i);
        const bool hot = (g_sUI.hover == IDS_QUICK_BASE + i);
        const bool down = hot && (g_sUI.press == IDS_QUICK_BASE + i);
        const COLORREF fill = selected ? RGB(231, 240, 255)
                                      : (down ? RGB(219, 232, 255)
                                              : (hot ? RGB(242, 247, 255) : RGB(255, 255, 255)));
        const COLORREF border = selected ? RGB(59, 130, 246)
                                         : (hot ? RGB(143, 177, 245) : RGB(223, 231, 244));
        FillShutdownRound(dc, r, 12, fill);
        StrokeShutdownRound(dc, r, 12, border, selected ? 2 : 1);
        const COLORREF fg = selected ? RGB(29, 86, 220) : RGB(45, 58, 79);
        const COLORREF ico = selected ? RGB(37, 99, 235) : (hot ? RGB(59, 130, 246) : RGB(110, 125, 148));
        const std::wstring text = kQuickLabels[i];
        RECT tr = { 0, 0, 0, 0 };
        HFONT oldF = (HFONT)SelectObject(dc, g_sfSection);
        DrawTextW(dc, text.c_str(), -1, &tr, DT_CALCRECT | DT_SINGLELINE);
        SelectObject(dc, oldF);
        const int tw = tr.right - tr.left;
        const int total = 18 + 8 + tw;
        const int startX = r.left + std::max(6, ((int)(r.right - r.left) - total) / 2);
        const int midY = (r.top + r.bottom) / 2;
        DrawShutdownClock(dc, startX + 8, midY, 7, ico);
        DrawShutdownLabel(dc, text, g_sfSection, fg,
                          RECT{ startX + 26, r.top, r.right - 6, r.bottom },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    // 每日循环（长期任务）设置行
    {
        const RECT& rr = g_sUI.repeatRow;
        const bool hot = (g_sUI.hover == IDS_REPEAT_TOGGLE);
        FillShutdownRound(dc, rr, 14, hot ? RGB(248, 251, 255) : RGB(255, 255, 255));
        StrokeShutdownRound(dc, rr, 14,
                            g_sRepeat ? RGB(59, 130, 246) : (hot ? RGB(190, 208, 240) : RGB(226, 234, 245)),
                            g_sRepeat ? 2 : 1);
        RECT ic = { rr.left + 14, rr.top + 6, rr.left + 46, rr.top + 38 };
        FillShutdownRound(dc, ic, 9, RGB(235, 242, 255));
        DrawShutdownLabel(dc, L"循", g_sfSection, RGB(37, 99, 235), ic, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        DrawShutdownLabel(dc, L"每日循环（长期任务）", g_sfSection, RGB(30, 41, 59),
                          RECT{ rr.left + 56, rr.top + 3, g_sUI.repeatToggle.left - 10, rr.top + 23 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        DrawShutdownLabel(dc, g_sAction == 1 ? L"开启后每天按「指定时刻」自动重启，写入 Windows 计划任务"
                                             : L"开启后每天按「指定时刻」自动关机，写入 Windows 计划任务",
                          g_sfSmall, RGB(138, 150, 168),
                          RECT{ rr.left + 56, rr.top + 21, g_sUI.repeatToggle.left - 10, rr.bottom - 2 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        const RECT& tg = g_sUI.repeatToggle;
        const int tgH = (int)(tg.bottom - tg.top);
        FillShutdownRound(dc, tg, tgH / 2, g_sRepeat ? RGB(40, 168, 98) : RGB(203, 210, 220));
        const int kn = tgH - 6;
        const int kx = g_sRepeat ? (int)tg.right - 3 - kn : (int)tg.left + 3;
        RECT knob = { kx, tg.top + 3, kx + kn, tg.top + 3 + kn };
        FillShutdownRound(dc, knob, kn / 2, RGB(255, 255, 255));
    }

    // 两行操作卡片
    const HWND focus = GetFocus();
    auto drawActionCard = [&](const RECT& card, const RECT& field, bool focused, const wchar_t* glyph,
                              const wchar_t* title, const wchar_t* sub, const wchar_t* hint, const RECT& btn,
                              bool btnHot, bool btnDown, const wchar_t* btnText) {
        FillShutdownRound(dc, card, 14, RGB(255, 255, 255));
        StrokeShutdownRound(dc, card, 14, RGB(226, 234, 245));

        // 左侧图标方块
        RECT ic = { card.left + 16, card.top + 16, card.left + 50, card.top + 50 };
        FillShutdownRound(dc, ic, 10, RGB(235, 242, 255));
        DrawShutdownLabel(dc, glyph, g_sfSection, RGB(37, 99, 235), ic,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        DrawShutdownLabel(dc, title, g_sfSection, RGB(30, 41, 59),
                          RECT{ card.left + 60, card.top + 9, field.left - 8, card.top + 30 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        DrawShutdownLabel(dc, sub, g_sfSmall, RGB(138, 150, 168),
                          RECT{ card.left + 60, card.top + 31, field.left - 8, card.top + 50 },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // 输入框底与边框
        FillShutdownRound(dc, field, 9, RGB(244, 248, 254));
        StrokeShutdownRound(dc, field, 9, focused ? RGB(59, 130, 246) : RGB(213, 224, 240), focused ? 2 : 1);

        // 输入框右侧说明
        DrawShutdownLabel(dc, hint, g_sfBody, RGB(100, 114, 135),
                          RECT{ field.right + 10, card.top, btn.left - 6, card.bottom },
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        // 主操作按钮
        const COLORREF bf = btnDown ? RGB(24, 72, 199) : (btnHot ? RGB(28, 87, 232) : RGB(37, 99, 235));
        FillShutdownRound(dc, btn, 10, bf);
        DrawShutdownLabel(dc, btnText, g_sfBtn, RGB(255, 255, 255), btn,
                          DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    const bool minHot = (g_sUI.hover == IDS_BTN_MIN);
    drawActionCard(g_sUI.cardMin, g_sUI.fieldMin, focus == g_sMinEdit, L"延",
                   L"自定义延时", L"1–10080 分钟", g_sAction == 1 ? L"分钟后重启" : L"分钟后关机", g_sUI.btnMin,
                   minHot, minHot && g_sUI.press == IDS_BTN_MIN, L"开始倒计时");
    const bool timeHot = (g_sUI.hover == IDS_BTN_TIME);
    drawActionCard(g_sUI.cardTime, g_sUI.fieldTime, focus == g_sTimeEdit, L"时",
                   L"指定时刻", g_sRepeat ? L"24 小时制 · 每日" : L"24 小时制", L"例如 23:30", g_sUI.btnTime,
                   timeHot, timeHot && g_sUI.press == IDS_BTN_TIME,
                   g_sRepeat ? (g_sAction == 1 ? L"每日定时重启" : L"每日定时关机")
                             : (g_sAction == 1 ? L"定时到点重启" : L"定时到点关机"));

    // 底部取消按钮 + 状态信息
    const bool cHot = (g_sUI.hover == IDS_BTN_CANCEL);
    const bool cDown = cHot && (g_sUI.press == IDS_BTN_CANCEL);
    const COLORREF cFill = active ? (cDown ? RGB(255, 223, 220) : (cHot ? RGB(255, 236, 234) : RGB(255, 244, 243)))
                                  : (cDown ? RGB(232, 239, 250) : (cHot ? RGB(244, 248, 254) : RGB(255, 255, 255)));
    const COLORREF cBorder = active ? RGB(246, 198, 193) : RGB(220, 228, 241);
    const COLORREF cText = active ? RGB(216, 74, 61) : RGB(92, 106, 126);
    FillShutdownRound(dc, g_sUI.btnCancel, 17, cFill);
    StrokeShutdownRound(dc, g_sUI.btnCancel, 17, cBorder);
    const wchar_t* cancelText = g_sDailyOn ? L"取消每日定时任务"
                                          : (g_sAction == 1 ? L"取消定时重启" : L"取消定时关机");
    DrawShutdownLabel(dc, cancelText, g_sfBtn, cText, g_sUI.btnCancel,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const bool hasMsg = !g_sStatusMsg.empty();
    std::wstring msgText = hasMsg ? g_sStatusMsg : std::wstring(L"到点后由 Windows 自动执行，可随时取消");
    COLORREF msgCol = RGB(152, 164, 181);
    if (hasMsg) msgCol = g_sStatusKind == 1 ? RGB(216, 74, 61)
                                            : (g_sStatusKind == 2 ? RGB(22, 132, 84) : RGB(90, 106, 128));
    const int msgMid = (g_sUI.msg.top + g_sUI.msg.bottom) / 2;
    {
        const int dx = g_sUI.msg.left + 4;
        HBRUSH db = CreateSolidBrush(hasMsg ? msgCol : RGB(180, 191, 207));
        HBRUSH od = (HBRUSH)SelectObject(dc, db);
        HPEN pen = CreatePen(PS_SOLID, 1, hasMsg ? msgCol : RGB(180, 191, 207));
        HPEN op = (HPEN)SelectObject(dc, pen);
        Ellipse(dc, dx - 3, msgMid - 3, dx + 4, msgMid + 4);
        SelectObject(dc, op);
        SelectObject(dc, od);
        DeleteObject(pen);
        DeleteObject(db);
    }
    RECT mr = g_sUI.msg;
    mr.left += 14;
    DrawShutdownLabel(dc, msgText, g_sfBody, msgCol, mr,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    BitBlt(dc0, 0, 0, W, H, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldBmp);
    DeleteObject(bmp);
    DeleteDC(dc);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK ShutdownProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    {
        LRESULT capOut = 0;
        if (CaptionShortcutProc(hwnd, msg, wp, lp, 5, capOut)) return capOut;
    }
    switch (msg) {
    case WM_CREATE: {
        g_sHwnd = hwnd;
        EnsureShutdownFonts();
        g_sStatusMsg.clear();
        g_sStatusKind = 0;
        g_sQuickSel = -1;
        g_sUI = ShutdownUIState{};

        g_sMinEdit = CreateWindowExW(0, L"EDIT", L"30", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER | ES_CENTER,
                                     0, 0, 0, 0, hwnd, (HMENU)IDS_MIN_EDIT, nullptr, nullptr);
        g_sTimeEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_CENTER,
                                      0, 0, 0, 0, hwnd, (HMENU)IDS_TIME_EDIT, nullptr, nullptr);
        SendMessageW(g_sTimeEdit, EM_SETCUEBANNER, TRUE, (LPARAM)L"23:30");
        SetFont(g_sMinEdit, g_sfEdit);
        SetFont(g_sTimeEdit, g_sfEdit);

        LoadShutdownState();
        if (g_sAt > 0 && g_sAt <= NowUnix()) {
            g_sAt = 0;
            SaveShutdownAt(0);
        }
        ShutdownLayout(hwnd);
        SetTimer(hwnd, 1, 500, nullptr);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            ShutdownLayout(hwnd);
            LayoutToolShortcutButton(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 580;
        mmi->ptMinTrackSize.y = 484;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        ShutdownPaint(hwnd);
        return 0;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        SetBkColor(dc, RGB(244, 248, 254));
        SetTextColor(dc, RGB(28, 36, 50));
        return (LRESULT)(g_sEditBrush ? g_sEditBrush : (HBRUSH)GetStockObject(WHITE_BRUSH));
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(24, 28, 36));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_TIMER:
        if (wp == 1) ShutdownRefresh();
        return 0;
    case WM_MOUSEMOVE: {
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        if (!g_sUI.tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            g_sUI.tracking = true;
        }
        const int hit = ShutdownHitTest(x, y);
        if (hit != g_sUI.hover) {
            g_sUI.hover = hit;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_sUI.tracking = false;
        if (g_sUI.hover) {
            g_sUI.hover = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_sUI.hover) {
            SetCursor(LoadCursorW(nullptr, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        const int hit = ShutdownHitTest((short)LOWORD(lp), (short)HIWORD(lp));
        if (hit) {
            g_sUI.press = hit;
            g_sUI.hover = hit;
            SetCapture(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        const int hit = ShutdownHitTest((short)LOWORD(lp), (short)HIWORD(lp));
        const int press = g_sUI.press;
        if (press) {
            g_sUI.press = 0;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            if (hit == press) ShutdownInvoke(press);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_sUI.press) {
            g_sUI.press = 0;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if ((id == IDS_MIN_EDIT || id == IDS_TIME_EDIT) && (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        if (code == BN_CLICKED) {
            if (id >= IDS_QUICK_BASE && id < IDS_QUICK_BASE + 4) ShutdownInvoke(id);
            else if (id == IDS_BTN_MIN || id == IDS_BTN_TIME || id == IDS_BTN_CANCEL) ShutdownInvoke(id);
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        g_sUI.tracking = false;
        g_sUI.hover = 0;
        g_sUI.press = 0;
        g_sMinEdit = nullptr;
        g_sTimeEdit = nullptr;
        if (g_sHwnd == hwnd) g_sHwnd = nullptr;
        if (g_standaloneTool) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool EnsureWindowClass(const wchar_t* cls, WNDPROC proc, int bg) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    if (GetClassInfoExW(GetModuleHandleW(nullptr), cls, &wc)) return true;
    int iconId = 1;
    if (!wcscmp(cls, kUClass)) iconId = 6;        // tool_uninstall.ico
    else if (!wcscmp(cls, kDClass)) iconId = 7;   // tool_driver.ico
    else if (!wcscmp(cls, kSClass)) iconId = 8;   // tool_shutdown.ico
    HINSTANCE hi = GetModuleHandleW(nullptr);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = hi;
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(iconId), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(iconId), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!wc.hIcon) wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    if (!wc.hIconSm) wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(INT_PTR)(bg + 1);
    wc.lpszClassName = cls;
    return RegisterClassExW(&wc) != 0;
}

// ---- 内嵌模式（电脑工具页把工具窗口嵌进面板内容区，不显示标题栏/任务栏按钮）
HWND g_embShown = nullptr;
HWND g_embRgnHwnd = nullptr;
int  g_embRgnW = 0, g_embRgnH = 0;

void RestoreFromEmbedded(HWND hw) {
    if (!hw || !IsWindow(hw)) return;
    const LONG_PTR st = GetWindowLongPtrW(hw, GWL_STYLE);
    if (!(st & WS_POPUP)) return;
    SetWindowLongPtrW(hw, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
    const LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
    SetWindowLongPtrW(hw, GWL_EXSTYLE, (ex & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW);
    SetWindowLongPtrW(hw, GWLP_HWNDPARENT, 0);
    SetWindowRgn(hw, nullptr, TRUE);
    if (g_embShown == hw) g_embShown = nullptr;
    if (g_embRgnHwnd == hw) g_embRgnHwnd = nullptr;
    SetWindowPos(hw, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

void EmbedWindow(HWND hw, HWND owner, const RECT& r) {
    const int w = std::max(240, (int)(r.right - r.left));
    const int h = std::max(160, (int)(r.bottom - r.top));
    const LONG_PTR st = GetWindowLongPtrW(hw, GWL_STYLE);
    if (!(st & WS_POPUP)) {
        SetWindowLongPtrW(hw, GWL_STYLE, (st & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        const LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
        SetWindowLongPtrW(hw, GWL_EXSTYLE, (ex & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW);
        SetWindowLongPtrW(hw, GWLP_HWNDPARENT, (LONG_PTR)owner);
        SetWindowPos(hw, HWND_TOP, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    } else {
        RECT wr = {};
        GetWindowRect(hw, &wr);
        if (wr.left != r.left || wr.top != r.top || wr.right != r.right || wr.bottom != r.bottom)
            SetWindowPos(hw, HWND_TOP, r.left, r.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        else if (!IsWindowVisible(hw))
            ShowWindow(hw, SW_SHOWNOACTIVATE);
    }
    if (g_embRgnHwnd != hw || g_embRgnW != w || g_embRgnH != h) {
        HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, 18, 18);
        SetWindowRgn(hw, rgn, TRUE);
        g_embRgnHwnd = hw;
        g_embRgnW = w;
        g_embRgnH = h;
    }
}

HWND OpenToolWindow(HWND owner, const wchar_t* cls, WNDPROC proc, const wchar_t* title, int w, int h, HWND& existing) {
    if (existing && IsWindow(existing)) {
        RestoreFromEmbedded(existing);
        CenterOnWorkArea(existing, w, h);
        SetWindowPos(existing, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        ShowWindow(existing, SW_SHOW);
        SetForegroundWindow(existing);
        return existing;
    }
    EnsureWindowClass(cls, proc, COLOR_WINDOW);
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW, cls, title,
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, w, h, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hw) CenterOnWorkArea(hw, w, h);
    return hw;
}

} // namespace

bool CreateToolDesktopShortcut(int tool) { return CreateToolDesktopShortcutImpl(tool); }

HWND AttachToolShortcutButton(HWND parent, int tool, bool anchorRight, int mx, bool anchorBottom, int my, int w, int h) {
    return AttachToolShortcutButtonImpl(parent, tool, anchorRight, mx, anchorBottom, my, w, h);
}

void LayoutToolShortcutButton(HWND parent) { LayoutPinBtnImpl(parent); }

bool CaptionShortcutProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, int tool, LRESULT& out) {
    return CaptionShortcutProcImpl(hwnd, msg, wp, lp, tool, out);
}

// 提权隐藏执行的辅助入口：把参数还原成命令行，用 CREATE_NO_WINDOW 运行目标控制台程序，
// 等待结束后把 "EXIT <code>" / "FAIL <err>" 写入结果文件。自身无控制台窗口，避免弹黑窗。
int RunElevatedHelper(const std::wstring& cmdLine) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmdLine.c_str(), &argc);
    if (!argv || argc < 3) { if (argv) LocalFree(argv); return 2; }
    if (HWND cw = GetConsoleWindow()) ShowWindow(cw, SW_HIDE);   // 调试控制台版也先隐藏
    const std::wstring exitFile = argv[1];
    const std::wstring exe = argv[2];
    std::wstring cl = WinQuoteArg(exe);
    for (int i = 3; i < argc; ++i) cl += L" " + std::wstring(argv[i]);
    LocalFree(argv);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::vector<wchar_t> buf(cl.begin(), cl.end());
    buf.push_back(0);
    std::wstring result;
    if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        const DWORD wr = WaitForSingleObject(pi.hProcess, 40 * 60 * 1000);
        DWORD code = 0xFFFFFFFE;
        if (wr == WAIT_OBJECT_0) GetExitCodeProcess(pi.hProcess, &code);
        else TerminateProcess(pi.hProcess, 0xFFFFFFFE);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
        wchar_t line[64] = {};
        swprintf_s(line, L"EXIT %lu", (unsigned long)code);
        result = line;
    } else {
        wchar_t line[64] = {};
        swprintf_s(line, L"FAIL %lu", (unsigned long)GetLastError());
        result = line;
    }
    FILE* f = _wfopen(exitFile.c_str(), L"wb");
    if (f) {
        fwrite(result.data(), 1, result.size() * sizeof(wchar_t), f);
        fclose(f);
    }
    return 0;
}

void OpenScreenRecorder(HWND owner, const std::wstring& saveDir) {
    std::wstring args = L"--recorder";
    if (!saveDir.empty()) args += L" --dir \"" + saveDir + L"\"";
    if (!LaunchSelf(args)) {
        MessageBoxW(owner, L"启动屏幕录像失败，请重新运行 3A动态桌面 后再试。",
                    L"3A屏幕录像", MB_OK | MB_ICONWARNING);
    }
}

void OpenUninstaller(HWND owner) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    OpenToolWindow(owner, kUClass, UninstallerProc, L"3A软件卸载", 990, 668, g_uHwnd);
}

void OpenDriverInstaller(HWND owner) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    OpenToolWindow(owner, kDClass, DriverProc, L"3A驱动安装", 980, 664, g_dHwnd);
}

void OpenShutdownScheduler(HWND owner) {
    OpenToolWindow(owner, kSClass, ShutdownProc, L"3A定时关机", 620, 540, g_sHwnd);
}

void HideEmbeddedTools() {
    for (HWND h : { g_uHwnd, g_dHwnd, g_sHwnd }) {
        if (h && IsWindow(h) && IsWindowVisible(h) && (GetWindowLongPtrW(h, GWL_STYLE) & WS_POPUP))
            ShowWindow(h, SW_HIDE);
    }
    vault::HideEmbedded();
    casting::HideEmbedded();
    g_embShown = nullptr;
}

void ShowEmbeddedTool(HWND owner, int tool, const RECT& screenRect) {
    if (tool < 0 || tool > 4) { HideEmbeddedTools(); return; }
    const int w = (int)(screenRect.right - screenRect.left);
    const int h = (int)(screenRect.bottom - screenRect.top);
    if (w < 120 || h < 100) { HideEmbeddedTools(); return; }
    if (tool == 4) {
        for (HWND hw : { g_uHwnd, g_dHwnd, g_sHwnd }) {
            if (hw && IsWindow(hw) && IsWindowVisible(hw) && (GetWindowLongPtrW(hw, GWL_STYLE) & WS_POPUP))
                ShowWindow(hw, SW_HIDE);
        }
        vault::HideEmbedded();
        casting::ShowEmbedded(owner, screenRect);
        g_embShown = nullptr;
        return;
    }
    casting::HideEmbedded();
    if (tool == 3) {
        for (HWND hw : { g_uHwnd, g_dHwnd, g_sHwnd }) {
            if (hw && IsWindow(hw) && IsWindowVisible(hw) && (GetWindowLongPtrW(hw, GWL_STYLE) & WS_POPUP))
                ShowWindow(hw, SW_HIDE);
        }
        vault::ShowEmbedded(owner, screenRect);
        g_embShown = nullptr;
        return;
    }
    vault::HideEmbedded();
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    auto makeEmb = [&](const wchar_t* cls, WNDPROC proc, const wchar_t* title) -> HWND {
        EnsureWindowClass(cls, proc, COLOR_WINDOW);
        return CreateWindowExW(WS_EX_TOOLWINDOW, cls, title, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                               screenRect.left, screenRect.top, w, h, owner, nullptr,
                               GetModuleHandleW(nullptr), nullptr);
    };
    HWND target = nullptr;
    if (tool == 0) {
        if (!g_uHwnd || !IsWindow(g_uHwnd)) g_uHwnd = makeEmb(kUClass, UninstallerProc, L"软件卸载");
        target = g_uHwnd;
    } else if (tool == 1) {
        if (!g_dHwnd || !IsWindow(g_dHwnd)) g_dHwnd = makeEmb(kDClass, DriverProc, L"3A驱动安装");
        target = g_dHwnd;
    } else {
        if (!g_sHwnd || !IsWindow(g_sHwnd)) g_sHwnd = makeEmb(kSClass, ShutdownProc, L"定时关机");
        target = g_sHwnd;
    }
    if (!target) return;
    for (HWND hw : { g_uHwnd, g_dHwnd, g_sHwnd }) {
        if (hw && hw != target && IsWindow(hw) && IsWindowVisible(hw) && (GetWindowLongPtrW(hw, GWL_STYLE) & WS_POPUP))
            ShowWindow(hw, SW_HIDE);
    }
    EmbedWindow(target, owner, screenRect);
    g_embShown = target;
}

bool LaunchToolProcess(const wchar_t* tool) {
    if (!tool || !*tool) return false;
    return LaunchSelf(std::wstring(L"--tool-") + tool);
}

std::wstring UCommandLineArgValue(const wchar_t* flag) {
    const wchar_t* cl = GetCommandLineW();
    if (!cl || !flag || !*flag) return L"";
    const size_t fl = wcslen(flag);
    const wchar_t* p = cl;
    while ((p = wcsstr(p, flag)) != nullptr) {
        if (p > cl && p[-1] != L' ' && p[-1] != L'\t') { p += fl; continue; }
        p += fl;
        while (*p == L' ' || *p == L'\t') ++p;
        if (*p == L'"') {
            ++p;
            const wchar_t* e = wcschr(p, L'"');
            if (!e) return p;
            return std::wstring(p, e - p);
        }
        const wchar_t* e = p;
        while (*e && *e != L' ' && *e != L'\t') ++e;
        return std::wstring(p, e - p);
    }
    return L"";
}

int RunStandaloneTool(const std::wstring& tool) {
    if (tool == L"vault") return vault::RunStandalone();
    if (tool == L"cast") return casting::RunStandalone();
    g_standaloneTool = true;
    EnsureUiFonts();
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    if (tool == L"uninstaller") {
        g_uForcePath = UCommandLineArgValue(L"--force-uninstall");
        g_uMonitorPath = UCommandLineArgValue(L"--monitor-install");
        OpenUninstaller(nullptr);
    }
    else if (tool == L"driver") OpenDriverInstaller(nullptr);
    else if (tool == L"shutdown") OpenShutdownScheduler(nullptr);
    else return 1;
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace components
