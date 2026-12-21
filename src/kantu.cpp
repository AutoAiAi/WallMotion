// kantu.cpp —— 点击不支持的图片时提示下载「全能看图王」(ApexPix)
//
// 流程：
//   · 自绘提示窗（独立线程 + 自己的消息循环，不阻塞主渲染循环）
//   · 点「立即下载并安装」→ 后台解析 GitHub 最新 Release（API 为主，HTML 回退）拿到 exe 资源地址
//   · 软件内多线路加速下载：GitHub 直连 + gh-proxy / ghproxy / ghfast 镜像依次自动切换；
//     每条线路内部走 update.cpp 的多线程 Range 分块（8 线程）；.part + .part.state 断点续传，
//     切换镜像时用原始地址作为断点指纹，仍能接着上次进度继续下
//   · 下载完成校验 MZ/大小后自动启动安装程序

#include "kantu.h"
#include "update.h"

#include <windows.h>
#include <windowsx.h>
#include <wininet.h>
#include <shellapi.h>
#include <shlobj.h>
#include <cstdio>
#include <cctype>
#include <string>
#include <vector>

namespace kantu {

static const wchar_t* kClass     = L"WallMotionKantuDlg";
static const wchar_t* kApiLatest = L"https://api.github.com/repos/AutoAiAi/ApexPix/releases/latest";
static const wchar_t* kRepoLatest = L"https://github.com/AutoAiAi/ApexPix/releases/latest";
static const int kW = 540, kH = 300;

#define WM_KANTU_STATUS (WM_APP + 101)
#define WM_KANTU_DONE   (WM_APP + 102)

struct Src { const wchar_t* label; std::wstring url; };

struct Ui {
    HWND  hwnd = nullptr;
    HFONT fTitle = nullptr, fText = nullptr, fSmall = nullptr, fBtn = nullptr, fBtnBold = nullptr;
    int   hover = 0, press = 0;      // 0 无 / 1 关闭 / 2 主按钮 / 3 次按钮
    int   phase = 0;                 // 0 提示 / 1 获取版本 / 2 下载中 / 3 已暂停 / 4 完成 / 5 失败
    std::wstring fileName;
    std::wstring status;
    RECT  rcGo{}, rcLater{}, rcClose{};
    bool  tracking = false;
    DWORD lastTick = 0;
    long long lastDone = 0;
    int   speedKB = 0;
};
static Ui s_ui;
static LONG s_dlgBusy = 0;
static LONG s_dlRunning = 0, s_dlCancel = 0, s_dlPct = 0;
static LONG64 s_dlDone = 0, s_dlTotal = 0;

static std::wstring KantuDir()
{
    wchar_t appdata[MAX_PATH] = {};
    std::wstring dir;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata)))
        dir = std::wstring(appdata) + L"\\3A WallMotion\\kantu";
    else
        dir = L".\\kantu";
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

static std::wstring TargetExe() { return KantuDir() + L"\\ApexPix-Setup.exe"; }

static std::wstring Widen(const std::string& s)
{
    if (s.empty()) return L"";
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static bool HttpGet(const std::wstring& url, std::string& out, std::wstring* finalUrl = nullptr)
{
    out.clear();
    HINTERNET net = InternetOpenW(L"WallMotion-Kantu/1.0", INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!net) return false;
    DWORD t = 15000;
    InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
    const wchar_t* hdr = L"User-Agent: WallMotion-Kantu/1.0\r\nAccept: */*\r\n";
    HINTERNET req = InternetOpenUrlW(net, url.c_str(), hdr, -1,
        INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_PRAGMA_NOCACHE, 0);
    bool ok = false;
    if (req) {
        if (finalUrl) {
            wchar_t buf[2048] = {};
            DWORD len = sizeof(buf);
            if (InternetQueryOptionW(req, INTERNET_OPTION_URL, buf, &len)) *finalUrl = buf;
        }
        char buf[8192];
        DWORD rd = 0;
        while (InternetReadFile(req, buf, sizeof(buf), &rd) && rd > 0) {
            out.append(buf, rd);
            if (out.size() > 4u * 1024u * 1024u) break;
        }
        ok = !out.empty();
        InternetCloseHandle(req);
    }
    InternetCloseHandle(net);
    return ok;
}

// 极简 JSON 字符串字段解析（GitHub API 返回结构固定，不需要完整解析器）
static std::string JsonStr(const std::string& json, const char* key, size_t from = 0)
{
    const std::string pat = std::string("\"") + key + "\"";
    size_t p = json.find(pat, from);
    if (p == std::string::npos) return "";
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return "";
    p = json.find('"', p + 1);
    if (p == std::string::npos) return "";
    std::string v;
    for (++p; p < json.size(); ++p) {
        char c = json[p];
        if (c == '\\' && p + 1 < json.size()) {
            char e = json[++p];
            if (e == 'u' && p + 4 < json.size()) {
                unsigned code = 0;
                for (int k = 0; k < 4; ++k) {
                    char h = json[++p];
                    code <<= 4;
                    if (h >= '0' && h <= '9') code |= (unsigned)(h - '0');
                    else if (h >= 'a' && h <= 'f') code |= (unsigned)(h - 'a' + 10);
                    else if (h >= 'A' && h <= 'F') code |= (unsigned)(h - 'A' + 10);
                }
                if (code < 0x80) v.push_back((char)code);
                else if (code < 0x800) {
                    v.push_back((char)(0xC0 | (code >> 6)));
                    v.push_back((char)(0x80 | (code & 0x3F)));
                } else {
                    v.push_back((char)(0xE0 | (code >> 12)));
                    v.push_back((char)(0x80 | ((code >> 6) & 0x3F)));
                    v.push_back((char)(0x80 | (code & 0x3F)));
                }
            } else if (e == 'n') v.push_back('\n');
            else if (e == 't') v.push_back('\t');
            else if (e == 'r') v.push_back('\r');
            else v.push_back(e);
        } else if (c == '"') break;
        else v.push_back(c);
    }
    return v;
}

static std::string FindExeAsset(const std::string& json)
{
    size_t pos = 0;
    std::string best;
    while (true) {
        size_t k = json.find("\"browser_download_url\"", pos);
        if (k == std::string::npos) break;
        pos = k + 1;
        std::string u = JsonStr(json, "browser_download_url", k);
        if (u.empty()) continue;
        std::string low = u;
        for (auto& c : low) c = (char)tolower((unsigned char)c);
        if (low.size() < 4 || low.compare(low.size() - 4, 4, ".exe") != 0) continue;
        if (low.find("apexpix") == std::string::npos) continue;
        if (low.find("x64") != std::string::npos || low.find("win") != std::string::npos) return u;
        if (best.empty()) best = u;
    }
    return best;
}

static bool ResolveLatest(std::wstring& url, std::wstring& tag, std::wstring& err)
{
    std::string json;
    if (HttpGet(kApiLatest, json)) {
        std::string tagS = JsonStr(json, "tag_name");
        std::string asset = FindExeAsset(json);
        if (!asset.empty()) {
            url = Widen(asset);
            tag = Widen(tagS);
            return true;
        }
    }
    // API 被限流 / 失败：抓 releases/latest 跳转拿 tag，再解析 expanded_assets 里的 exe 链接
    std::string html;
    std::wstring finalUrl;
    if (HttpGet(kRepoLatest, html, &finalUrl)) {
        std::wstring t;
        const size_t p = finalUrl.find(L"/tag/");
        if (p != std::wstring::npos) t = finalUrl.substr(p + 5);
        if (!t.empty()) {
            std::string assets;
            if (HttpGet(L"https://github.com/AutoAiAi/ApexPix/releases/expanded_assets/" + t, assets)) {
                size_t pos = 0;
                while (true) {
                    size_t k = assets.find("/AutoAiAi/ApexPix/releases/download/", pos);
                    if (k == std::string::npos) break;
                    pos = k + 1;
                    size_t e = assets.find('"', k);
                    if (e == std::string::npos) break;
                    std::string href = assets.substr(k, e - k);
                    std::string low = href;
                    for (auto& c : low) c = (char)tolower((unsigned char)c);
                    if (low.size() >= 4 && low.compare(low.size() - 4, 4, ".exe") == 0) {
                        url = L"https://github.com" + Widen(href);
                        tag = t;
                        return true;
                    }
                }
            }
        }
    }
    err = L"获取最新版本信息失败，请检查网络后重试";
    return false;
}

static std::vector<Src> BuildSources(const std::wstring& direct)
{
    std::vector<Src> v;
    v.push_back({ L"GitHub 直连", direct });
    v.push_back({ L"gh-proxy 加速", L"https://gh-proxy.com/" + direct });
    v.push_back({ L"ghproxy 加速", L"https://ghproxy.net/" + direct });
    v.push_back({ L"ghfast 加速", L"https://ghfast.top/" + direct });
    return v;
}

static void PostStatus(HWND h, int phase, const std::wstring& s)
{
    if (!IsWindow(h)) return;
    std::wstring* p = new std::wstring(s);
    if (!PostMessageW(h, WM_KANTU_STATUS, (WPARAM)phase, (LPARAM)p)) delete p;
}

static void PostDone(HWND h, bool ok, const std::wstring& err)
{
    if (!IsWindow(h)) return;
    std::wstring* p = new std::wstring(err);
    if (!PostMessageW(h, WM_KANTU_DONE, ok ? 1 : 0, (LPARAM)p)) delete p;
}

static bool ValidExistingExe(const std::wstring& path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) return false;
    if (fad.nFileSizeLow < 200u * 1024u) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    unsigned char mz[2] = {};
    DWORD rd = 0;
    const bool ok = f != INVALID_HANDLE_VALUE && ReadFile(f, mz, 2, &rd, nullptr) && rd == 2 &&
                    mz[0] == 'M' && mz[1] == 'Z';
    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    return ok;
}

static DWORD WINAPI DownloadThread(LPVOID param)
{
    HWND h = (HWND)param;
    const std::wstring target = TargetExe();
    if (ValidExistingExe(target)) {
        PostStatus(h, 4, L"安装包已就绪，正在启动安装程序…");
        ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        InterlockedExchange(&s_dlRunning, 0);
        PostDone(h, true, L"");
        return 0;
    }

    PostStatus(h, 1, L"正在获取全能看图王最新版本…");
    std::wstring url, tag, err;
    if (!ResolveLatest(url, tag, err)) {
        InterlockedExchange(&s_dlRunning, 0);
        PostDone(h, false, err);
        return 0;
    }
    if (!tag.empty() && (tag[0] == L'v' || tag[0] == L'V')) tag.erase(0, 1);
    PostStatus(h, 1, tag.empty() ? L"已找到最新版本，正在连接下载线路…"
                                 : (L"已找到最新版本 v" + tag + L"，正在连接下载线路…"));

    const std::vector<Src> srcs = BuildSources(url);
    bool ok = false;
    std::wstring lastErr;
    for (size_t i = 0; i < srcs.size() && !ok && !s_dlCancel; ++i) {
        wchar_t b[160] = {};
        swprintf(b, 160, L"正在下载（线路 %d/%d：%ls）", (int)i + 1, (int)srcs.size(), srcs[i].label);
        PostStatus(h, 2, b);
        for (int attempt = 0; attempt < 3 && !ok && !s_dlCancel; ++attempt) {
            err.clear();
            ok = wmupd::Download(srcs[i].url, target, &s_dlPct, &s_dlDone, &s_dlTotal,
                                 &s_dlCancel, &err, 8, url);
            if (ok || s_dlCancel) break;
            if (err.find(L"中断") == std::wstring::npos) break;   // 非卡顿型失败直接换线路
            Sleep(300);
        }
        if (!ok && !s_dlCancel) lastErr = err;
    }
    InterlockedExchange(&s_dlRunning, 0);
    if (s_dlCancel) {
        PostDone(h, false, L"__CANCEL__");
        return 0;
    }
    if (!ok) {
        PostDone(h, false, lastErr.empty() ? L"下载失败，请检查网络后重试" : lastErr);
        return 0;
    }
    PostStatus(h, 4, L"下载完成，正在启动全能看图王安装程序…");
    ShellExecuteW(nullptr, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    PostDone(h, true, L"");
    return 0;
}

// ---------------------------------------------------------------- 绘制

static void FillRound(HDC dc, int x0, int y0, int x1, int y1, int r, COLORREF c)
{
    HBRUSH b = CreateSolidBrush(c);
    HGDIOBJ ob = SelectObject(dc, b);
    HGDIOBJ op = SelectObject(dc, GetStockObject(NULL_PEN));
    RoundRect(dc, x0, y0, x1, y1, r, r);
    SelectObject(dc, op);
    SelectObject(dc, ob);
    DeleteObject(b);
}

static void DrawButton(HDC dc, const RECT& r, const wchar_t* text, bool primary,
                       bool hover, bool press, HFONT font)
{
    COLORREF fill, edge, txt;
    if (primary) {
        fill = press ? RGB(38, 108, 205) : (hover ? RGB(78, 150, 246) : RGB(58, 132, 235));
        edge = fill;
        txt  = RGB(255, 255, 255);
    } else {
        fill = press ? RGB(228, 234, 244) : (hover ? RGB(242, 246, 252) : RGB(255, 255, 255));
        edge = hover ? RGB(140, 176, 232) : RGB(206, 214, 226);
        txt  = RGB(48, 56, 70);
    }
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, edge);
    HGDIOBJ ob = SelectObject(dc, br), op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, 10, 10);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
    RECT tr = r;
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, txt);
    HGDIOBJ of = SelectObject(dc, font);
    DrawTextW(dc, text, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    SelectObject(dc, of);
}

static std::wstring FmtSize(long long b)
{
    wchar_t buf[64] = {};
    if (b >= 1048576) swprintf(buf, 64, L"%.2f MB", b / 1048576.0);
    else if (b >= 1024) swprintf(buf, 64, L"%.0f KB", b / 1024.0);
    else swprintf(buf, 64, L"%lld B", b);
    return buf;
}

static void Paint(HWND hwnd, HDC dc0)
{
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, kW, kH);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    SetBkMode(mem, TRANSPARENT);

    const COLORREF kBg     = RGB(252, 253, 255);
    const COLORREF kBorder = RGB(212, 220, 232);
    const COLORREF kText   = RGB(30, 36, 48);
    const COLORREF kDim    = RGB(116, 126, 142);
    const COLORREF kAccent = RGB(58, 132, 235);

    FillRound(mem, 0, 0, kW, kH, 18, kBorder);
    FillRound(mem, 1, 1, kW - 1, kH - 1, 17, kBg);

    // 左侧图标：圆角蓝底 + 白色图片山景
    FillRound(mem, 28, 24, 74, 70, 12, kAccent);
    {
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
        HGDIOBJ ob = SelectObject(mem, wb);
        HGDIOBJ op = SelectObject(mem, GetStockObject(NULL_PEN));
        POINT tri[3] = { { 36, 60 }, { 48, 44 }, { 58, 60 } };
        Polygon(mem, tri, 3);
        POINT tri2[3] = { { 50, 60 }, { 59, 49 }, { 68, 60 } };
        Polygon(mem, tri2, 3);
        Ellipse(mem, 56, 33, 64, 41);
        SelectObject(mem, op);
        SelectObject(mem, ob);
        DeleteObject(wb);
    }

    // 标题 + 文件名
    RECT tr = { 88, 22, kW - 56, 50 };
    SelectObject(mem, s_ui.fTitle);
    SetTextColor(mem, kText);
    DrawTextW(mem, L"这张图片打不开", -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    tr = { 88, 50, kW - 56, 72 };
    SelectObject(mem, s_ui.fSmall);
    SetTextColor(mem, kDim);
    DrawTextW(mem, s_ui.fileName.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 关闭 ×
    if (s_ui.hover == 1) FillRound(mem, s_ui.rcClose.left - 2, s_ui.rcClose.top - 2, s_ui.rcClose.right + 2, s_ui.rcClose.bottom + 2, 8, RGB(238, 242, 248));
    SelectObject(mem, s_ui.fBtn);
    SetTextColor(mem, s_ui.hover == 1 ? kText : RGB(150, 160, 176));
    tr = s_ui.rcClose;
    DrawTextW(mem, L"×", -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 正文
    tr = { 28, 90, kW - 28, 142 };
    SelectObject(mem, s_ui.fText);
    SetTextColor(mem, RGB(62, 70, 84));
    DrawTextW(mem,
        L"可能是图片格式不受支持，或系统里没有能打开它的程序。\n"
        L"安装「全能看图王」即可查看 HEIC / PSD / RAW 等 100+ 种图片格式，还能转换与编辑。",
        -1, &tr, DT_LEFT | DT_TOP | DT_WORDBREAK);

    // 卖点行
    tr = { 28, 148, kW - 28, 168 };
    SelectObject(mem, s_ui.fSmall);
    SetTextColor(mem, kAccent);
    DrawTextW(mem, L"官方最新版 · 软件内多线路加速下载 · 支持断点续传 · 下载完成自动启动安装",
              -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    // 状态 + 进度条
    const int ph = s_ui.phase;
    if (ph >= 1) {
        tr = { 28, 178, kW - 28, 198 };
        SelectObject(mem, s_ui.fSmall);
        SetTextColor(mem, ph == 5 ? RGB(214, 72, 62) : (ph == 4 ? RGB(34, 150, 96) : RGB(74, 84, 100)));
        DrawTextW(mem, s_ui.status.c_str(), -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        const int bx0 = 28, bx1 = kW - 28, by0 = 206, by1 = 216;
        FillRound(mem, bx0, by0, bx1, by1, 10, RGB(230, 236, 245));
        int pct = (int)InterlockedCompareExchange(&s_dlPct, 0, 0);
        if (ph == 4) pct = 100;
        if (pct < 0) pct = 0;
        if (pct > 100) pct = 100;
        if (pct > 0) {
            int fx1 = bx0 + (bx1 - bx0) * pct / 100;
            if (fx1 < bx0 + 10) fx1 = bx0 + 10;
            FillRound(mem, bx0, by0, fx1, by1, 10, ph == 5 ? RGB(214, 72, 62) : kAccent);
        }

        // 大小 / 速度
        const long long d = InterlockedCompareExchange64(&s_dlDone, 0, 0);
        const long long t = InterlockedCompareExchange64(&s_dlTotal, 0, 0);
        if (ph == 2 && t > 0) {
            wchar_t b[160] = {};
            swprintf(b, 160, L"%d%%  ·  %ls / %ls  ·  %d KB/s",
                     pct, FmtSize(d).c_str(), FmtSize(t).c_str(), s_ui.speedKB);
            tr = { 28, 222, kW - 28, 240 };
            SetTextColor(mem, kDim);
            DrawTextW(mem, b, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        } else if (ph == 3 && t > 0) {
            wchar_t b[160] = {};
            swprintf(b, 160, L"已保留进度 %d%%  ·  %ls / %ls", pct, FmtSize(d).c_str(), FmtSize(t).c_str());
            tr = { 28, 222, kW - 28, 240 };
            SetTextColor(mem, kDim);
            DrawTextW(mem, b, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        }
    } else {
        tr = { 28, 196, kW - 28, 236 };
        SelectObject(mem, s_ui.fSmall);
        SetTextColor(mem, kDim);
        DrawTextW(mem, L"点击「立即下载并安装」后将自动下载最新版，无需手动选择下载文件。",
                  -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    // 按钮
    const wchar_t* goLabel = L"立即下载并安装";
    if (ph == 1 || ph == 2) goLabel = L"暂停下载";
    else if (ph == 3) goLabel = L"继续下载";
    else if (ph == 4) goLabel = L"完成";
    else if (ph == 5) goLabel = L"重新下载";
    DrawButton(mem, s_ui.rcGo, goLabel, true, s_ui.hover == 2, s_ui.press == 2, s_ui.fBtnBold);

    if (ph == 0) {
        DrawButton(mem, s_ui.rcLater, L"暂不下载", false, s_ui.hover == 3, s_ui.press == 3, s_ui.fBtn);
    } else if (ph == 3 || ph == 4 || ph == 5) {
        DrawButton(mem, s_ui.rcLater, L"关闭", false, s_ui.hover == 3, s_ui.press == 3, s_ui.fBtn);
    }

    BitBlt(dc, 0, 0, kW, kH, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hwnd, &ps);
}

static int Hit(POINT p)
{
    if (PtInRect(&s_ui.rcClose, p)) return 1;
    if (PtInRect(&s_ui.rcGo, p)) return 2;
    const int ph = s_ui.phase;
    if ((ph == 0 || ph == 3 || ph == 4 || ph == 5) && PtInRect(&s_ui.rcLater, p)) return 3;
    return 0;
}

static void StartDownload(HWND hwnd)
{
    if (InterlockedExchange(&s_dlRunning, 1) != 0) return;
    InterlockedExchange(&s_dlCancel, 0);
    InterlockedExchange(&s_dlPct, 0);
    InterlockedExchange64(&s_dlDone, 0);
    InterlockedExchange64(&s_dlTotal, 0);
    s_ui.phase = 1;
    s_ui.status = L"正在获取全能看图王最新版本…";
    s_ui.lastTick = 0;
    s_ui.lastDone = 0;
    s_ui.speedKB = 0;
    // 已有 .part：把进度先显示出来
    {
        WIN32_FILE_ATTRIBUTE_DATA fad = {};
        if (GetFileAttributesExW((TargetExe() + L".part").c_str(), GetFileExInfoStandard, &fad))
            InterlockedExchange64(&s_dlDone, ((long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
    HANDLE th = CreateThread(nullptr, 0, DownloadThread, hwnd, 0, nullptr);
    if (th) CloseHandle(th);
    else {
        InterlockedExchange(&s_dlRunning, 0);
        s_ui.phase = 5;
        s_ui.status = L"无法启动下载线程";
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static void OnGo(HWND hwnd)
{
    const int ph = s_ui.phase;
    if (ph == 0 || ph == 3 || ph == 5) StartDownload(hwnd);
    else if (ph == 1 || ph == 2) {
        InterlockedExchange(&s_dlCancel, 1);
        s_ui.status = L"正在暂停…";
        InvalidateRect(hwnd, nullptr, FALSE);
    } else if (ph == 4) DestroyWindow(hwnd);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        s_ui.hwnd = hwnd;
        s_ui.hover = s_ui.press = 0;
        s_ui.tracking = false;
        s_ui.fTitle   = CreateFontW(-20, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_ui.fText    = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_ui.fSmall   = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_ui.fBtn     = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_ui.fBtnBold = CreateFontW(-14, 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_ui.rcClose = { kW - 46, 10, kW - 14, 42 };
        s_ui.rcGo    = { kW - 28 - 146, kH - 54, kW - 28, kH - 16 };
        s_ui.rcLater = { s_ui.rcGo.left - 12 - 96, kH - 54, s_ui.rcGo.left - 12, kH - 16 };
        HRGN rgn = CreateRoundRectRgn(0, 0, kW + 1, kH + 1, 18, 18);
        SetWindowRgn(hwnd, rgn, TRUE);
        SetTimer(hwnd, 1, 100, nullptr);
        return 0;
    }
    case WM_TIMER: {
        if (wp == 1 && (s_ui.phase == 1 || s_ui.phase == 2)) {
            const long long d = InterlockedCompareExchange64(&s_dlDone, 0, 0);
            const DWORD now = GetTickCount();
            if (s_ui.lastTick && now > s_ui.lastTick && d > s_ui.lastDone) {
                const double kb = (double)(d - s_ui.lastDone) / 1024.0 * 1000.0 / (double)(now - s_ui.lastTick);
                s_ui.speedKB = (int)(s_ui.speedKB * 0.55 + kb * 0.45);
                if (s_ui.speedKB < 1) s_ui.speedKB = 1;
            }
            s_ui.lastTick = now;
            s_ui.lastDone = d;
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_PAINT:
        Paint(hwnd, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_MOUSEMOVE: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (!s_ui.tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            s_ui.tracking = true;
        }
        const int h = Hit(p);
        if (h != s_ui.hover) { s_ui.hover = h; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        s_ui.tracking = false;
        if (s_ui.hover) { s_ui.hover = 0; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        s_ui.press = Hit(p);
        if (s_ui.press) InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const int id = Hit(p);
        const int pressed = s_ui.press;
        s_ui.press = 0;
        if (id && id == pressed) {
            if (id == 1 || id == 3) DestroyWindow(hwnd);
            else if (id == 2) OnGo(hwnd);
        } else InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_SETCURSOR: {
        POINT p = {};
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        if (Hit(p)) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    }
    case WM_NCHITTEST: {
        POINT p = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        if (p.y < 80 && !PtInRect(&s_ui.rcClose, p)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hwnd); return 0; }
        break;
    case WM_KANTU_STATUS: {
        std::wstring* p = (std::wstring*)lp;
        if (p) {
            s_ui.phase = (int)wp;
            s_ui.status = *p;
            delete p;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_KANTU_DONE: {
        std::wstring* p = (std::wstring*)lp;
        const std::wstring err = p ? *p : L"";
        delete p;
        if (wp != 0) {
            s_ui.phase = 4;
            s_ui.status = L"已启动安装程序，按提示完成安装即可";
            InterlockedExchange(&s_dlPct, 100);
        } else if (err == L"__CANCEL__") {
            s_ui.phase = 3;
            s_ui.status = L"已暂停，进度已保留，点击「继续下载」从断点续传";
        } else {
            s_ui.phase = 5;
            s_ui.status = err.empty() ? L"下载失败，请检查网络后重试" : err;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        InterlockedExchange(&s_dlCancel, 1);
        if (s_ui.fTitle)   DeleteObject(s_ui.fTitle);
        if (s_ui.fText)    DeleteObject(s_ui.fText);
        if (s_ui.fSmall)   DeleteObject(s_ui.fSmall);
        if (s_ui.fBtn)     DeleteObject(s_ui.fBtn);
        if (s_ui.fBtnBold) DeleteObject(s_ui.fBtnBold);
        s_ui.fTitle = s_ui.fText = s_ui.fSmall = s_ui.fBtn = s_ui.fBtnBold = nullptr;
        s_ui.hwnd = nullptr;
        InterlockedExchange(&s_dlgBusy, 0);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static DWORD WINAPI DlgThread(LPVOID)
{
    WNDCLASSEXW wc = { sizeof(wc) };
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);

    POINT pt = {};
    GetCursorPos(&pt);
    HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    GetMonitorInfoW(mon, &mi);
    const int x = mi.rcWork.left + ((mi.rcWork.right - mi.rcWork.left) - kW) / 2;
    const int y = mi.rcWork.top + ((mi.rcWork.bottom - mi.rcWork.top) - kH) / 2;

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, kClass, L"全能看图王",
                             WS_POPUP, x, y, kW, kH, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!h) {
        InterlockedExchange(&s_dlgBusy, 0);
        return 0;
    }
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(h);
    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

void ShowPrompt(const std::wstring& path)
{
    HWND ex = FindWindowW(kClass, nullptr);
    if (ex) { SetForegroundWindow(ex); return; }
    if (InterlockedCompareExchange(&s_dlgBusy, 1, 0) != 0) return;
    const size_t pos = path.find_last_of(L"\\/");
    s_ui.fileName = (pos == std::wstring::npos) ? path : path.substr(pos + 1);
    s_ui.phase = 0;
    s_ui.status.clear();
    s_ui.hover = s_ui.press = 0;
    s_ui.tracking = false;
    s_ui.lastTick = 0;
    s_ui.lastDone = 0;
    s_ui.speedKB = 0;
    HANDLE th = CreateThread(nullptr, 0, DlgThread, nullptr, 0, nullptr);
    if (th) CloseHandle(th);
    else InterlockedExchange(&s_dlgBusy, 0);
}

}  // namespace kantu
