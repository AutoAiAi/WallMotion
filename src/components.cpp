// components.cpp —— 内置小组件工具：屏幕录像 / 卸载插件 / 驱动安装
#include "components.h"
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <setupapi.h>
#include <cfgmgr32.h>
#include <algorithm>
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
HBRUSH g_whiteBrush = nullptr;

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
    g_whiteBrush = CreateSolidBrush(RGB(255, 255, 255));
}

void SetFont(HWND h, HFONT f) {
    if (h && f) SendMessageW(h, WM_SETFONT, (WPARAM)f, TRUE);
}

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

// ================================================================ 卸载插件
struct UApp {
    std::wstring name, publisher, version, date, sizeText, iconPath;
    std::wstring uninstall, quietUninstall, installLoc;
    std::wstring regSub;          // 相对 regRoot 的完整路径
    HKEY regRoot = nullptr;
    DWORD sizeKb = 0;
    int iconIdx = 0;
};

const wchar_t* kUClass = L"WmUninstallerWnd";
HWND g_uHwnd = nullptr;
HWND g_uTitle = nullptr, g_uSub = nullptr, g_uSearch = nullptr, g_uList = nullptr;
HWND g_uStatus = nullptr, g_uBtnUninstall = nullptr, g_uBtnForce = nullptr;
HWND g_uBtnOpenLoc = nullptr, g_uBtnRefresh = nullptr;
HIMAGELIST g_uIml = nullptr;
std::vector<UApp> g_uApps;
std::wstring g_uQuery;
int g_uSortCol = 0;
bool g_uSortAsc = true;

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
        SetListSubItem(g_uList, row, 1, a.publisher.empty() ? L"—" : a.publisher);
        SetListSubItem(g_uList, row, 2, a.version.empty() ? L"—" : a.version);
        SetListSubItem(g_uList, row, 3, a.sizeText);
        SetListSubItem(g_uList, row, 4, a.date);
        ++shown;
    }
    if (g_uSortCol >= 0) ListView_SortItems(g_uList, [](LPARAM pa, LPARAM pb, LPARAM col) -> int {
        const UApp& A = g_uApps[(size_t)pa];
        const UApp& B = g_uApps[(size_t)pb];
        int r = 0;
        switch (col) {
        case 0: r = lstrcmpiW(A.name.c_str(), B.name.c_str()); break;
        case 1: r = lstrcmpiW(A.publisher.c_str(), B.publisher.c_str()); break;
        case 2: r = lstrcmpiW(A.version.c_str(), B.version.c_str()); break;
        case 3: r = (A.sizeKb < B.sizeKb) ? -1 : (A.sizeKb > B.sizeKb ? 1 : 0); break;
        default: r = lstrcmpiW(A.date.c_str(), B.date.c_str()); break;
        }
        return g_uSortAsc ? r : -r;
    }, g_uSortCol);
    wchar_t sb[160] = {};
    swprintf_s(sb, L"共 %d 个已安装软件 · 当前显示 %d 个", (int)g_uApps.size(), shown);
    if (g_uStatus) SetWindowTextW(g_uStatus, sb);
}

void UninstallerScan() {
    g_uApps.clear();
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", KEY_WOW64_64KEY);
    ScanUninstallKey(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0);
    ScanUninstallKey(HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0);

    HIMAGELIST iml = ImageList_Create(20, 20, ILC_COLOR32 | ILC_MASK, 32, 64);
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
        MessageBoxW(g_uHwnd, L"请先在列表中选中要处理的软件。", L"卸载插件", MB_OK | MB_ICONINFORMATION);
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
                MessageBoxW(g_uHwnd, L"未能启动卸载程序（可能取消了管理员授权）。", L"卸载插件", MB_OK | MB_ICONWARNING);
                return;
            }
        }
    } else if (!forceClean) {
        MessageBoxW(g_uHwnd, L"该软件没有登记卸载命令，无法自动启动卸载程序。\n可使用「强制卸载并清理登记」移除控制面板登记。",
                    L"卸载插件", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (forceClean && a.regRoot) {
        const LSTATUS r = RegDeleteTreeW(a.regRoot, a.regSub.c_str());
        UninstallerScan();
        if (r == ERROR_SUCCESS)
            MessageBoxW(g_uHwnd, L"已清理该软件的注册表登记。\n如安装程序仍在运行，请在其界面中完成卸载；安装目录可手动删除。",
                        L"卸载插件", MB_OK | MB_ICONINFORMATION);
        else
            MessageBoxW(g_uHwnd, L"卸载程序已启动，但注册表登记删除失败（可能权限不足或已被卸载程序移除）。",
                        L"卸载插件", MB_OK | MB_ICONINFORMATION);
    } else {
        if (g_uStatus) SetWindowTextW(g_uStatus, (L"已启动卸载程序：" + a.name + L"，完成后请点击「重新扫描」").c_str());
    }
}

void UninstallerOpenLocation() {
    const int idx = UninstallerSelected();
    if (idx < 0) {
        MessageBoxW(g_uHwnd, L"请先在列表中选中一个软件。", L"卸载插件", MB_OK | MB_ICONINFORMATION);
        return;
    }
    const UApp& a = g_uApps[(size_t)idx];
    if (!a.installLoc.empty() && PathExists(a.installLoc)) {
        ShellExecuteW(g_uHwnd, L"open", a.installLoc.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        return;
    }
    MessageBoxW(g_uHwnd, L"该软件没有登记安装目录（InstallLocation 为空或目录已不存在）。",
                L"卸载插件", MB_OK | MB_ICONINFORMATION);
}

void UninstallerLayout(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    MoveWindow(g_uTitle, 16, 10, 420, 30, TRUE);
    MoveWindow(g_uSub, 17, 42, std::max(200, W - 32), 20, TRUE);
    MoveWindow(g_uSearch, 16, 68, std::min(360, std::max(160, W - 160)), 28, TRUE);
    MoveWindow(g_uBtnRefresh, W - 116, 68, 100, 28, TRUE);
    const int listTop = 104;
    const int listH = std::max(120, H - listTop - 50);
    MoveWindow(g_uList, 16, listTop, std::max(200, W - 32), listH, TRUE);
    const int by = H - 42;
    MoveWindow(g_uBtnUninstall, 16, by, 124, 32, TRUE);
    MoveWindow(g_uBtnForce, 148, by, 184, 32, TRUE);
    MoveWindow(g_uBtnOpenLoc, 340, by, 124, 32, TRUE);
    MoveWindow(g_uStatus, 476, by + 6, std::max(80, W - 492), 22, TRUE);
    // 列宽随窗口自适应
    const int inner = std::max(300, W - 32 - 24);
    const int wPub = 180, wVer = 100, wSize = 90, wDate = 104;
    ListView_SetColumnWidth(g_uList, 0, std::max(160, inner - wPub - wVer - wSize - wDate));
    ListView_SetColumnWidth(g_uList, 1, wPub);
    ListView_SetColumnWidth(g_uList, 2, wVer);
    ListView_SetColumnWidth(g_uList, 3, wSize);
    ListView_SetColumnWidth(g_uList, 4, wDate);
}

LRESULT CALLBACK UninstallerProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_uHwnd = hwnd;
        EnsureUiFonts();
        g_uTitle = CreateWindowW(L"STATIC", L"卸载插件", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDU_TITLE, nullptr, nullptr);
        g_uSub = CreateWindowW(L"STATIC", L"扫描已安装软件 · 搜索 / 排序 · 一键卸载 · 清理控制面板登记", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDU_SUB, nullptr, nullptr);
        g_uSearch = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL, 0, 0, 0, 0, hwnd, (HMENU)IDU_SEARCH, nullptr, nullptr);
        SendMessageW(g_uSearch, EM_SETCUEBANNER, TRUE, (LPARAM)L"搜索软件名称 / 发布者");
        g_uBtnRefresh = CreateWindowW(L"BUTTON", L"重新扫描", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDU_REFRESH, nullptr, nullptr);
        g_uList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                  0, 0, 0, 0, hwnd, (HMENU)IDU_LIST, nullptr, nullptr);
        ListView_SetExtendedListViewStyle(g_uList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        struct Col { const wchar_t* t; int w; };
        static const Col kCols[] = { { L"软件名称", 280 }, { L"发布者", 180 }, { L"版本", 100 }, { L"大小", 90 }, { L"安装日期", 104 } };
        for (int i = 0; i < 5; ++i) {
            LVCOLUMNW c = {};
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            c.fmt = LVCFMT_LEFT;
            c.cx = kCols[i].w;
            c.pszText = const_cast<wchar_t*>(kCols[i].t);
            ListView_InsertColumn(g_uList, i, &c);
        }
        g_uBtnUninstall = CreateWindowW(L"BUTTON", L"卸载所选", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDU_UNINSTALL, nullptr, nullptr);
        g_uBtnForce = CreateWindowW(L"BUTTON", L"强制卸载并清理登记", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDU_FORCE, nullptr, nullptr);
        g_uBtnOpenLoc = CreateWindowW(L"BUTTON", L"打开安装位置", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDU_OPENLOC, nullptr, nullptr);
        g_uStatus = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, (HMENU)IDU_STATUS, nullptr, nullptr);
        SetFont(g_uTitle, g_uiTitle);
        SetFont(g_uSub, g_uiSmall);
        SetFont(g_uSearch, g_uiFont);
        SetFont(g_uList, g_uiFont);
        SetFont(g_uStatus, g_uiSmall);
        for (HWND b : { g_uBtnUninstall, g_uBtnForce, g_uBtnOpenLoc, g_uBtnRefresh }) SetFont(b, g_uiFont);
        UninstallerLayout(hwnd);
        UninstallerScan();
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) UninstallerLayout(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 760;
        mmi->ptMinTrackSize.y = 480;
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, g_whiteBrush ? g_whiteBrush : (HBRUSH)GetStockObject(WHITE_BRUSH));
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        const int id = GetDlgCtrlID((HWND)lp);
        SetTextColor(dc, id == IDU_SUB ? RGB(108, 112, 122) : (id == IDU_STATUS ? RGB(90, 96, 108) : RGB(24, 28, 36)));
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
        } else if (id == IDU_SEARCH && HIWORD(wp) == EN_CHANGE) {
            wchar_t buf[256] = {};
            GetWindowTextW(g_uSearch, buf, 256);
            g_uQuery = buf;
            UninstallerFillList();
        }
        return 0;
    }
    case WM_NOTIFY: {
        auto* nm = (NMHDR*)lp;
        if (nm->hwndFrom == g_uList) {
            if (nm->code == LVN_COLUMNCLICK) {
                auto* nv = (NMLISTVIEW*)lp;
                if (nv->iSubItem == g_uSortCol) g_uSortAsc = !g_uSortAsc;
                else { g_uSortCol = nv->iSubItem; g_uSortAsc = true; }
                UninstallerFillList();
            } else if (nm->code == NM_DBLCLK) {
                UninstallerOpenLocation();
            } else if (nm->code == LVN_KEYDOWN) {
                auto* kd = (NMLVKEYDOWN*)lp;
                if (kd->wVKey == VK_DELETE) UninstallerDoUninstall(false);
            }
        }
        return 0;
    }
    case WM_DESTROY:
        if (g_uIml) { ImageList_Destroy(g_uIml); g_uIml = nullptr; }
        if (g_uHwnd == hwnd) g_uHwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ================================================================ 驱动安装
struct DDev {
    std::wstring name, cls, status, version, provider, date;
    ULONG problem = 0;
    int iconIdx = 0;
};

const wchar_t* kDClass = L"WmDriverInstallerWnd";
HWND g_dHwnd = nullptr;
HWND g_dTitle = nullptr, g_dSub = nullptr, g_dList = nullptr, g_dStatus = nullptr, g_dOnlyBad = nullptr;
HWND g_dBtnOnline = nullptr, g_dBtnLocal = nullptr, g_dBtnRescan = nullptr, g_dBtnDevMgr = nullptr, g_dBtnRefresh = nullptr;
std::vector<DDev> g_dDevs;
int g_dSortCol = 2;
bool g_dSortAsc = true;

enum {
    IDD_TITLE = 1101, IDD_SUB, IDD_LIST, IDD_STATUS, IDD_ONLYBAD,
    IDD_ONLINE, IDD_LOCAL, IDD_RESCAN, IDD_DEVMGR, IDD_REFRESH
};

std::wstring DevPropStr(HDEVINFO set, PSP_DEVINFO_DATA info, DWORD prop) {
    DWORD type = 0, size = 0;
    SetupDiGetDeviceRegistryPropertyW(set, info, prop, &type, nullptr, 0, &size);
    if (size == 0) return L"";
    std::vector<BYTE> buf(size + sizeof(wchar_t), 0);
    if (!SetupDiGetDeviceRegistryPropertyW(set, info, prop, &type, buf.data(), size, &size)) return L"";
    return (const wchar_t*)buf.data();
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

std::wstring ProblemText(ULONG problem) {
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

std::wstring FormatDrvDate(std::wstring raw) {
    raw = Trim(raw);
    int a = 0, b = 0, c = 0;
    if (swscanf(raw.c_str(), L"%d-%d-%d", &a, &b, &c) == 3) {
        int y = c, m = a, d = b;              // Windows 驱动日期通常是 M-D-YYYY
        if (c < 1990 && a >= 1990) { y = a; m = b; d = c; }   // 也兼容 YYYY-MM-DD
        if (y >= 1990 && m >= 1 && m <= 12 && d >= 1 && d <= 31) {
            wchar_t out[32] = {};
            swprintf_s(out, L"%04d-%02d-%02d", y, m, d);
            return out;
        }
    }
    return raw.empty() ? L"—" : raw;
}

void ScanDevices() {
    g_dDevs.clear();
    HDEVINFO set = SetupDiGetClassDevsW(nullptr, nullptr, nullptr, DIGCF_ALLCLASSES | DIGCF_PRESENT);
    if (set == INVALID_HANDLE_VALUE) return;
    SP_DEVINFO_DATA info = {};
    info.cbSize = sizeof(info);
    for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &info); ++i) {
        std::wstring name = Trim(DevPropStr(set, &info, SPDRP_FRIENDLYNAME));
        if (name.empty()) name = Trim(DevPropStr(set, &info, SPDRP_DEVICEDESC));
        if (name.empty()) continue;
        DDev d;
        d.name = name;
        d.cls = ClassCn(Trim(DevPropStr(set, &info, SPDRP_CLASS)));
        ULONG status = 0, problem = 0;
        if (CM_Get_DevNode_Status(&status, &problem, info.DevInst, 0) != CR_SUCCESS) problem = 0;
        d.problem = problem;
        d.status = ProblemText(problem);
        const std::wstring drvKey = Trim(DevPropStr(set, &info, SPDRP_DRIVER));
        if (!drvKey.empty()) {
            std::wstring regPath = L"SYSTEM\\CurrentControlSet\\Control\\Class\\" + drvKey;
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
        d.date = FormatDrvDate(d.date);
        g_dDevs.push_back(d);
    }
    SetupDiDestroyDeviceInfoList(set);
    if (g_dList) {
        // 复用主程序图标作为设备列表默认图标
        HICON ic = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
        HIMAGELIST iml = ImageList_Create(20, 20, ILC_COLOR32 | ILC_MASK, 1, 4);
        int idx = 0;
        if (iml && ic) idx = ImageList_AddIcon(iml, ic);
        HIMAGELIST old = ListView_GetImageList(g_dList, LVSIL_SMALL);
        if (iml) ListView_SetImageList(g_dList, iml, LVSIL_SMALL);
        if (old) ImageList_Destroy(old);
        for (auto& d : g_dDevs) d.iconIdx = idx;
    }
}

void DriverFillList() {
    if (!g_dList) return;
    ListView_DeleteAllItems(g_dList);
    const bool onlyBad = g_dOnlyBad && SendMessageW(g_dOnlyBad, BM_GETCHECK, 0, 0) == BST_CHECKED;
    int shown = 0, bad = 0;
    for (size_t i = 0; i < g_dDevs.size(); ++i) {
        const DDev& d = g_dDevs[i];
        if (d.problem != 0) ++bad;
        if (onlyBad && d.problem == 0) continue;
        LVITEMW it = {};
        it.mask = LVIF_TEXT | LVIF_PARAM | LVIF_IMAGE;
        it.iItem = shown;
        it.pszText = const_cast<wchar_t*>(d.name.c_str());
        it.lParam = (LPARAM)i;
        it.iImage = d.iconIdx;
        const int row = ListView_InsertItem(g_dList, &it);
        if (row < 0) continue;
        SetListSubItem(g_dList, row, 1, d.cls);
        SetListSubItem(g_dList, row, 2, d.status);
        SetListSubItem(g_dList, row, 3, d.version.empty() ? L"—" : d.version);
        SetListSubItem(g_dList, row, 4, d.provider.empty() ? L"—" : d.provider);
        SetListSubItem(g_dList, row, 5, d.date);
        ++shown;
    }
    if (g_dSortCol >= 0) ListView_SortItems(g_dList, [](LPARAM pa, LPARAM pb, LPARAM col) -> int {
        const DDev& A = g_dDevs[(size_t)pa];
        const DDev& B = g_dDevs[(size_t)pb];
        int r = 0;
        switch (col) {
        case 0: r = lstrcmpiW(A.name.c_str(), B.name.c_str()); break;
        case 1: r = lstrcmpiW(A.cls.c_str(), B.cls.c_str()); break;
        case 2: r = (A.problem < B.problem) ? -1 : (A.problem > B.problem ? 1 : 0); break;
        case 3: r = lstrcmpiW(A.version.c_str(), B.version.c_str()); break;
        case 4: r = lstrcmpiW(A.provider.c_str(), B.provider.c_str()); break;
        default: r = lstrcmpiW(A.date.c_str(), B.date.c_str()); break;
        }
        return g_dSortAsc ? r : -r;
    }, g_dSortCol);
    wchar_t sb[200] = {};
    if (bad > 0) swprintf_s(sb, L"共 %d 个设备 · %d 个需要处理（缺失/异常驱动） · 当前显示 %d 个", (int)g_dDevs.size(), bad, shown);
    else swprintf_s(sb, L"共 %d 个设备 · 全部驱动状态正常 · 当前显示 %d 个", (int)g_dDevs.size(), shown);
    if (g_dStatus) SetWindowTextW(g_dStatus, sb);
}

void DriverRefresh() {
    ScanDevices();
    DriverFillList();
}

void DriverOnlineInstall() {
    const std::wstring scriptPath = TempFilePath(L"wallmotion_driver_update.ps1");
    FILE* f = _wfopen(scriptPath.c_str(), L"wb");
    if (!f) {
        MessageBoxW(g_dHwnd, L"无法创建临时脚本文件，操作已取消。", L"驱动安装", MB_OK | MB_ICONWARNING);
        return;
    }
    const char* script =
        "\xEF\xBB\xBF"
        "$ErrorActionPreference = 'Stop'\r\n"
        "Write-Host 'WallMotion Driver Installer - Windows Update'\r\n"
        "Write-Host 'Searching driver updates from Windows Update...'\r\n"
        "try {\r\n"
        "  $session = New-Object -ComObject Microsoft.Update.Session\r\n"
        "  $searcher = $session.CreateUpdateSearcher()\r\n"
        "  try { $searcher.ServerSelection = 2 } catch {}\r\n"
        "  $result = $searcher.Search(\"Type='Driver' AND IsInstalled=0\")\r\n"
        "  if ($result.Updates.Count -eq 0) {\r\n"
        "    Write-Host 'No driver updates were found. Your drivers are up to date.'\r\n"
        "  } else {\r\n"
        "    $coll = New-Object -ComObject Microsoft.Update.UpdateColl\r\n"
        "    foreach ($u in $result.Updates) { Write-Host ('Found: ' + $u.Title); [void]$coll.Add($u) }\r\n"
        "    Write-Host ('Downloading ' + $coll.Count + ' driver update(s)...')\r\n"
        "    $dl = $session.CreateUpdateDownloader(); $dl.Updates = $coll; [void]$dl.Download()\r\n"
        "    $inst = $session.CreateUpdateInstaller(); $inst.Updates = $coll\r\n"
        "    Write-Host 'Installing driver updates...'\r\n"
        "    $r = $inst.Install()\r\n"
        "    Write-Host ('Finished. Result code: ' + $r.ResultCode + ' (2 means success)')\r\n"
        "  }\r\n"
        "} catch { Write-Host ('Error: ' + $_.Exception.Message) }\r\n"
        "Write-Host ''\r\n"
        "Read-Host 'Press Enter to close'\r\n";
    fwrite(script, 1, strlen(script), f);
    fclose(f);
    if (MessageBoxW(g_dHwnd,
            L"将通过 Windows Update 在线搜索并安装可用的驱动更新。\n"
            L"该操作需要管理员权限，并会弹出 PowerShell 窗口显示进度；完成后回到本窗口点「刷新」查看状态。\n\n确定继续吗？",
            L"在线安装驱动", MB_YESNO | MB_ICONQUESTION) != IDYES) return;
    const std::wstring params = L"-NoProfile -ExecutionPolicy Bypass -File \"" + scriptPath + L"\"";
    if (LaunchElevated(g_dHwnd, L"powershell.exe", params) && g_dStatus)
        SetWindowTextW(g_dStatus, L"已打开 Windows Update 驱动更新窗口，完成后请点击「刷新」");
}

void DriverLocalInstall() {
    wchar_t file[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_dHwnd;
    ofn.lpstrFilter = L"驱动安装包 (*.inf)\0*.inf\0所有文件 (*.*)\0*.*\0\0";
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.lpstrTitle = L"选择要安装的驱动 (.inf)";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return;
    const std::wstring inf = file;
    const std::wstring bat = TempFilePath(L"wallmotion_driver_install.bat");
    std::wstring text = L"@echo off\r\n";
    text += L"echo 正在安装驱动：" + FileBaseName(inf) + L"\r\n";
    text += L"pnputil.exe /add-driver \"" + inf + L"\" /install\r\n";
    text += L"echo.\r\necho 安装结束，可回到驱动安装窗口点击刷新查看状态。\r\n";
    text += L"pause\r\n";
    if (!WriteAnsiBat(bat, text)) {
        MessageBoxW(g_dHwnd, L"无法写入临时脚本，操作已取消。", L"驱动安装", MB_OK | MB_ICONWARNING);
        return;
    }
    if (LaunchElevated(g_dHwnd, L"cmd.exe", L"/c \"" + bat + L"\"") && g_dStatus)
        SetWindowTextW(g_dStatus, L"已打开本地驱动安装窗口，完成后请点击「刷新」");
}

void DriverRescanHardware() {
    if (LaunchElevated(g_dHwnd, L"pnputil.exe", L"/scan-devices")) {
        MessageBoxW(g_dHwnd, L"已请求 Windows 重新扫描硬件。\n如系统自动安装了驱动，请点击「刷新」查看最新状态。",
                    L"驱动安装", MB_OK | MB_ICONINFORMATION);
    }
}

void DriverOpenDevMgr() {
    HINSTANCE h = ShellExecuteW(g_dHwnd, L"open", L"devmgmt.msc", nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)h <= 32)
        ShellExecuteW(g_dHwnd, L"open", L"mmc.exe", L"devmgmt.msc", nullptr, SW_SHOWNORMAL);
}

void DriverLayout(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    MoveWindow(g_dTitle, 16, 10, 420, 30, TRUE);
    MoveWindow(g_dSub, 17, 42, std::max(200, W - 32), 20, TRUE);
    int bx = 16;
    auto place = [&](HWND b, int w) { MoveWindow(b, bx, 68, w, 30, TRUE); bx += w + 8; };
    place(g_dBtnOnline, 138);
    place(g_dBtnLocal, 138);
    place(g_dBtnRescan, 122);
    place(g_dBtnDevMgr, 132);
    place(g_dBtnRefresh, 84);
    MoveWindow(g_dOnlyBad, 16, 106, 220, 22, TRUE);
    const int listTop = 132;
    const int listH = std::max(120, H - listTop - 42);
    MoveWindow(g_dList, 16, listTop, std::max(200, W - 32), listH, TRUE);
    MoveWindow(g_dStatus, 16, H - 30, std::max(120, W - 32), 22, TRUE);
    const bool compact = W < 860;
    const int inner = std::max(compact ? 320 : 460, W - 32 - 24);
    const int wCls = compact ? 104 : 140, wSt = compact ? 92 : 124, wVer = compact ? 118 : 150;
    const int wProv = compact ? 88 : 130, wDate = compact ? 88 : 96;
    ListView_SetColumnWidth(g_dList, 0, std::max(compact ? 140 : 200, inner - wCls - wSt - wVer - wProv - wDate));
    ListView_SetColumnWidth(g_dList, 1, wCls);
    ListView_SetColumnWidth(g_dList, 2, wSt);
    ListView_SetColumnWidth(g_dList, 3, wVer);
    ListView_SetColumnWidth(g_dList, 4, wProv);
    ListView_SetColumnWidth(g_dList, 5, wDate);
}

LRESULT CALLBACK DriverProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_dHwnd = hwnd;
        EnsureUiFonts();
        g_dTitle = CreateWindowW(L"STATIC", L"驱动安装", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDD_TITLE, nullptr, nullptr);
        g_dSub = CreateWindowW(L"STATIC", L"检测缺失或异常的设备驱动 · Windows Update 在线更新 · 本地 .inf 驱动安装", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDD_SUB, nullptr, nullptr);
        g_dBtnOnline = CreateWindowW(L"BUTTON", L"在线安装驱动", WS_CHILD | WS_VISIBLE | BS_DEFPUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDD_ONLINE, nullptr, nullptr);
        g_dBtnLocal = CreateWindowW(L"BUTTON", L"安装本地驱动…", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDD_LOCAL, nullptr, nullptr);
        g_dBtnRescan = CreateWindowW(L"BUTTON", L"重新扫描硬件", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDD_RESCAN, nullptr, nullptr);
        g_dBtnDevMgr = CreateWindowW(L"BUTTON", L"打开设备管理器", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDD_DEVMGR, nullptr, nullptr);
        g_dBtnRefresh = CreateWindowW(L"BUTTON", L"刷新", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDD_REFRESH, nullptr, nullptr);
        g_dOnlyBad = CreateWindowW(L"BUTTON", L"只看需要处理的设备", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX, 0, 0, 0, 0, hwnd, (HMENU)IDD_ONLYBAD, nullptr, nullptr);
        g_dList = CreateWindowExW(WS_EX_CLIENTEDGE, WC_LISTVIEWW, L"", WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS,
                                  0, 0, 0, 0, hwnd, (HMENU)IDD_LIST, nullptr, nullptr);
        ListView_SetExtendedListViewStyle(g_dList, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
        struct Col { const wchar_t* t; int w; };
        static const Col kCols[] = { { L"设备名称", 300 }, { L"类别", 140 }, { L"状态", 124 }, { L"驱动版本", 150 }, { L"提供者", 130 }, { L"驱动日期", 96 } };
        for (int i = 0; i < 6; ++i) {
            LVCOLUMNW c = {};
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            c.fmt = LVCFMT_LEFT;
            c.cx = kCols[i].w;
            c.pszText = const_cast<wchar_t*>(kCols[i].t);
            ListView_InsertColumn(g_dList, i, &c);
        }
        g_dStatus = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, (HMENU)IDD_STATUS, nullptr, nullptr);
        SetFont(g_dTitle, g_uiTitle);
        SetFont(g_dSub, g_uiSmall);
        SetFont(g_dList, g_uiFont);
        SetFont(g_dStatus, g_uiSmall);
        SetFont(g_dOnlyBad, g_uiFont);
        for (HWND b : { g_dBtnOnline, g_dBtnLocal, g_dBtnRescan, g_dBtnDevMgr, g_dBtnRefresh }) SetFont(b, g_uiFont);
        DriverLayout(hwnd);
        DriverRefresh();
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) DriverLayout(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 900;
        mmi->ptMinTrackSize.y = 520;
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, g_whiteBrush ? g_whiteBrush : (HBRUSH)GetStockObject(WHITE_BRUSH));
        return 1;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        const int id = GetDlgCtrlID((HWND)lp);
        SetTextColor(dc, id == IDD_SUB ? RGB(108, 112, 122) : (id == IDD_STATUS ? RGB(90, 96, 108) : RGB(24, 28, 36)));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (HIWORD(wp) == BN_CLICKED) {
            if (id == IDD_ONLINE) DriverOnlineInstall();
            else if (id == IDD_LOCAL) DriverLocalInstall();
            else if (id == IDD_RESCAN) DriverRescanHardware();
            else if (id == IDD_DEVMGR) DriverOpenDevMgr();
            else if (id == IDD_REFRESH) DriverRefresh();
            else if (id == IDD_ONLYBAD) DriverFillList();
        }
        return 0;
    }
    case WM_NOTIFY: {
        auto* nm = (NMHDR*)lp;
        if (nm->hwndFrom == g_dList && nm->code == LVN_COLUMNCLICK) {
            auto* nv = (NMLISTVIEW*)lp;
            if (nv->iSubItem == g_dSortCol) g_dSortAsc = !g_dSortAsc;
            else { g_dSortCol = nv->iSubItem; g_dSortAsc = true; }
            DriverFillList();
        }
        return 0;
    }
    case WM_DESTROY:
        if (g_dHwnd == hwnd) g_dHwnd = nullptr;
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
long long g_sAt = 0;   // 定时关机 Unix 时间戳（0 = 未设置）

enum {
    IDS_TITLE = 1201, IDS_SUB, IDS_NOTE, IDS_MSG,
    IDS_LBL_MIN, IDS_LBL_MIN_UNIT, IDS_LBL_TIME, IDS_LBL_TIME_HINT,
    IDS_MIN_EDIT, IDS_TIME_EDIT, IDS_BTN_MIN, IDS_BTN_TIME, IDS_BTN_CANCEL,
    IDS_QUICK_BASE = 1220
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

void SaveShutdownAt(long long at) {
    const std::wstring path = ShutdownStatePath();
    if (path.empty()) return;
    if (at <= 0) {
        DeleteFileW(path.c_str());
        return;
    }
    const std::string s = std::to_string(at);
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    DWORD wr = 0;
    WriteFile(h, s.data(), (DWORD)s.size(), &wr, nullptr);
    CloseHandle(h);
}

long long LoadShutdownAt() {
    const std::wstring path = ShutdownStatePath();
    if (path.empty()) return 0;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return 0;
    char buf[64] = {};
    DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, nullptr);
    CloseHandle(h);
    if (rd == 0) return 0;
    const long long v = _strtoi64(buf, nullptr, 10);
    return v > 0 ? v : 0;
}

// 调用系统 shutdown.exe，返回其退出码（0 成功）；CreateProcess 失败时返回 0xFFFFFFFE
DWORD RunShutdownCmd(const std::wstring& args) {
    wchar_t sys[MAX_PATH] = {};
    if (GetSystemDirectoryW(sys, MAX_PATH) == 0) return 0xFFFFFFFE;
    const std::wstring exe = std::wstring(sys) + L"\\shutdown.exe";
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

bool ParseIntExact(const std::wstring& s, int& out) {
    if (s.empty() || s.size() > 5) return false;
    for (wchar_t c : s) if (c < L'0' || c > L'9') return false;
    out = (int)wcstol(s.c_str(), nullptr, 10);
    return true;
}

void ShutdownRefresh();

void ShutdownApplySeconds(long long sec) {
    if (sec < 1) return;
    // 覆盖已有系统关机计划：先撤销旧计划，再提交新计划
    RunShutdownCmd(L"/a");
    const std::wstring args = L"/s /f /t " + std::to_wstring(sec) + L" /c \"3A动态桌面：定时关机\"";
    const DWORD code = RunShutdownCmd(args);
    if (code == 0) {
        g_sAt = NowUnix() + sec;
        SaveShutdownAt(g_sAt);
        if (g_sMsg) SetWindowTextW(g_sMsg, (L"已设置定时关机：" + FormatLocalUnix(g_sAt)).c_str());
        ShutdownRefresh();
        return;
    }
    wchar_t msg[256] = {};
    if (code == 0xFFFFFFFE)
        swprintf_s(msg, L"设置定时关机失败：无法启动系统关机程序。");
    else
        swprintf_s(msg, L"设置定时关机失败（系统返回代码 %lu）。\n请确认当前账户有权限执行关机操作。", (unsigned long)code);
    MessageBoxW(g_sHwnd, msg, L"定时关机", MB_OK | MB_ICONWARNING);
}

void ShutdownSetMinutes(int mins) {
    if (mins < 1 || mins > 10080) {
        MessageBoxW(g_sHwnd, L"请输入 1–10080 之间的分钟数（最长 7 天）。", L"定时关机", MB_OK | MB_ICONINFORMATION);
        if (g_sMinEdit) SetFocus(g_sMinEdit);
        return;
    }
    ShutdownApplySeconds((long long)mins * 60);
}

void ShutdownCustomMinutes() {
    wchar_t buf[64] = {};
    if (g_sMinEdit) GetWindowTextW(g_sMinEdit, buf, 64);
    int mins = 0;
    if (!ParseIntExact(Trim(buf), mins) || mins < 1 || mins > 10080) {
        MessageBoxW(g_sHwnd, L"请输入 1–10080 之间的分钟数（最长 7 天）。", L"定时关机", MB_OK | MB_ICONINFORMATION);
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
        MessageBoxW(g_sHwnd, L"请输入正确的时间，格式为 时:分（24 小时制），例如 23:30。",
                    L"定时关机", MB_OK | MB_ICONINFORMATION);
        if (g_sTimeEdit) { SetFocus(g_sTimeEdit); SendMessageW(g_sTimeEdit, EM_SETSEL, 0, -1); }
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
    const bool had = g_sAt > 0;
    const DWORD code = RunShutdownCmd(L"/a");
    g_sAt = 0;
    SaveShutdownAt(0);
    if (g_sMsg) {
        if (had) SetWindowTextW(g_sMsg, L"已取消定时关机");
        else SetWindowTextW(g_sMsg, code == 0 ? L"已取消系统关机计划" : L"当前没有正在进行的定时关机");
    }
    ShutdownRefresh();
}

void ShutdownRefresh() {
    if (!g_sHwnd) return;
    const long long now = NowUnix();
    if (g_sAt > 0 && g_sAt <= now) {
        g_sAt = 0;
        SaveShutdownAt(0);
        if (g_sMsg) SetWindowTextW(g_sMsg, L"关机时间已到，Windows 正在执行关机。");
    }
    RECT rc = {};
    GetClientRect(g_sHwnd, &rc);
    RECT card = { 24, 74, std::max(240, (int)rc.right - 24), 170 };
    InvalidateRect(g_sHwnd, &card, FALSE);
}

void ShutdownLayout(HWND hwnd) {
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    const int m = 24, inner = std::max(360, W - m * 2);
    MoveWindow(g_sTitle, m, 14, 320, 28, TRUE);
    MoveWindow(g_sSub, m + 1, 44, inner, 18, TRUE);

    const int qy = 184, qh = 34, gap = 10;
    const int qw = (inner - gap * 3) / 4;
    for (int i = 0; i < 4; ++i)
        MoveWindow(g_sBtnQuick[i], m + i * (qw + gap), qy, qw, qh, TRUE);

    const int ry1 = 238;
    MoveWindow(g_sLblMin, m, ry1 + 5, 84, 18, TRUE);
    MoveWindow(g_sMinEdit, m + 88, ry1, 90, 26, TRUE);
    MoveWindow(g_sLblMinUnit, m + 186, ry1 + 5, 96, 18, TRUE);
    MoveWindow(g_sBtnMin, W - m - 136, ry1 - 2, 136, 30, TRUE);

    const int ry2 = 282;
    MoveWindow(g_sLblTime, m, ry2 + 5, 84, 18, TRUE);
    MoveWindow(g_sTimeEdit, m + 88, ry2, 90, 26, TRUE);
    MoveWindow(g_sLblTimeHint, m + 186, ry2 + 5, 190, 18, TRUE);
    MoveWindow(g_sBtnTime, W - m - 156, ry2 - 2, 156, 30, TRUE);

    MoveWindow(g_sNote, m, 324, inner, 22, TRUE);

    const int by = H - 56;
    MoveWindow(g_sBtnCancel, m, by, 160, 36, TRUE);
    MoveWindow(g_sMsg, m + 176, by + 8, std::max(80, W - m - (m + 176)), 22, TRUE);
}

void ShutdownPaint(HWND hwnd) {
    PAINTSTRUCT ps = {};
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc = {};
    GetClientRect(hwnd, &rc);
    RECT card = { 24, 74, std::max(240, (int)rc.right - 24), 170 };
    HBRUSH bg = CreateSolidBrush(RGB(243, 246, 251));
    HPEN pen = CreatePen(PS_SOLID, 1, RGB(224, 231, 242));
    HGDIOBJ oldBrush = SelectObject(dc, bg);
    HGDIOBJ oldPen = SelectObject(dc, pen);
    RoundRect(dc, card.left, card.top, card.right, card.bottom, 14, 14);
    SelectObject(dc, oldBrush);
    SelectObject(dc, oldPen);
    DeleteObject(bg);
    DeleteObject(pen);

    const long long now = NowUnix();
    const bool active = g_sAt > now;
    SetBkMode(dc, TRANSPARENT);

    HGDIOBJ oldFont = SelectObject(dc, g_uiTitle ? g_uiTitle : g_uiFont);
    SetTextColor(dc, RGB(24, 28, 36));
    RECT tr = { card.left + 20, card.top + 10, std::max((int)card.left + 120, (int)card.right - 230), card.top + 44 };
    const wchar_t* st = active ? L"定时关机已设置" : L"尚未设置定时关机";
    DrawTextW(dc, st, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(dc, g_uiBig ? g_uiBig : g_uiTitle);
    SetTextColor(dc, active ? RGB(37, 99, 235) : RGB(142, 150, 162));
    RECT cr = { std::max((int)card.left + 120, (int)card.right - 260), card.top + 6, card.right - 20, card.top + 50 };
    std::wstring cd = active ? FormatCountdown(g_sAt - now) : L"未开始";
    DrawTextW(dc, cd.c_str(), -1, &cr, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

    SelectObject(dc, g_uiSmall ? g_uiSmall : g_uiFont);
    SetTextColor(dc, RGB(100, 108, 122));
    RECT dr = { card.left + 20, card.top + 54, card.right - 20, card.top + 84 };
    std::wstring detail = active
        ? (L"将在 " + FormatLocalUnix(g_sAt) + L" 自动关机 · 由 Windows 系统执行")
        : std::wstring(L"选择下方延时或指定时刻，即可开始倒计时");
    DrawTextW(dc, detail.c_str(), -1, &dr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    SelectObject(dc, oldFont);
    EndPaint(hwnd, &ps);
}

LRESULT CALLBACK ShutdownProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_sHwnd = hwnd;
        EnsureUiFonts();
        g_sTitle = CreateWindowW(L"STATIC", L"定时关机", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_TITLE, nullptr, nullptr);
        g_sSub = CreateWindowW(L"STATIC", L"延时或指定时刻自动关闭电脑 · 可随时取消", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_SUB, nullptr, nullptr);

        static const wchar_t* kQuickLabels[4] = { L"15 分钟", L"30 分钟", L"1 小时", L"2 小时" };
        for (int i = 0; i < 4; ++i)
            g_sBtnQuick[i] = CreateWindowW(L"BUTTON", kQuickLabels[i], WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                            0, 0, 0, 0, hwnd, (HMENU)(INT_PTR)(IDS_QUICK_BASE + i), nullptr, nullptr);

        g_sLblMin = CreateWindowW(L"STATIC", L"自定义延时", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_LBL_MIN, nullptr, nullptr);
        g_sMinEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"30", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL | ES_NUMBER,
                                      0, 0, 0, 0, hwnd, (HMENU)IDS_MIN_EDIT, nullptr, nullptr);
        g_sLblMinUnit = CreateWindowW(L"STATIC", L"分钟后关机", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_LBL_MIN_UNIT, nullptr, nullptr);
        g_sBtnMin = CreateWindowW(L"BUTTON", L"开始倒计时", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDS_BTN_MIN, nullptr, nullptr);

        g_sLblTime = CreateWindowW(L"STATIC", L"指定时刻", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_LBL_TIME, nullptr, nullptr);
        g_sTimeEdit = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                      0, 0, 0, 0, hwnd, (HMENU)IDS_TIME_EDIT, nullptr, nullptr);
        SendMessageW(g_sTimeEdit, EM_SETCUEBANNER, TRUE, (LPARAM)L"23:30");
        g_sLblTimeHint = CreateWindowW(L"STATIC", L"24 小时制，例如 23:30", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_LBL_TIME_HINT, nullptr, nullptr);
        g_sBtnTime = CreateWindowW(L"BUTTON", L"定时到点关机", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDS_BTN_TIME, nullptr, nullptr);

        g_sNote = CreateWindowW(L"STATIC", L"到点后由 Windows 自动关机；重新设置时间会覆盖已有计划。", WS_CHILD | WS_VISIBLE, 0, 0, 0, 0, hwnd, (HMENU)IDS_NOTE, nullptr, nullptr);
        g_sBtnCancel = CreateWindowW(L"BUTTON", L"取消定时关机", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON, 0, 0, 0, 0, hwnd, (HMENU)IDS_BTN_CANCEL, nullptr, nullptr);
        g_sMsg = CreateWindowW(L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_RIGHT | SS_CENTERIMAGE, 0, 0, 0, 0, hwnd, (HMENU)IDS_MSG, nullptr, nullptr);

        SetFont(g_sTitle, g_uiTitle);
        SetFont(g_sSub, g_uiSmall);
        SetFont(g_sNote, g_uiSmall);
        SetFont(g_sMsg, g_uiSmall);
        SetFont(g_sLblMin, g_uiFont);
        SetFont(g_sLblMinUnit, g_uiFont);
        SetFont(g_sLblTime, g_uiFont);
        SetFont(g_sLblTimeHint, g_uiSmall);
        SetFont(g_sMinEdit, g_uiFont);
        SetFont(g_sTimeEdit, g_uiFont);
        for (HWND b : { g_sBtnMin, g_sBtnTime, g_sBtnCancel }) SetFont(b, g_uiFont);
        for (HWND b : g_sBtnQuick) SetFont(b, g_uiFont);

        g_sAt = LoadShutdownAt();
        if (g_sAt > 0 && g_sAt <= NowUnix()) {
            g_sAt = 0;
            SaveShutdownAt(0);
        }
        ShutdownLayout(hwnd);
        SetTimer(hwnd, 1, 500, nullptr);
        return 0;
    }
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) ShutdownLayout(hwnd);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 580;
        mmi->ptMinTrackSize.y = 470;
        return 0;
    }
    case WM_ERASEBKGND: {
        RECT rc = {};
        GetClientRect(hwnd, &rc);
        FillRect((HDC)wp, &rc, g_whiteBrush ? g_whiteBrush : (HBRUSH)GetStockObject(WHITE_BRUSH));
        return 1;
    }
    case WM_PAINT:
        ShutdownPaint(hwnd);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        const int id = GetDlgCtrlID((HWND)lp);
        const bool gray = (id == IDS_SUB || id == IDS_NOTE || id == IDS_MSG || id == IDS_LBL_TIME_HINT);
        SetTextColor(dc, gray ? RGB(108, 112, 122) : RGB(24, 28, 36));
        return (LRESULT)(g_whiteBrush ? g_whiteBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_TIMER:
        if (wp == 1) ShutdownRefresh();
        return 0;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (HIWORD(wp) == BN_CLICKED) {
            static const int kQuickMins[4] = { 15, 30, 60, 120 };
            if (id >= IDS_QUICK_BASE && id < IDS_QUICK_BASE + 4) {
                const int mins = kQuickMins[id - IDS_QUICK_BASE];
                if (g_sMinEdit) SetWindowTextW(g_sMinEdit, std::to_wstring(mins).c_str());
                ShutdownSetMinutes(mins);
            } else if (id == IDS_BTN_MIN) {
                ShutdownCustomMinutes();
            } else if (id == IDS_BTN_TIME) {
                ShutdownSetAtClock();
            } else if (id == IDS_BTN_CANCEL) {
                ShutdownCancel();
            }
        }
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        if (g_sHwnd == hwnd) g_sHwnd = nullptr;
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
    OpenToolWindow(owner, kUClass, UninstallerProc, L"3A动态桌面 · 卸载插件", 920, 620, g_uHwnd);
}

void OpenDriverInstaller(HWND owner) {
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES };
    InitCommonControlsEx(&icc);
    OpenToolWindow(owner, kDClass, DriverProc, L"3A动态桌面 · 驱动安装", 980, 640, g_dHwnd);
}

void OpenShutdownScheduler(HWND owner) {
    OpenToolWindow(owner, kSClass, ShutdownProc, L"3A动态桌面 · 定时关机", 620, 500, g_sHwnd);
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
        if (!g_uHwnd || !IsWindow(g_uHwnd)) g_uHwnd = makeEmb(kUClass, UninstallerProc, L"卸载插件");
        target = g_uHwnd;
    } else if (tool == 1) {
        if (!g_dHwnd || !IsWindow(g_dHwnd)) g_dHwnd = makeEmb(kDClass, DriverProc, L"驱动安装");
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

} // namespace components