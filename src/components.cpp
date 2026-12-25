// components.cpp —— 内置小组件工具：屏幕录像 / 软件卸载 / 驱动安装
#include "components.h"
#include <commctrl.h>
#include <windowsx.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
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

void FillRoundSolid(HDC dc, const RECT& r, int rad, COLORREF fill) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, fill);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(br); DeleteObject(pen);
}

void StrokeRound(HDC dc, const RECT& r, int rad, COLORREF c, int width = 1) {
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

// ================================================================ 软件卸载
struct UApp {
    std::wstring name, publisher, version, date, sizeText, iconPath;
    std::wstring uninstall, quietUninstall, installLoc;
    std::wstring regSub;          // 相对 regRoot 的完整路径
    HKEY regRoot = nullptr;
    DWORD sizeKb = 0;
    int iconIdx = 0;
    int bits = 64;                // 32 / 64 位
};

const wchar_t* kUClass = L"WmUninstallerWnd";
HWND g_uHwnd = nullptr;
HWND g_uTitle = nullptr, g_uSub = nullptr, g_uSearch = nullptr, g_uList = nullptr;
HWND g_uStatus = nullptr, g_uBtnUninstall = nullptr, g_uBtnForce = nullptr;
HWND g_uBtnOpenLoc = nullptr, g_uBtnRefresh = nullptr;
HIMAGELIST g_uIml = nullptr;
std::vector<UApp> g_uApps;
std::wstring g_uQuery;
bool g_uPlaceholder = true;
int g_uSortCol = 0;
bool g_uSortAsc = true;
std::wstring g_uStatusText;
RECT g_uSearchBox = {}, g_uInfoRect = {};

enum {
    IDU_TITLE = 1001, IDU_SUB, IDU_SEARCH, IDU_LIST, IDU_STATUS,
    IDU_UNINSTALL, IDU_FORCE, IDU_OPENLOC, IDU_REFRESH
};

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

// 参考 HiBit：安装日期后面补上「N 天前」
std::wstring FormatInstDateDays(std::wstring d) {
    if (d.size() < 10 || d == L"—") return d;
    int y = 0, m = 0, day = 0;
    if (swscanf(d.c_str(), L"%d-%d-%d", &y, &m, &day) != 3) return d;
    if (y < 1990 || m < 1 || m > 12 || day < 1 || day > 31) return d;
    SYSTEMTIME st = {}, now = {};
    GetLocalTime(&now);
    st.wYear = (WORD)y; st.wMonth = (WORD)m; st.wDay = (WORD)day;
    FILETIME f1 = {}, f2 = {};
    if (!SystemTimeToFileTime(&st, &f1) || !SystemTimeToFileTime(&now, &f2)) return d;
    ULARGE_INTEGER u1 = {}, u2 = {};
    u1.LowPart = f1.dwLowDateTime; u1.HighPart = f1.dwHighDateTime;
    u2.LowPart = f2.dwLowDateTime; u2.HighPart = f2.dwHighDateTime;
    const long long days = (long long)(u2.QuadPart - u1.QuadPart) / 864000000000LL;
    if (days < 0 || days > 36500) return d;
    wchar_t suffix[48] = {};
    swprintf_s(suffix, L"（%lld 天前）", days);
    return d.substr(0, 10) + suffix;
}

void ScanUninstallKey(HKEY root, const wchar_t* base, REGSAM view) {
    HKEY hBase = nullptr;
    if (RegOpenKeyExW(root, base, 0, KEY_READ | view, &hBase) != ERROR_SUCCESS) return;
    for (DWORD idx = 0; ; ++idx) {
        wchar_t sub[512] = {};
        DWORD len = 512;
        const LSTATUS r = RegEnumKeyExW(hBase, idx, sub, &len, nullptr, nullptr, nullptr, nullptr);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        std::wstring full = std::wstring(base) + L"\\" + sub;
        HKEY h = nullptr;
        if (RegOpenKeyExW(root, full.c_str(), 0, KEY_READ | view, &h) != ERROR_SUCCESS) continue;
        UApp a;
        RegQueryStr(h, L"DisplayName", a.name);
        a.name = Trim(a.name);
        DWORD sysComp = 0;
        std::wstring parent, relType;
        RegQueryDword(h, L"SystemComponent", sysComp);
        RegQueryStr(h, L"ParentKeyName", parent);
        RegQueryStr(h, L"ReleaseType", relType);
        RegQueryStr(h, L"UninstallString", a.uninstall);
        RegQueryStr(h, L"QuietUninstallString", a.quietUninstall);
        if (!a.name.empty() && sysComp != 1 && parent.empty() &&
            relType.find(L"Update") == std::wstring::npos && relType.find(L"Hotfix") == std::wstring::npos) {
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
            a.uninstall = Trim(a.uninstall);
            a.quietUninstall = Trim(a.quietUninstall);
            a.regRoot = root;
            a.regSub = full;
            a.bits = (full.find(L"WOW6432Node") != std::wstring::npos) ? 32 : 64;
            bool dup = false;
            for (const auto& e : g_uApps) {
                if (lstrcmpiW(e.name.c_str(), a.name.c_str()) == 0 &&
                    lstrcmpiW(e.version.c_str(), a.version.c_str()) == 0) { dup = true; break; }
            }
            if (!dup) {
                a.sizeText = FormatSizeKb(a.sizeKb);
                g_uApps.push_back(a);
            }
        }
        RegCloseKey(h);
    }
    RegCloseKey(hBase);
}

int AddIconFromPath(HIMAGELIST iml, const std::wstring& rawPath, int fallbackIdx) {
    std::wstring p = Trim(rawPath);
    // DisplayIcon 可能是 "C:\App\app.exe",0 或 C:\App\app.ico
    size_t comma = p.find_last_of(L',');
    if (comma != std::wstring::npos) p = Trim(p.substr(0, comma));
    if (p.empty()) return fallbackIdx;
    wchar_t expanded[MAX_PATH * 2] = {};
    ExpandEnvironmentStringsW(p.c_str(), expanded, MAX_PATH * 2);
    p = expanded;
    if (!PathExists(p)) return fallbackIdx;
    HICON ic = nullptr;
    if (ExtractIconExW(p.c_str(), 0, nullptr, &ic, 1) > 0 && ic) {
        const int idx = ImageList_AddIcon(iml, ic);
        DestroyIcon(ic);
        return idx >= 0 ? idx : fallbackIdx;
    }
    SHFILEINFOW sfi = {};
    if (SHGetFileInfoW(p.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
        const int idx = ImageList_AddIcon(iml, sfi.hIcon);
        DestroyIcon(sfi.hIcon);
        return idx >= 0 ? idx : fallbackIdx;
    }
    return fallbackIdx;
}

void SetListSubItem(HWND lv, int row, int col, const std::wstring& text) {
    LVITEMW it = {};
    it.iSubItem = col;
    it.pszText = const_cast<wchar_t*>(text.c_str());
    ListView_SetItemText(lv, row, col, const_cast<wchar_t*>(text.c_str()));
    (void)it;
}

int UninstallerSelected() {
    if (!g_uList) return -1;
    const int row = ListView_GetNextItem(g_uList, -1, LVNI_SELECTED);
    if (row < 0) return -1;
    LVITEMW it = {};
    it.mask = LVIF_PARAM;
    it.iItem = row;
    if (!ListView_GetItem(g_uList, &it)) return -1;
    const int idx = (int)it.lParam;
    return (idx >= 0 && idx < (int)g_uApps.size()) ? idx : -1;
}

void UninstallerFillList() {
    if (!g_uList) return;
    ListView_DeleteAllItems(g_uList);
    const std::wstring q = LowerStr(g_uQuery);
    int shown = 0;
    for (size_t i = 0; i < g_uApps.size(); ++i) {
        const UApp& a = g_uApps[i];
        if (!q.empty() && !ContainsI(a.name, q) && !ContainsI(a.publisher, q)) continue;
        LVITEMW it = {};
        it.mask = LVIF_TEXT | LVIF_PARAM | LVIF_IMAGE;
        it.iItem = shown;
        it.pszText = const_cast<wchar_t*>(a.name.c_str());
        it.lParam = (LPARAM)i;
        it.iImage = a.iconIdx;
        const int row = ListView_InsertItem(g_uList, &it);
        if (row < 0) continue;
        SetListSubItem(g_uList, row, 1, FormatInstDateDays(a.date));
        SetListSubItem(g_uList, row, 2, a.sizeText);
        SetListSubItem(g_uList, row, 3, a.bits == 32 ? L"32 位" : L"64 位");
        SetListSubItem(g_uList, row, 4, a.version.empty() ? L"—" : a.version);
        SetListSubItem(g_uList, row, 5, a.publisher.empty() ? L"—" : a.publisher);
        ++shown;
    }
    // 列：0 软件名称 / 1 安装日期 / 2 大小 / 3 类型 / 4 版本 / 5 发布者
    if (g_uSortCol >= 0) ListView_SortItems(g_uList, [](LPARAM pa, LPARAM pb, LPARAM col) -> int {
        const UApp& A = g_uApps[(size_t)pa];
        const UApp& B = g_uApps[(size_t)pb];
        int r = 0;
        switch (col) {
        case 0: r = lstrcmpiW(A.name.c_str(), B.name.c_str()); break;
        case 1: r = lstrcmpiW(A.date.c_str(), B.date.c_str()); break;
        case 2: r = (A.sizeKb < B.sizeKb) ? -1 : (A.sizeKb > B.sizeKb ? 1 : 0); break;
        case 3: r = (A.bits < B.bits) ? -1 : (A.bits > B.bits ? 1 : 0); break;
        case 4: r = lstrcmpiW(A.version.c_str(), B.version.c_str()); break;
        default: r = lstrcmpiW(A.publisher.c_str(), B.publisher.c_str()); break;
        }
        return g_uSortAsc ? r : -r;
    }, g_uSortCol);
    unsigned long long totalKb = 0;
    for (const auto& a : g_uApps) totalKb += a.sizeKb;
    wchar_t sizeBuf[48] = {};
    if (totalKb >= 1024ULL * 1024ULL) swprintf_s(sizeBuf, L"%.2f GB", (double)totalKb / (1024.0 * 1024.0));
    else if (totalKb >= 1024ULL) swprintf_s(sizeBuf, L"%.1f MB", (double)totalKb / 1024.0);
    else swprintf_s(sizeBuf, L"%llu KB", totalKb);
    wchar_t sb[200] = {};
    if (q.empty()) swprintf_s(sb, L"总计：%d 个软件 · 大小：%ls", (int)g_uApps.size(), sizeBuf);
    else swprintf_s(sb, L"总计：%d 个软件 · 大小：%ls · 搜索显示 %d 个", (int)g_uApps.size(), sizeBuf, shown);
    g_uStatusText = sb;
    if (g_uStatus) SetWindowTextW(g_uStatus, sb);
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

void UninstallerScan() {
    g_uApps.clear();
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY);
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0);
    ScanUninstallKey(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0);

    HIMAGELIST iml = ImageList_Create(24, 24, ILC_COLOR32 | ILC_MASK, 32, 64);
    int defIdx = 0;
    if (iml) {
        HICON def = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        if (def) defIdx = ImageList_AddIcon(iml, def);
        for (auto& a : g_uApps) a.iconIdx = AddIconFromPath(iml, a.iconPath, defIdx);
    }
    if (g_uList && iml) {
        HIMAGELIST old = ListView_GetImageList(g_uList, LVSIL_SMALL);
        ListView_SetImageList(g_uList, iml, LVSIL_SMALL);
        if (old) ImageList_Destroy(old);
        g_uIml = iml;
    }
    UninstallerFillList();
    if (g_uHwnd) InvalidateRect(g_uHwnd, nullptr, FALSE);
}

bool RunUninstallCommand(HWND owner, std::wstring cmd) {
    cmd = Trim(cmd);
    if (cmd.empty()) return false;
    std::wstring exe, args;
    if (cmd[0] == L'"') {
        const size_t e = cmd.find(L'"', 1);
        if (e != std::wstring::npos) { exe = cmd.substr(1, e - 1); args = Trim(cmd.substr(e + 1)); }
        else { exe = cmd; }
    } else {
        const size_t sp = cmd.find(L' ');
        if (sp == std::wstring::npos) exe = cmd;
        else { exe = cmd.substr(0, sp); args = Trim(cmd.substr(sp + 1)); }
    }
    if (exe.empty()) return false;
    // msiexec /I{GUID} 是修复/修改入口，卸载应改为 /X{GUID}
    if (LowerStr(FileBaseName(exe)).find(L"msiexec") != std::wstring::npos) {
        std::wstring low = LowerStr(args);
        const size_t p = low.find(L"/i");
        if (p != std::wstring::npos) args.replace(p, 2, L"/X");
        else if (args.empty()) args = L"/X";
        exe = L"msiexec.exe";
    }
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.hwnd = owner;
    sei.lpVerb = L"runas";
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (ShellExecuteExW(&sei)) return true;
    if (GetLastError() == ERROR_CANCELLED) return false;
    HINSTANCE hr = ShellExecuteW(owner, L"open", exe.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL);
    return (INT_PTR)hr > 32;
}

void UninstallerDoUninstall(bool forceClean) {
    const int idx = UninstallerSelected();
    if (idx < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中要处理的软件。", L"软件卸载", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const UApp a = g_uApps[(size_t)idx];
    std::wstring msg;
    if (forceClean) {
        msg = L"强制卸载并清理登记：「" + a.name + L"」\n\n"
              L"1. 如果存在卸载程序，会先尝试启动它；\n"
              L"2. 随后删除该软件在控制面板中的注册表登记。\n"
              L"为避免误删数据，不会自动删除安装目录（可稍后用「打开安装位置」手动清理）。\n\n确定继续吗？";
    } else {
        msg = L"确定要卸载「" + a.name + L"」吗？\n\n将启动软件自带的卸载程序，请按提示完成卸载。";
    }
    if (MessageBoxW(g_uHwnd, msg.c_str(), forceClean ? L"强制卸载" : L"卸载软件",
                    MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) return;
    std::wstring cmd = a.uninstall.empty() ? a.quietUninstall : a.uninstall;
    if (!cmd.empty()) {
        if (!RunUninstallCommand(g_uHwnd, cmd)) {
            if (!forceClean) {
                MessageBoxW(g_uHwnd, L"未能启动卸载程序（可能取消了管理员授权）。", L"软件卸载", MB_OK | MB_ICONWARNING);
                return;
            }
        }
    } else if (!forceClean) {
        MessageBoxW(g_uHwnd, L"该软件没有登记卸载命令，无法自动启动卸载程序。\n可使用「强制卸载并清理登记」移除控制面板登记。",
                    L"软件卸载", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (forceClean && a.regRoot) {
        const LSTATUS r = RegDeleteTreeW(a.regRoot, a.regSub.c_str());
        UninstallerScan();
        if (r == ERROR_SUCCESS)
            MessageBoxW(g_uHwnd, L"已清理该软件的注册表登记。\n如安装程序仍在运行，请在其界面中完成卸载；安装目录可手动删除。",
                        L"软件卸载", MB_OK | MB_ICONINFORMATION);
        else
            MessageBoxW(g_uHwnd, L"卸载程序已启动，但注册表登记删除失败（可能权限不足或已被卸载程序移除）。",
                        L"软件卸载", MB_OK | MB_ICONINFORMATION);
    } else {
        if (g_uStatus) SetWindowTextW(g_uStatus, (L"已启动卸载程序：" + a.name + L"，完成后请点击「重新扫描」").c_str());
    }
}

void UninstallerOpenLocation() {
    const int idx = UninstallerSelected();
    if (idx < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中一个软件。", L"软件卸载", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const UApp& a = g_uApps[(size_t)idx];
    if (!a.installLoc.empty() && PathExists(a.installLoc)) {
        ShellExecuteW(g_uHwnd, L"open", a.installLoc.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    MessageBoxW(g_uHwnd, L"该软件没有登记安装目录（InstallLocation 为空或目录已不存在）。",
                L"软件卸载", MB_OK | MB_ICONINFORMATION);
}

void UninstallerLayout(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = std::max(600, (int)rc.right), H = std::max(420, (int)rc.bottom);
    const int listTop = 88;
    const int infoH = 92, barH = 46;
    const int listH = std::max(120, H - listTop - infoH - barH - 6);
    g_uInfoRect = { 0, listTop + listH, W, listTop + listH + infoH };

    const int rw = 100, sh = 34;
    const int sw = W < 820 ? 190 : 250;
    const int sy = 28;
    g_uSearchBox = { W - 16 - rw - 10 - sw, sy, W - 16 - rw - 10, sy + sh };
    MoveWindow(g_uSearch, g_uSearchBox.left + 12, g_uSearchBox.top + 6,
               sw - 24, sh - 12, TRUE);
    MoveWindow(g_uBtnRefresh, W - 16 - rw, sy, rw, sh, TRUE);
    MoveWindow(g_uList, 14, listTop, W - 28, listH, TRUE);

    const int by = H - 39;
    MoveWindow(g_uBtnUninstall, 14, by, 120, 32, TRUE);
    MoveWindow(g_uBtnForce, 142, by, 176, 32, TRUE);
    MoveWindow(g_uBtnOpenLoc, 326, by, 132, 32, TRUE);
    MoveWindow(g_uStatus, 470, by + 5, std::max(80, W - 484), 22, TRUE);

    // 列宽：0 软件名称 / 1 安装日期 / 2 大小 / 3 类型 / 4 版本 / 5 发布者
    const int inner = std::max(380, W - 28 - 24);
    const int wDate = W < 800 ? 150 : 170, wSize = 82, wType = 58, wVer = 96;
    const int wPub = W < 800 ? 120 : 160;
    const int wName = std::max(150, inner - wDate - wSize - wType - wVer - wPub);
    ListView_SetColumnWidth(g_uList, 0, wName);
    ListView_SetColumnWidth(g_uList, 1, wDate);
    ListView_SetColumnWidth(g_uList, 2, wSize);
    ListView_SetColumnWidth(g_uList, 3, wType);
    ListView_SetColumnWidth(g_uList, 4, wVer);
    ListView_SetColumnWidth(g_uList, 5, wPub);
}

void UninstallerPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    MemPaint mp;
    mp.Begin(hwnd, ps);
    HDC dc = mp.dc;
    const int W = mp.w, H = mp.h;
    SetBkMode(dc, TRANSPARENT);

    // 页面底色
    RECT full = { 0, 0, W, H };
    FillRectGradient(dc, full, RGB(250, 252, 255), RGB(240, 246, 253));

    // 顶部青蓝渐变头图（参考 HiBit Uninstaller）
    RECT header = { 0, 0, W, 78 };
    FillRectGradient(dc, header, RGB(24, 146, 224), RGB(54, 197, 240), true);
    HBRUSH hb = CreateSolidBrush(RGB(232, 246, 255));
    HGDIOBJ ob = SelectObject(dc, hb);
    HPEN hp = CreatePen(PS_SOLID, 1, RGB(232, 246, 255));
    HGDIOBJ op = SelectObject(dc, hp);
    RoundRect(dc, 16, 17, 60, 61, 20, 20);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(hb); DeleteObject(hp);
    HFONT oldF = (HFONT)SelectObject(dc, g_uiTitle ? g_uiTitle : g_uiFont);
    SetTextColor(dc, RGB(24, 128, 208));
    RECT ir = { 16, 17, 60, 61 };
    DrawTextW(dc, L"卸", -1, &ir, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    SelectObject(dc, g_uiBig ? g_uiBig : g_uiTitle);
    SetTextColor(dc, RGB(255, 255, 255));
    RECT tr = { 72, 10, W - 340, 48 };
    DrawTextW(dc, L"3A 软件卸载", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
    SetTextColor(dc, RGB(224, 246, 255));
    wchar_t sub[200] = {};
    swprintf_s(sub, L"扫描已安装软件 · 搜索 / 排序 · 一键卸载与清理登记   共 %d 个软件", (int)g_uApps.size());
    RECT sr = { 73, 44, W - 340, 68 };
    DrawTextW(dc, sub, -1, &sr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, oldF);

    // 搜索框白色圆角底（占位提示由 EDIT 控件自身维持）
    FillRoundSolid(dc, g_uSearchBox, 10, RGB(255, 255, 255));

    // 列表区域白底
    RECT listFrame = { 12, 84, W - 12, g_uInfoRect.top + 4 };
    if (listFrame.bottom > listFrame.top) {
        FillRoundSolid(dc, listFrame, 1, RGB(255, 255, 255));
    }

    // 底部选中项信息面板（安装位置 / 注册表项 / 版本发布者）
    const int iy = g_uInfoRect.top;
    RECT info = { 12, iy, W - 12, mp.h - 46 };
    FillRoundSolid(dc, info, 2, RGB(255, 255, 255));
    HPEN linePen = CreatePen(PS_SOLID, 1, RGB(224, 232, 243));
    HPEN olp = (HPEN)SelectObject(dc, linePen);
    MoveToEx(dc, info.left, info.top + 1, nullptr);
    LineTo(dc, info.right, info.top + 1);
    SelectObject(dc, olp);
    DeleteObject(linePen);

    RECT icTile = { info.left + 14, info.top + 14, info.left + 50, info.top + 50 };
    FillRoundSolid(dc, icTile, 9, RGB(229, 243, 255));
    HFONT lf = (HFONT)SelectObject(dc, g_uiTitle ? g_uiTitle : g_uiFont);
    SetTextColor(dc, RGB(28, 130, 208));
    DrawTextW(dc, L"软", -1, &icTile, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const int idx = UninstallerSelected();
    const int tx = info.left + 62;
    const int tw = info.right - tx - 14;
    if (idx >= 0) {
        const UApp& a = g_uApps[(size_t)idx];
        SelectObject(dc, g_uiBold ? g_uiBold : g_uiFont);
        SetTextColor(dc, RGB(24, 34, 52));
        RECT r1 = { tx, info.top + 8, tx + tw, info.top + 28 };
        std::wstring title = a.name + L"  ·  " + (a.version.empty() ? L"—" : a.version) +
                             L"  ·  " + (a.publisher.empty() ? L"未知发布者" : a.publisher);
        DrawTextW(dc, title.c_str(), -1, &r1, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
        SetTextColor(dc, RGB(86, 102, 126));
        RECT r2 = { tx, info.top + 30, tx + tw, info.top + 48 };
        std::wstring loc = a.installLoc.empty() ? L"未登记" : a.installLoc;
        DrawTextW(dc, (L"安装位置：" + loc).c_str(), -1, &r2, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        RECT r3 = { tx, info.top + 50, tx + tw, info.top + 68 };
        std::wstring root = a.regRoot == HKEY_LOCAL_MACHINE ? L"HKEY_LOCAL_MACHINE\\" : L"HKEY_CURRENT_USER\\";
        DrawTextW(dc, (L"注册表项：" + root + a.regSub).c_str(), -1, &r3, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS);
        RECT r4 = { tx, info.top + 70, tx + tw, info.top + 88 };
        std::wstring line4 = L"类型：" + std::wstring(a.bits == 32 ? L"32 位" : L"64 位") +
                             L"   ·   大小：" + a.sizeText + L"   ·   安装日期：" + FormatInstDateDays(a.date);
        DrawTextW(dc, line4.c_str(), -1, &r4, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        SetTextColor(dc, RGB(255, 255, 255));
        DrawTextW(dc, L"", -1, &icTile, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, g_uiBold ? g_uiBold : g_uiFont);
        SetTextColor(dc, RGB(128, 142, 162));
        RECT r1 = { tx, info.top + 20, tx + tw, info.top + 44 };
        DrawTextW(dc, L"选择一项软件查看详细信息", -1, &r1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
        SetTextColor(dc, RGB(152, 164, 181));
        RECT r2 = { tx, info.top + 46, tx + tw, info.top + 66 };
        DrawTextW(dc, L"这里会显示安装位置、注册表项、版本、大小与安装日期；双击列表项可打开安装目录", -1, &r2,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }
    // 底部状态（自绘，避免 STATIC 在双缓冲窗口里不刷新）
    SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
    SetTextColor(dc, RGB(104, 118, 138));
    RECT statRc = { 466, H - 39, W - 18, H - 7 };
    DrawTextW(dc, g_uStatusText.c_str(), -1, &statRc, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, lf);
    mp.End();
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK UninstallerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_uHwnd = hwnd;
        EnsureUiFonts();
        g_uPlaceholder = true;
        g_uQuery.clear();
        g_uSearch = CreateWindowExW(0, L"EDIT", L"搜索软件名称 / 发布者", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd, (HMENU)IDU_SEARCH, nullptr, nullptr);
        g_uBtnRefresh = CreateWindowW(L"BUTTON", L"重新扫描", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)IDU_REFRESH, nullptr, nullptr);
        g_uList = CreateWindowExW(0, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                  0, 0, 0, 0, hwnd, (HMENU)IDU_LIST, nullptr, nullptr);
        ListView_SetExtendedListViewStyle(g_uList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        struct Col { const wchar_t* t; int w; };
        static const Col kCols[] = { { L"程序名称", 250 }, { L"安装日期", 170 }, { L"大小", 82 }, { L"类型", 58 }, { L"版本", 96 }, { L"发布者", 160 } };
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c = {};
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            c.fmt = LVCFMT_LEFT;
            c.cx = kCols[i].w;
            c.pszText = const_cast<wchar_t*>(kCols[i].t);
            ListView_InsertColumn(g_uList, i, &c);
        }
        g_uBtnUninstall = CreateWindowW(L"BUTTON", L"卸载所选", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)IDU_UNINSTALL, nullptr, nullptr);
        g_uBtnForce = CreateWindowW(L"BUTTON", L"强制卸载并清理登记", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)IDU_FORCE, nullptr, nullptr);
        g_uBtnOpenLoc = CreateWindowW(L"BUTTON", L"打开安装位置", WS_CHILD | WS_VISIBLE | BS_OWNERDRAW, 0, 0, 0, 0, hwnd, (HMENU)IDU_OPENLOC, nullptr, nullptr);
        g_uStatus = CreateWindowW(L"STATIC", L"", WS_CHILD | SS_RIGHT | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, (HMENU)IDU_STATUS, nullptr, nullptr);
        SetFont(g_uSearch, g_uiFont);
        SetFont(g_uList, g_uiFont);
        SetFont(g_uStatus, g_uiSmall);
        for (HWND b : { g_uBtnUninstall, g_uBtnForce, g_uBtnOpenLoc, g_uBtnRefresh }) SetFont(b, g_uiBold);
        UninstallerLayout(hwnd);
        UninstallerScan();
        PostMessageW(hwnd, WM_APP + 20, 0, 0);
        return 0;
    }
    case WM_APP + 20:
        if (g_uList) SetFocus(g_uList);
        InvalidateRect(hwnd, &g_uSearchBox, FALSE);
        return 0;
    case WM_ACTIVATE:
        if (LOWORD(wp) != WA_INACTIVE && g_uList) {
            HWND f = GetFocus();
            if (!f || f == g_uSearch) SetFocus(g_uList);
            InvalidateRect(hwnd, &g_uSearchBox, FALSE);
        }
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            UninstallerLayout(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 480;
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        UninstallerPaint(hwnd);
        return 0;
    case WM_DRAWITEM: {
        auto* di = (DRAWITEMSTRUCT*)lp;
        if (!di) return FALSE;
        if (di->CtlID == IDU_UNINSTALL) return DrawModernButton(di, 1);
        if (di->CtlID == IDU_FORCE) return DrawModernButton(di, 2);
        if (di->CtlID == IDU_OPENLOC) return DrawModernButton(di, 0);
        if (di->CtlID == IDU_REFRESH) return DrawModernButton(di, 3);
        return FALSE;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, OPAQUE);
        SetBkColor(dc, RGB(255, 255, 255));
        SetTextColor(dc, g_uPlaceholder ? RGB(158, 168, 182) : RGB(28, 36, 50));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(90, 102, 120));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDU_REFRESH && HIWORD(wp) == BN_CLICKED) {
            UninstallerScan();
        } else if (id == IDU_UNINSTALL && HIWORD(wp) == BN_CLICKED) {
            UninstallerDoUninstall(false);
        } else if (id == IDU_FORCE && HIWORD(wp) == BN_CLICKED) {
            UninstallerDoUninstall(true);
        } else if (id == IDU_OPENLOC && HIWORD(wp) == BN_CLICKED) {
            UninstallerOpenLocation();
        } else if (id == IDU_SEARCH && HIWORD(wp) == EN_SETFOCUS) {
            if (g_uPlaceholder) {
                g_uPlaceholder = false;
                SetWindowTextW(g_uSearch, L"");
                InvalidateRect(g_uSearch, nullptr, TRUE);
            }
        } else if (id == IDU_SEARCH && HIWORD(wp) == EN_KILLFOCUS) {
            wchar_t buf[64] = {};
            GetWindowTextW(g_uSearch, buf, 64);
            if (!buf[0]) {
                g_uPlaceholder = true;
                SetWindowTextW(g_uSearch, L"搜索软件名称 / 发布者");
                InvalidateRect(g_uSearch, nullptr, TRUE);
            }
        } else if (id == IDU_SEARCH && HIWORD(wp) == EN_CHANGE) {
            if (!g_uPlaceholder) {
                wchar_t buf[256] = {};
                GetWindowTextW(g_uSearch, buf, 256);
                g_uQuery = buf;
                UninstallerFillList();
            }
        }
        return 0;
    }
    case WM_NOTIFY: {
        auto* nm = (NMHDR*)lp;
        if (nm->hwndFrom == g_uList) {
            if (nm->code == NM_CUSTOMDRAW) {
                auto* cd = (NMLVCUSTOMDRAW*)lp;
                if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                    const bool sel = ListView_GetNextItem(g_uList, -1, LVNI_SELECTED) == (int)cd->nmcd.dwItemSpec;
                    const bool alt = ((int)cd->nmcd.dwItemSpec & 1) != 0;
                    cd->clrTextBk = sel ? RGB(221, 238, 255) : (alt ? RGB(246, 250, 255) : RGB(255, 255, 255));
                    cd->clrText = RGB(28, 36, 50);
                    return CDRF_NOTIFYSUBITEMDRAW | CDRF_NEWFONT;
                }
                if ((cd->nmcd.dwDrawStage & CDDS_SUBITEM) && (cd->nmcd.dwDrawStage & CDDS_ITEMPREPAINT)) {
                    const bool sel = ListView_GetNextItem(g_uList, -1, LVNI_SELECTED) == (int)cd->nmcd.dwItemSpec;
                    const bool alt = ((int)cd->nmcd.dwItemSpec & 1) != 0;
                    cd->clrTextBk = sel ? RGB(221, 238, 255) : (alt ? RGB(246, 250, 255) : RGB(255, 255, 255));
                    if (cd->iSubItem == 3 || cd->iSubItem == 2) cd->clrText = RGB(76, 92, 118);
                    else if (cd->iSubItem == 5) cd->clrText = RGB(76, 92, 118);
                    else cd->clrText = RGB(28, 36, 50);
                    return CDRF_NEWFONT;
                }
            } else if (nm->code == LVN_COLUMNCLICK) {
                auto* nv = (NMLISTVIEW*)lp;
                if (nv->iSubItem == g_uSortCol) g_uSortAsc = !g_uSortAsc;
                else { g_uSortCol = nv->iSubItem; g_uSortAsc = true; }
                UninstallerFillList();
            } else if (nm->code == NM_DBLCLK) {
                UninstallerOpenLocation();
            } else if (nm->code == LVN_KEYDOWN) {
                auto* kd = (NMLVKEYDOWN*)lp;
                if (kd->wVKey == VK_DELETE) UninstallerDoUninstall(false);
            } else if (nm->code == LVN_ITEMCHANGED) {
                InvalidateRect(hwnd, &g_uInfoRect, FALSE);
            }
        }
        return 0;
    }
    case WM_DESTROY:
        if (g_uIml) { ImageList_Destroy(g_uIml); g_uIml = nullptr; }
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
        StrokeRound(dc, r, 3, kDGreen);
        HPEN wp = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
        HPEN owp = (HPEN)SelectObject(dc, wp);
        MoveToEx(dc, x + 4, y + 9, nullptr);
        LineTo(dc, x + 8, y + 13);
        LineTo(dc, x + 14, y + 5);
        SelectObject(dc, owp);
        DeleteObject(wp);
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
void DGlyph(HDC dc, int kind, int cx, int cy, COLORREF circle) {
    const int R = 19;
    DCircle(dc, cx, cy, R, circle);
    HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
    HPEN open = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    SetBkMode(dc, TRANSPARENT);
    switch (kind) {
    case 0:   // 主板
        RoundRect(dc, cx - 8, cy - 8, cx + 8, cy + 8, 4, 4);
        RoundRect(dc, cx - 3, cy - 3, cx + 3, cy + 3, 2, 2);
        MoveToEx(dc, cx - 8, cy - 4, nullptr); LineTo(dc, cx - 11, cy - 4);
        MoveToEx(dc, cx - 8, cy + 4, nullptr); LineTo(dc, cx - 11, cy + 4);
        MoveToEx(dc, cx + 8, cy - 4, nullptr); LineTo(dc, cx + 11, cy - 4);
        MoveToEx(dc, cx + 8, cy + 4, nullptr); LineTo(dc, cx + 11, cy + 4);
        break;
    case 1:   // 声卡：喇叭 + 声波
        RoundRect(dc, cx - 9, cy - 3, cx - 4, cy + 3, 2, 2);
        MoveToEx(dc, cx - 4, cy - 3, nullptr); LineTo(dc, cx + 1, cy - 8);
        LineTo(dc, cx + 1, cy + 8); LineTo(dc, cx - 4, cy + 3);
        Arc(dc, cx - 3, cy - 7, cx + 6, cy + 7, cx + 4, cy - 5, cx + 4, cy + 5);
        Arc(dc, cx - 1, cy - 11, cx + 11, cy + 11, cx + 7, cy - 6, cx + 7, cy + 6);
        break;
    case 2:   // 显卡：显示器
        RoundRect(dc, cx - 10, cy - 8, cx + 10, cy + 4, 3, 3);
        MoveToEx(dc, cx, cy + 4, nullptr); LineTo(dc, cx, cy + 8);
        MoveToEx(dc, cx - 5, cy + 8, nullptr); LineTo(dc, cx + 5, cy + 8);
        break;
    case 3:   // 网卡：地球
        Ellipse(dc, cx - 8, cy - 8, cx + 9, cy + 9);
        Ellipse(dc, cx - 4, cy - 8, cx + 5, cy + 9);
        MoveToEx(dc, cx - 8, cy, nullptr); LineTo(dc, cx + 9, cy);
        break;
    case 4:   // 蓝牙
        MoveToEx(dc, cx - 4, cy - 4, nullptr); LineTo(dc, cx + 5, cy + 4);
        LineTo(dc, cx, cy + 9); LineTo(dc, cx, cy - 9); LineTo(dc, cx + 5, cy - 4);
        LineTo(dc, cx - 4, cy + 4);
        break;
    case 5:   // 打印机
        RoundRect(dc, cx - 9, cy - 1, cx + 9, cy + 6, 2, 2);
        RoundRect(dc, cx - 5, cy - 8, cx + 5, cy - 1, 1, 1);
        RoundRect(dc, cx - 5, cy + 3, cx + 5, cy + 8, 1, 1);
        break;
    case 6:   // 摄像头
        RoundRect(dc, cx - 9, cy - 5, cx + 9, cy + 7, 3, 3);
        Ellipse(dc, cx - 4, cy - 3, cx + 4, cy + 5);
        MoveToEx(dc, cx - 4, cy - 5, nullptr); LineTo(dc, cx - 2, cy - 8);
        LineTo(dc, cx + 2, cy - 8); LineTo(dc, cx + 4, cy - 5);
        break;
    case 7:   // USB
        MoveToEx(dc, cx, cy + 9, nullptr); LineTo(dc, cx, cy - 9);
        MoveToEx(dc, cx - 4, cy - 5, nullptr); LineTo(dc, cx, cy - 9);
        LineTo(dc, cx + 4, cy - 5);
        break;
    case 8:   // 键盘
        RoundRect(dc, cx - 10, cy - 6, cx + 10, cy + 6, 2, 2);
        MoveToEx(dc, cx - 5, cy - 2, nullptr); LineTo(dc, cx + 5, cy - 2);
        MoveToEx(dc, cx - 5, cy + 2, nullptr); LineTo(dc, cx + 5, cy + 2);
        break;
    case 9:   // 磁盘
        RoundRect(dc, cx - 9, cy - 7, cx + 9, cy + 7, 3, 3);
        Ellipse(dc, cx - 3, cy - 3, cx + 3, cy + 3);
        MoveToEx(dc, cx + 5, cy + 4, nullptr); LineTo(dc, cx + 7, cy + 4);
        break;
    default:  // 芯片 / 其他
        RoundRect(dc, cx - 7, cy - 7, cx + 7, cy + 7, 3, 3);
        RoundRect(dc, cx - 3, cy - 3, cx + 3, cy + 3, 1, 1);
        MoveToEx(dc, cx - 11, cy - 3, nullptr); LineTo(dc, cx - 7, cy - 3);
        MoveToEx(dc, cx - 11, cy + 3, nullptr); LineTo(dc, cx - 7, cy + 3);
        MoveToEx(dc, cx + 7, cy - 3, nullptr); LineTo(dc, cx + 11, cy - 3);
        MoveToEx(dc, cx + 7, cy + 3, nullptr); LineTo(dc, cx + 11, cy + 3);
        break;
    }
    SelectObject(dc, ob);
    SelectObject(dc, open);
    DeleteObject(pen);
}

// 状态圆标：ok=true 绿色对勾；false 红色感叹号
void DStatusRound(HDC dc, int cx, int cy, int r, bool ok, bool neutral = false) {
    DCircle(dc, cx, cy, r, neutral ? RGB(168, 176, 188) : (ok ? RGB(34, 180, 110) : kDRed));
    HPEN pen = CreatePen(PS_SOLID, std::max(2, r / 7), RGB(255, 255, 255));
    HPEN open = (HPEN)SelectObject(dc, pen);
    if (neutral) {
        MoveToEx(dc, cx - r / 2, cy, nullptr); LineTo(dc, cx + r / 2, cy);
    } else if (ok) {
        MoveToEx(dc, cx - r * 44 / 100, cy + r * 2 / 100, nullptr);
        LineTo(dc, cx - r * 10 / 100, cy + r * 36 / 100);
        LineTo(dc, cx + r * 48 / 100, cy - r * 32 / 100);
    } else {
        MoveToEx(dc, cx, cy - r * 46 / 100, nullptr);
        LineTo(dc, cx, cy + r * 12 / 100);
        MoveToEx(dc, cx, cy + r * 40 / 100, nullptr);
        LineTo(dc, cx, cy + r * 50 / 100);
    }
    SelectObject(dc, open);
    DeleteObject(pen);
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
    if (g_dHwnd) SetTimer(g_dHwnd, 2, 450, nullptr);
}

bool DLaunchOpScript(const std::wstring& prefix, const std::wstring& scriptText) {
    const std::wstring script = TempFilePath(prefix.c_str());
    if (!WriteUtf8Bom(script, scriptText)) {
        DToast(L"无法写入临时脚本，操作已取消");
        return false;
    }
    const std::wstring ps = DPowerShellExe();
    const bool ok = LaunchElevated(g_dHwnd, ps, L"-NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File \"" + script + L"\"");
    if (!ok) DToast(L"未获得管理员权限，操作已取消");
    return ok;
}

bool DStartInstallTitles(const std::vector<std::wstring>& titles) {
    if (titles.empty()) { DToast(L"请先勾选要升级的驱动"); return false; }
    const std::wstring tfile = TempFilePath(L"wm_drv_titles.txt");
    std::wstring ttxt;
    for (const auto& t : titles) ttxt += t + L"\r\n";
    if (!WriteUtf8Bom(tfile, ttxt)) { DToast(L"无法写入安装清单"); return false; }
    const std::wstring log = DOpLogPath();
    DeleteFileW(log.c_str());
    std::wstring s;
    s += L"$ErrorActionPreference='Stop'\r\n";
    s += L"$log='" + PsEscape(log) + L"'\r\n";
    s += L"$titles = @(Get-Content -LiteralPath '" + PsEscape(tfile) + L"' -Encoding UTF8 | Where-Object { $_ -ne '' })\r\n";
    s += L"'START' | Out-File -FilePath $log -Encoding utf8\r\n";
    s += L"try {\r\n";
    s += L"  $ses = New-Object -ComObject Microsoft.Update.Session\r\n";
    s += L"  $se = $ses.CreateUpdateSearcher()\r\n";
    s += L"  try { $se.ServerSelection = 2 } catch {}\r\n";
    s += L"  $r = $se.Search(\"Type='Driver' AND IsInstalled=0\")\r\n";
    s += L"  $coll = New-Object -ComObject Microsoft.Update.UpdateColl\r\n";
    s += L"  foreach ($u in $r.Updates) { if ($titles -contains [string]$u.Title) { [void]$coll.Add($u) } }\r\n";
    s += L"  if ($coll.Count -eq 0) { 'ERROR 未找到可安装的驱动更新（可能已安装）' | Out-File -FilePath $log -Append -Encoding utf8 }\r\n";
    s += L"  else {\r\n";
    s += L"    $dl = $ses.CreateUpdateDownloader(); $dl.Updates = $coll; [void]$dl.Download()\r\n";
    s += L"    $inst = $ses.CreateUpdateInstaller(); $inst.Updates = $coll\r\n";
    s += L"    $ir = $inst.Install()\r\n";
    s += L"    ('DONE ' + [string]$ir.ResultCode + ' ' + [string]$ir.RebootRequired + ' ' + [string]$coll.Count) | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    s += L"  }\r\n";
    s += L"} catch { ('ERROR ' + (($_.Exception.Message) -replace '[\\r\\n]',' ')) | Out-File -FilePath $log -Append -Encoding utf8 }\r\n";
    s += L"'END' | Out-File -FilePath $log -Append -Encoding utf8\r\n";
    if (!DLaunchOpScript(L"wm_drv_install.ps1", s)) return false;
    g_dOp = OP_INSTALL;
    g_dOpLog = log;
    g_dOpDesc = L"正在安装所选驱动，请稍候…";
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
    if (LaunchElevated(g_dHwnd, L"cmd.exe", L"/c \"" + bat + L"\"")) {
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
    if (now - g_dOpStart > 15 * 60 * 1000) {
        g_dOp = OP_NONE;
        DToast(L"操作等待超时，请点击「重新检测」刷新状态");
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
        return;
    }
    if (g_dOp == OP_BACKUP) {
        if (GetFileAttributesW(g_dOpLog.c_str()) == INVALID_FILE_ATTRIBUTES) return;
        DeleteFileW(g_dOpLog.c_str());
        g_dOp = OP_NONE;
        DScanPkgs();
        DToast(L"驱动备份完成");
        if (g_dHwnd) InvalidateRect(g_dHwnd, nullptr, FALSE);
        return;
    }
    if (g_dOp == OP_INSTALL || g_dOp == OP_RESTORE || g_dOp == OP_UNINSTALL) {
        const std::wstring txt = WholeFile(g_dOpLog);
        if (txt.find(L"END") == std::wstring::npos) return;
        const auto lines = SplitStr(txt, L'\n');
        std::wstring result;
        for (auto ln : lines) {
            ln = Trim(ln);
            if (ln.rfind(L"DONE ", 0) == 0) result = ln;
            else if (ln.rfind(L"ERROR ", 0) == 0) result = ln;
        }
        const int op = g_dOp;
        g_dOp = OP_NONE;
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
void DDrawLogo(HDC dc, int x, int y, int s) {
    FillRoundSolid(dc, { x, y, x + s, y + s }, 8, kDBlue);
    HPEN pen = CreatePen(PS_SOLID, std::max(2, s / 12), RGB(255, 255, 255));
    HPEN op = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    const int cx = x + s / 2, cy = y + s / 2, r = s * 30 / 100;
    POINT pts[6];
    for (int i = 0; i < 6; ++i) {
        const double a = 3.14159265 * (60.0 * i - 90.0) / 180.0;
        pts[i] = { cx + (int)(r * cos(a)), cy + (int)(r * sin(a)) };
    }
    Polygon(dc, pts, 6);
    Ellipse(dc, cx - r / 3, cy - r / 3, cx + r / 3, cy + r / 3);
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen);
}

void DDrawNavIcon(HDC dc, int idx, int cx, int cy, COLORREF col) {
    HPEN pen = CreatePen(PS_SOLID, 2, col);
    HPEN op = (HPEN)SelectObject(dc, pen);
    HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
    switch (idx) {
    case 0:   // 全面诊断：波形
        MoveToEx(dc, cx - 9, cy + 2, nullptr); LineTo(dc, cx - 5, cy + 2);
        LineTo(dc, cx - 2, cy - 6); LineTo(dc, cx + 2, cy + 5); LineTo(dc, cx + 5, cy - 2);
        LineTo(dc, cx + 9, cy - 2);
        break;
    case 1:   // 驱动安装：齿轮
        Ellipse(dc, cx - 8, cy - 8, cx + 9, cy + 9);
        Ellipse(dc, cx - 3, cy - 3, cx + 4, cy + 4);
        break;
    case 2:   // 驱动管理：列表
        RoundRect(dc, cx - 8, cy - 8, cx + 9, cy + 9, 3, 3);
        MoveToEx(dc, cx - 4, cy - 3, nullptr); LineTo(dc, cx + 5, cy - 3);
        MoveToEx(dc, cx - 4, cy + 2, nullptr); LineTo(dc, cx + 5, cy + 2);
        break;
    case 3:   // 驱动搜索：放大镜
        Ellipse(dc, cx - 8, cy - 8, cx + 4, cy + 4);
        MoveToEx(dc, cx + 2, cy + 2, nullptr); LineTo(dc, cx + 8, cy + 8);
        break;
    default:  // 硬件信息：芯片
        RoundRect(dc, cx - 6, cy - 6, cx + 7, cy + 7, 2, 2);
        MoveToEx(dc, cx - 10, cy - 3, nullptr); LineTo(dc, cx - 6, cy - 3);
        MoveToEx(dc, cx - 10, cy + 3, nullptr); LineTo(dc, cx - 6, cy + 3);
        MoveToEx(dc, cx + 7, cy - 3, nullptr); LineTo(dc, cx + 11, cy - 3);
        MoveToEx(dc, cx + 7, cy + 3, nullptr); LineTo(dc, cx + 11, cy + 3);
        break;
    }
    SelectObject(dc, ob); SelectObject(dc, op);
    DeleteObject(pen);
}

void DDrawSidebar(HDC dc, int W, int H) {
    DFill(dc, 0, 0, kDNavW, H, kDSideBg);
    DFill(dc, kDNavW, 0, kDNavW + 1, H, RGB(236, 238, 242));
    DDrawLogo(dc, 18, 16, 34);
    DTxt(dc, 60, 12, 126, 24, L"3A 驱动大师", g_uiH1 ? g_uiH1 : g_uiBold, RGB(28, 34, 44));
    DTxt(dc, 61, 36, 126, 18, L"版本: 1.3.1", g_uiSmall, RGB(142, 148, 158));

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
        HPEN pen = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
        HPEN op = (HPEN)SelectObject(dc, pen);
        Ellipse(dc, cx - 12, cy - 12, cx + 4, cy + 4);
        MoveToEx(dc, cx + 3, cy + 3, nullptr); LineTo(dc, cx + 12, cy + 12);
        SelectObject(dc, op);
        DeleteObject(pen);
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
                const int ang = (int)((GetTickCount64() / 8) % 360);
                HPEN pen = CreatePen(PS_SOLID, 3, RGB(34, 180, 110));
                HPEN op = (HPEN)SelectObject(dc, pen);
                HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
                Arc(dc, icx - 10, cy - 10, icx + 11, cy + 11, icx - 10, cy - 10, icx + 10, cy - 10);
                Arc(dc, icx - 10, cy - 10, icx + 11, cy + 11, icx + 10, cy - 10, icx + 10, cy + 10);
                Arc(dc, icx - 10, cy - 10, icx + 11, cy + 11, icx + 10, cy + 10, icx - 10, cy + 10);
                Arc(dc, icx - 10, cy - 10, icx + 11, cy + 11, icx - 10, cy + 10, icx - 10, cy - 4);
                SelectObject(dc, ob); SelectObject(dc, op);
                DeleteObject(pen);
                (void)ang;
            } else {
                HPEN pen = CreatePen(PS_SOLID, 2, RGB(206, 211, 220));
                HPEN op = (HPEN)SelectObject(dc, pen);
                HBRUSH ob = (HBRUSH)SelectObject(dc, GetStockObject(NULL_BRUSH));
                Ellipse(dc, icx - 9, cy - 9, icx + 10, cy + 10);
                SelectObject(dc, ob); SelectObject(dc, op);
                DeleteObject(pen);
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
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(136, 152, 176));
        HPEN op = (HPEN)SelectObject(dc, pen);
        MoveToEx(dc, ax - 5, ay, nullptr); LineTo(dc, ax, ay + 5); LineTo(dc, ax + 5, ay);
        SelectObject(dc, op);
        DeleteObject(pen);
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
            DTxt(dc, x0 + 240, ry - 5, 360, 24, g_dOpDesc, g_uiSmall, kDBlueTxt);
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
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(96, 104, 118));
        HPEN op = (HPEN)SelectObject(dc, pen);
        MoveToEx(dc, cmbX + cmbW - 22, by + bh / 2 - 2, nullptr);
        LineTo(dc, cmbX + cmbW - 17, by + bh / 2 + 3);
        LineTo(dc, cmbX + cmbW - 12, by + bh / 2 - 2);
        SelectObject(dc, op);
        DeleteObject(pen);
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
    const int x = W - w - 20, y = H - h - 20;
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
        if (LaunchElevated(g_dHwnd, L"pnputil.exe", L"/scan-devices")) {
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
        SetTimer(hwnd, 2, 450, nullptr);
        return 0;
    }
    case WM_SIZE: {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        DPlaceSearchEdit(rc.right, rc.bottom);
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
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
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

void OpenScreenRecorder(HWND owner, const std::wstring& saveDir) {
    std::wstring args = L"--recorder";
    if (!saveDir.empty()) args += L" --dir \"" + saveDir + L"\"";
    if (!LaunchSelf(args)) {
        MessageBoxW(owner, L"启动屏幕录像失败，请重新运行 3A动态桌面 后再试。",
                    L"3A动态桌面 · 屏幕录像", MB_OK | MB_ICONWARNING);
    }
}

void OpenUninstaller(HWND owner) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    OpenToolWindow(owner, kUClass, UninstallerProc, L"3A动态桌面 · 软件卸载", 920, 620, g_uHwnd);
}

void OpenDriverInstaller(HWND owner) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    OpenToolWindow(owner, kDClass, DriverProc, L"3A 驱动大师 · 驱动安装", 980, 664, g_dHwnd);
}

void OpenShutdownScheduler(HWND owner) {
    OpenToolWindow(owner, kSClass, ShutdownProc, L"3A动态桌面 · 定时关机", 620, 540, g_sHwnd);
}

void HideEmbeddedTools() {
    for (HWND h : { g_uHwnd, g_dHwnd, g_sHwnd }) {
        if (h && IsWindow(h) && IsWindowVisible(h) && (GetWindowLongPtrW(h, GWL_STYLE) & WS_POPUP))
            ShowWindow(h, SW_HIDE);
    }
    g_embShown = nullptr;
}

void ShowEmbeddedTool(HWND owner, int tool, const RECT& screenRect) {
    if (tool < 0 || tool > 2) { HideEmbeddedTools(); return; }
    const int w = (int)(screenRect.right - screenRect.left);
    const int h = (int)(screenRect.bottom - screenRect.top);
    if (w < 120 || h < 100) { HideEmbeddedTools(); return; }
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
        if (!g_dHwnd || !IsWindow(g_dHwnd)) g_dHwnd = makeEmb(kDClass, DriverProc, L"3A 驱动大师");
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

int RunStandaloneTool(const std::wstring& tool) {
    g_standaloneTool = true;
    EnsureUiFonts();
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    if (tool == L"uninstaller") OpenUninstaller(nullptr);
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