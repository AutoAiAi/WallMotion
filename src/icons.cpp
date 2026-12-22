#include "icons.h"
#include "renderer.h"
#include "config.h"
#include "macbar.h"
#include "kantu.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <cstdarg>
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>
#include <set>
#include <mutex>

static inline float ClampF(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }


static bool IsNamespacePath(const std::wstring& p)
{
    return p.size() > 2 && p[0] == L':' && p[1] == L':';
}

// 路径 → PIDL：命名空间项走 SHParseDisplayName，普通文件走 ILCreateFromPath
static PIDLIST_ABSOLUTE PidlOfPath(const std::wstring& p)
{
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (IsNamespacePath(p)) {
        if (FAILED(SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr))) pidl = nullptr;
    } else {
        pidl = ILCreateFromPathW(p.c_str());
    }
    return pidl;
}

// 打开一个路径（命名空间项用 IDList 调用，普通文件直接 ShellExecute）
static bool ShellOpenPath(const std::wstring& path)
{
    if (path.empty()) return false;
    // 关键：我们自己的窗口都是 WS_EX_NOACTIVATE，本进程永远拿不到「前台权限」，
    // 由我们 ShellExecute 起来的程序就抢不到前台——用户看到的就是「窗口开了可是点不动」。
    // 启动前把前台权限让出去，让被启动的程序自己能把窗口抬到最前（等价于从桌面双击打开）。
    AllowSetForegroundWindow(ASFW_ANY);
    SHELLEXECUTEINFOW sei = { sizeof(sei) };
    sei.fMask  = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.nShow  = SW_SHOWNORMAL;
    if (IsNamespacePath(path)) {
        PIDLIST_ABSOLUTE pidl = PidlOfPath(path);
        if (!pidl) return false;
        sei.fMask |= SEE_MASK_INVOKEIDLIST;
        sei.lpIDList = pidl;
        const BOOL ok = ShellExecuteExW(&sei);
        CoTaskMemFree(pidl);
        return ok != FALSE;
    } else {
        sei.lpFile = path.c_str();
        return ShellExecuteExW(&sei) != FALSE;
    }
}

static std::wstring ExePathOf(HWND hwnd);        // 定义在后文

static std::wstring LowerStr(std::wstring s)
{
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

// .lnk → 目标 exe（拿不到就返回空串）
static std::wstring ShortcutTargetExe(const std::wstring& lnk)
{
    std::wstring out;
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl))) return out;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH] = {};
            if (SUCCEEDED(sl->GetPath(buf, MAX_PATH, nullptr, SLGP_UNCPRIORITY)) && buf[0])
                out = buf;
        }
        pf->Release();
    }
    sl->Release();
    return out;
}

// 按 exe 找「最像主窗口」的窗口（包括已经被关到托盘、IsWindowVisible=false 的那个）。
// 关到托盘的窗口从外面 ShellExecute 再启动，只会得到程序自己的单实例转发，
// 窗口该不显示还是不显示——用户看到的就是「点了没反应/只出来一个壳」。
static HWND MainWindowOfExe(const std::wstring& exeLower)
{
    struct Ctx { const std::wstring* exe; HWND best; int score; } ctx{ &exeLower, nullptr, -1 };
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        Ctx* c = (Ctx*)p;
        if (!IsWindow(h)) return TRUE;
        if (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) return TRUE;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) return TRUE;
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
            !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"IME") ||
            !wcscmp(cls, L"MSCTFIME UI")) return TRUE;
        if (LowerStr(ExePathOf(h)) != *c->exe) return TRUE;
        // 没有标题、或者尺寸很小的窗口多半是后台辅助窗（msedge 的 crashpad 监视窗、输入法、
        // 电源消息窗……）。以前 Edge 完全退出后还留着一堆后台进程，这里挑中了 crashpad 那个
        // 136x39 的隐藏窗当成「Edge 主窗口」去唤起——结果 Edge 永远打不开。
        if (GetWindowTextLengthW(h) <= 0) return TRUE;
        RECT r = {};
        GetWindowRect(h, &r);
        const int ww = r.right - r.left, hh = r.bottom - r.top;
        if (ww < 200 || hh < 120) return TRUE;
        int score = ww * hh;
        if (GetWindowTextLengthW(h) > 0) score += 1000000;    // 有标题的更可能是主窗口
        if (IsWindowVisible(h))          score += 4000000;
        if (score > c->score) { c->score = score; c->best = h; }
        return TRUE;
    }, (LPARAM)&ctx);
    return ctx.best;
}

// 点 Dock / 图标打开一个「程序」时：已经在跑就直接把它叫出来，不再交给 ShellExecute。
// 只有确实没在跑才真的启动（等价于桌面双击）。
static HWND RunningWindowOfPath(const std::wstring& path)
{
    const std::wstring low = LowerStr(path);
    std::wstring exe;
    if (low.size() > 4 && low.compare(low.size() - 4, 4, L".lnk") == 0) exe = ShortcutTargetExe(path);
    else if (low.size() > 4 && low.compare(low.size() - 4, 4, L".exe") == 0) exe = path;
    else return nullptr;
    if (exe.empty()) return nullptr;
    return MainWindowOfExe(LowerStr(exe));
}

// 图片文件打不开：弹出「全能看图王」下载提示窗（软件内多线路加速下载 + 断点续传）
static void OfferKantuForImage(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return;
    std::wstring ext = path.substr(dot + 1);
    for (auto& c : ext) c = (wchar_t)towlower(c);
    static const wchar_t* kImgExts[] = {
        L"png", L"jpg", L"jpeg", L"jfif", L"bmp", L"gif", L"tif", L"tiff", L"webp",
        L"heic", L"heif", L"avif", L"jxl", L"ico", L"psd", L"psb", L"svg", L"cdr",
        L"ai", L"eps", L"pdf", L"raw", L"cr2", L"cr3", L"nef", L"arw", L"dng",
        L"orf", L"raf", L"rw2", L"pef", L"srw", L"x3f"
    };
    bool isImg = false;
    for (const wchar_t* e : kImgExts) if (ext == e) { isImg = true; break; }
    if (!isImg) return;
    kantu::ShowPrompt(path);
}

static void ActivateWindowAsync(HWND h);      // 定义在后文（唤醒运行中的程序）

// ---- 后台启动线程：打开软件 / 文件可能阻塞数秒（壳扩展、DDE、慢启动程序、失败弹框），
// 绝不能在渲染主线程里同步调用 ShellExecuteEx，否则整个桌面壁纸、Dock、图标都会「假死」。
// 点击图标只入队，真正的 ShellExecuteEx 由这个串行工作线程执行。
namespace {
struct LaunchJob {
    std::wstring path;    // 要打开的文件 / 快捷方式，或者「用哪个程序打开」
    std::wstring args;    // 非空 = 用 path 指向的程序打开这些参数（拖到软件上打开）
};
std::mutex g_launchMu;
std::vector<LaunchJob> g_launchQ;
HANDLE g_launchEv = nullptr;

DWORD WINAPI LaunchWorker(LPVOID)
{
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    for (;;) {
        LaunchJob job;
        {
            std::lock_guard<std::mutex> lk(g_launchMu);
            if (!g_launchQ.empty()) {
                job = g_launchQ.front();
                g_launchQ.erase(g_launchQ.begin());
            }
        }
        if (job.path.empty()) {
            WaitForSingleObject(g_launchEv, INFINITE);
            continue;
        }
        if (!job.args.empty()) {
            // 用指定软件打开文件（拖到软件图标 / 软件窗口上松手）：等价于 Windows 桌面把文件拖给该程序
            AllowSetForegroundWindow(ASFW_ANY);
            SHELLEXECUTEINFOW sei = { sizeof(sei) };
            sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            sei.lpVerb = L"open";
            sei.lpFile = job.path.c_str();
            sei.lpParameters = job.args.c_str();
            sei.nShow = SW_SHOWNORMAL;
            ShellExecuteExW(&sei);
            continue;
        }
        // 程序已经在跑：直接把它的窗口叫出来（关到托盘的也能叫醒）。
        // 交给 ShellExecute 只会被单实例转发吃掉，出来一个点不动的壳。
        HWND running = RunningWindowOfPath(job.path);
        if (running) { ActivateWindowAsync(running); continue; }
        if (!ShellOpenPath(job.path)) OfferKantuForImage(job.path);
    }
    CoUninitialize();
    return 0;
}

// 调用方需持有 g_launchMu
bool EnsureLaunchWorkerLocked()
{
    if (g_launchEv) return true;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ev) return false;
    HANDLE th = CreateThread(nullptr, 0, LaunchWorker, nullptr, 0, nullptr);
    if (!th) { CloseHandle(ev); return false; }
    CloseHandle(th);
    g_launchEv = ev;
    return true;
}

void EnqueueLaunchLocked(const std::wstring& path, const std::wstring& args)
{
    if (path.empty()) return;
    if (!EnsureLaunchWorkerLocked()) return;
    if (g_launchQ.size() >= 16) return;
    g_launchQ.push_back(LaunchJob{ path, args });
    SetEvent(g_launchEv);
}

void EnqueueOpenAsync(const std::wstring& path)
{
    std::lock_guard<std::mutex> lk(g_launchMu);
    EnqueueLaunchLocked(path, std::wstring());
}
} // namespace

// 用指定软件打开一组文件（拖到软件图标 / 软件窗口上松手）：后台线程执行，不阻塞桌面渲染
void EnqueueOpenFilesAsync(const std::wstring& app, const std::vector<std::wstring>& files)
{
    if (app.empty() || files.empty()) return;
    std::wstring args;
    for (const auto& f : files) {
        if (f.empty()) continue;
        if (!args.empty()) args += L' ';
        args += L'"';
        args += f;
        args += L'"';
    }
    if (args.empty()) return;
    std::lock_guard<std::mutex> lk(g_launchMu);
    EnqueueLaunchLocked(app, args);
}

// 单行省略号：避免长文件名换行把格子挤乱
static std::wstring Ellipsize(const std::wstring& s, int fontPx, int maxW)
{
    if (s.empty()) return s;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);

    LOGFONTW lf = {};
    lf.lfHeight  = -fontPx;
    lf.lfWeight  = FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    lstrcpynW(lf.lfFaceName, L"Microsoft YaHei UI", LF_FACESIZE);
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ old = SelectObject(dc, font);

    SIZE sz = {};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    std::wstring out = s;
    if (sz.cx > maxW) {
        while (!out.empty()) {
            out.pop_back();
            const std::wstring probe = out + L"…";
            GetTextExtentPoint32W(dc, probe.c_str(), (int)probe.size(), &sz);
            if (sz.cx <= maxW) { out = probe; break; }
        }
    }

    SelectObject(dc, old);
    DeleteObject(font);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return out;
}

// ---------------------------------------------------------------- 图标贴图

// 回收站 CLSID（::{645ff040-5081-101b-9f08-00aa002f954e}）用 IShellItemImageFactory
// 取到的是固定「满」图标，清空后不会变。这里改用 explorer 自己用的 IExtractIcon：
// 它返回的 iIcon 是 imageres.dll 资源 ID，满=-54、空=-55（实测 2026-12-21），随回收站状态动态变化。
// 成功时置 *handled=true 并返回该 HICON；否则返回 nullptr 交给通用路径。
static HICON RecycleBinDynamicIcon(const std::wstring& path, bool* handled)
{
    *handled = false;
    if (path.find(L"645ff040-5081-101b-9f08-00aa002f954e") == std::wstring::npos)
        return nullptr;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (FAILED(SHParseDisplayName(path.c_str(), nullptr, &pidl, 0, nullptr)) || !pidl)
        return nullptr;
    IShellFolder* desk = nullptr;
    HICON icon = nullptr;
    if (SUCCEEDED(SHGetDesktopFolder(&desk)) && desk) {
        PCUITEMID_CHILD rel = ILFindLastID(pidl);
        IExtractIconW* ei = nullptr;
        if (SUCCEEDED(desk->GetUIObjectOf(nullptr, 1, &rel, IID_IExtractIconW, nullptr,
                                          (void**)&ei)) && ei) {
            wchar_t file[MAX_PATH] = {};
            int idx = 0;
            UINT flags = 0;
            if (SUCCEEDED(ei->GetIconLocation(GIL_FORSHELL, file, MAX_PATH, &idx, &flags))) {
                // idx<0 表示资源 ID（回收站满=-54、空=-55，对应 imageres.dll 的 54/55 号资源）。
                // 必须用 LoadImage(MAKEINTRESOURCE(-idx))；ExtractIconEx 的下标不是资源 ID，会取错图标。
                if (idx < 0) {
                    wchar_t img[MAX_PATH] = {};
                    GetSystemDirectoryW(img, MAX_PATH);
                    wcscat_s(img, MAX_PATH, L"\\imageres.dll");
                    HMODULE mod = LoadLibraryW(img);
                    if (mod) {
                        icon = (HICON)LoadImageW(mod, MAKEINTRESOURCEW(-idx), IMAGE_ICON,
                                                48, 48, LR_DEFAULTCOLOR);
                        // 不 FreeLibrary：HICON 已复制资源，模块保持加载仅供本进程图标缓存使用
                    }
                    if (!icon) {
                        SHFILEINFOW sfi = {};
                        if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi),
                                           SHGFI_ICON | SHGFI_PIDL | SHGFI_LARGEICON))
                            icon = sfi.hIcon;
                    }
                } else {
                    SHFILEINFOW sfi = {};
                    if (SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi),
                                       SHGFI_ICON | SHGFI_PIDL | SHGFI_LARGEICON))
                        icon = sfi.hIcon;
                }
                *handled = (icon != nullptr);
            }
            ei->Release();
        }
        desk->Release();
    }
    CoTaskMemFree(pidl);
    return icon;
}

static bool IconToTexture(ID3D11Device* dev, const std::wstring& path,
                          ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
                          int* outW, int* outH)
{
    if (!dev || path.empty()) return false;

    HBITMAP hbm = nullptr;
    bool rbHandled = false;
    HICON rbIcon = RecycleBinDynamicIcon(path, &rbHandled);
    if (rbHandled && rbIcon) {
        // HICON → 32bpp DIB section，复用下面的 GetDIBits 流程
        ICONINFO ii = {};
        if (GetIconInfo(rbIcon, &ii) && ii.hbmColor) {
            BITMAP bm = {};
            GetObjectW(ii.hbmColor, sizeof(bm), &bm);
            HDC dc = GetDC(nullptr);
            BITMAPINFO bmi = {};
            bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bmi.bmiHeader.biWidth = bm.bmWidth;
            bmi.bmiHeader.biHeight = -bm.bmHeight;
            bmi.bmiHeader.biPlanes = 1;
            bmi.bmiHeader.biBitCount = 32;
            bmi.bmiHeader.biCompression = BI_RGB;
            void* bits = nullptr;
            hbm = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
            if (hbm) {
                HDC mem = CreateCompatibleDC(dc);
                HGDIOBJ old = SelectObject(mem, hbm);
                DrawIconEx(mem, 0, 0, rbIcon, bm.bmWidth, bm.bmHeight, 0, nullptr, DI_NORMAL);
                SelectObject(mem, old);
                DeleteDC(mem);
            }
            ReleaseDC(nullptr, dc);
            DeleteObject(ii.hbmColor);
            if (ii.hbmMask) DeleteObject(ii.hbmMask);
        }
        DestroyIcon(rbIcon);
    }

    // 回收站动态图标已取到就不要再走 factory —— factory 对 CLSID 固定返回「满」图标会覆盖掉空态
    if (!hbm) {
        IShellItemImageFactory* factory = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                                  IID_PPV_ARGS(&factory))) && factory) {
            // 图片文件优先出缩略图（THUMBNAILONLY），失败再退回普通图标
            std::wstring low = path;
            for (wchar_t& c : low) c = (wchar_t)towlower(c);
            const size_t dot = low.find_last_of(L'.');
            const std::wstring ext = (dot == std::wstring::npos) ? L"" : low.substr(dot);
            bool tryThumb = (ext == L".png" || ext == L".jpg" || ext == L".jpeg" || ext == L".jfif" ||
                             ext == L".bmp" || ext == L".gif" || ext == L".webp" ||
                             ext == L".tif" || ext == L".tiff");
            if (tryThumb) {
                SIZE sz = { 128, 128 };
                if (FAILED(factory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hbm)))
                    hbm = nullptr;
            }
            if (!hbm) {
                SIZE sz = { 60, 60 };
                factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
            }
            factory->Release();
        }
    }
    if (!hbm) return false;

    BITMAP bm = {};
    if (!GetObjectW(hbm, sizeof(bm), &bm)) { DeleteObject(hbm); return false; }
    const int w = bm.bmWidth;
    const int h = bm.bmHeight > 0 ? bm.bmHeight : -bm.bmHeight;
    if (w <= 0 || h <= 0) { DeleteObject(hbm); return false; }

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = w;
    bmi.bmiHeader.biHeight      = -h;
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    std::vector<BYTE> buf((size_t)w * h * 4, 0);
    HDC dc = CreateCompatibleDC(nullptr);
    const int got = GetDIBits(dc, hbm, 0, (UINT)h, buf.data(), &bmi, DIB_RGB_COLORS);
    DeleteDC(dc);
    DeleteObject(hbm);
    if (got == 0) return false;

    // HBITMAP 是预乘 alpha 的 BGRA，这里还原成直通 alpha，配合普通 alpha 混合
    BYTE* p = buf.data();
    const size_t n = (size_t)w * h;
    for (size_t i = 0; i < n; ++i, p += 4) {
        const BYTE a = p[3];
        if (a == 0) { p[0] = p[1] = p[2] = 0; }
        else if (a != 255) {
            p[0] = (BYTE)std::min(255, p[0] * 255 / a);
            p[1] = (BYTE)std::min(255, p[1] * 255 / a);
            p[2] = (BYTE)std::min(255, p[2] * 255 / a);
        }
    }

    D3D11_TEXTURE2D_DESC td = {};
    td.Width = (UINT)w; td.Height = (UINT)h;
    td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem = buf.data();
    init.SysMemPitch = (UINT)w * 4;

    if (FAILED(dev->CreateTexture2D(&td, &init, outTex))) return false;

    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format = td.Format;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (FAILED(dev->CreateShaderResourceView(*outTex, &sd, outSrv))) {
        (*outTex)->Release();
        *outTex = nullptr;
        return false;
    }
    *outW = w; *outH = h;
    return true;
}

// ---------------------------------------------------------------- 配置存档

std::wstring DesktopIcons::IniPath() const
{
    return UserCfgFile(L"icons.ini");
}

static std::wstring Utf8ToWide(const char* s, int len)
{
    if (!s || len <= 0) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, &out[0], n);
    return out;
}


void DesktopIcons::LoadMap(ID3D11Device* /*dev*/)
{
    m_dockSaved.clear();      // 重新读盘：避免多次 Refresh 累积重复项
    m_sbPosSet = false;       // 搜索框自定义位置：以文件为准，没有则回默认
    m_sbDrag = false;
    FILE* f = _wfopen(IniPath().c_str(), L"rb");
    if (!f) return;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        if (s.rfind("@dock|", 0) == 0) {
            m_dockOn = (s.size() > 6 && s[6] == '1');
            continue;
        }
        if (s.rfind("@dockcustom|", 0) == 0) {
            m_dockCustom = (s.size() > 12 && s[12] == '1');
            continue;
        }
        if (s.rfind("@dockitem|", 0) == 0) {
            const std::wstring p = Utf8ToWide(s.c_str() + 10, (int)(s.size() - 10));
            if (!p.empty() && m_dockSaved.size() < 32) m_dockSaved.push_back(p);
            continue;
        }
        if (s.rfind("@searchbox|", 0) == 0) {
            m_searchBox = (s.size() > 11 && s[11] == '1');
            continue;
        }
        if (s.rfind("@searchboxpos|", 0) == 0) {
            float fx = 0.0f, fy = 0.0f;
            if (sscanf_s(s.c_str() + 14, "%f|%f", &fx, &fy) == 2) {
                m_sbPosSet = true;
                m_sbX = ClampF(fx, 0.0f, 1.0f) * (float)m_screenW;
                m_sbY = ClampF(fy, 0.0f, 1.0f) * (float)m_screenH;
            }
            continue;
        }
        if (s.rfind("@searchboxsize|", 0) == 0) {
            float sw = 0.0f, sh = 0.0f;
            if (sscanf_s(s.c_str() + 15, "%f|%f", &sw, &sh) == 2 && sw > 0.0f && sh > 0.0f) {
                m_sbW = ClampF(sw, 160.0f, 720.0f);
                m_sbH = ClampF(sh, 30.0f, 90.0f);
            }
            continue;
        }
    }
    fclose(f);
}

void DesktopIcons::SaveMap() const
{
    FILE* f = _wfopen(IniPath().c_str(), L"wb");
    if (!f) return;
    fprintf(f, "@searchbox|%d\n", m_searchBox ? 1 : 0);
    if (m_sbPosSet && m_screenW > 0 && m_screenH > 0)
        fprintf(f, "@searchboxpos|%.6f|%.6f\n", m_sbX / (float)m_screenW, m_sbY / (float)m_screenH);
    if (m_sbW > 0.0f && m_sbH > 0.0f)
        fprintf(f, "@searchboxsize|%.1f|%.1f\n", m_sbW, m_sbH);
    fprintf(f, "@dock|%d\n", m_dockOn ? 1 : 0);
    fprintf(f, "@dockcustom|%d\n", m_dockCustom ? 1 : 0);
    for (const auto& p : m_dockSaved) {
        char pathU[1024] = {};
        WideCharToMultiByte(CP_UTF8, 0, p.c_str(), -1, pathU, sizeof(pathU), nullptr, nullptr);
        fprintf(f, "@dockitem|%s\n", pathU);
    }
    fclose(f);
}

// ---------------------------------------------------------------- 枚举桌面图标（供 Dock / Launchpad 使用）

bool DesktopIcons::RefreshBegin(ID3D11Device* dev, int screenW, int screenH)
{
    Release();
    m_dev = dev;
    m_screenW = screenW;
    m_screenH = screenH;
    m_seen = m_textured = 0;
    m_texCursor = 0;
    LoadMap(dev);

    IShellFolder* desk = nullptr;
    if (FAILED(SHGetDesktopFolder(&desk)) || !desk) return false;

    IEnumIDList* en = nullptr;
    if (FAILED(desk->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &en)) || !en) {
        desk->Release();
        return false;
    }

    std::set<std::wstring> seenPath, seenName;
    auto norm = [](std::wstring s) {
        for (wchar_t& c : s) c = (wchar_t)towlower(c);
        while (!s.empty() && s.back() == L'\\') s.pop_back();
        return s;
    };

    auto knownPath = [](REFKNOWNFOLDERID id) -> std::wstring {
        PWSTR p = nullptr;
        std::wstring out;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) { out = p; CoTaskMemFree(p); }
        return out;
    };
    std::wstring roots[2] = { norm(knownPath(FOLDERID_Desktop)),
                              norm(knownPath(FOLDERID_PublicDesktop)) };
    const std::wstring profileDir = norm(knownPath(FOLDERID_Profile));
    auto onRealDesktop = [&](const std::wstring& p) -> bool {
        for (const std::wstring& root : roots) {
            if (root.empty() || p.size() <= root.size()) continue;
            if (p.compare(0, root.size(), root) == 0 && p[root.size()] == L'\\') return true;
        }
        return false;
    };
    auto nsOnDesktop = [&](const std::wstring& p) -> bool {
        if (!profileDir.empty() && p == profileDir) {
            HKEY k = nullptr;
            DWORD val = 0, sz = sizeof(val), type = 0;
            const wchar_t* sub = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\"
                                 L"HideDesktopIcons\\NewStartPanel";
            if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
                const LSTATUS st = RegQueryValueExW(k, L"{59031a47-3f72-44a7-89c5-5595fe6b30ee}", nullptr, &type, (LPBYTE)&val, &sz);
                RegCloseKey(k);
                if (st == ERROR_SUCCESS && type == REG_DWORD && val == 1) return false;
            }
            return true;
        }
        if (!IsNamespacePath(p)) return false;
        static const wchar_t* ids[] = {
            L"{20d04fe0-3aea-1069-a2d8-08002b30309d}",   // 此电脑
            L"{645ff040-5081-101b-9f08-00aa002f954e}",   // 回收站
            L"{f02c1a0d-be21-4350-88b0-7367fc96ef3c}",   // 网络
            L"{5399e694-6ce5-4d6c-8fce-1d8870fdcba0}",   // 控制面板
            L"{59031a47-3f72-44a7-89c5-5595fe6b30ee}",   // 用户文件夹
        };
        std::wstring low = p;
        for (wchar_t& c : low) c = (wchar_t)towlower(c);
        for (const wchar_t* id : ids) {
            if (low.find(id) == std::wstring::npos) continue;
            HKEY k = nullptr;
            DWORD val = 0, sz = sizeof(val), type = 0;
            const wchar_t* sub = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\"
                                 L"HideDesktopIcons\\NewStartPanel";
            if (RegOpenKeyExW(HKEY_CURRENT_USER, sub, 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
                const LSTATUS st = RegQueryValueExW(k, id, nullptr, &type, (LPBYTE)&val, &sz);
                RegCloseKey(k);
                if (st == ERROR_SUCCESS && type == REG_DWORD && val == 1) return false;
            }
            return true;
        }
        return false;
    };

    ITEMIDLIST* pidl = nullptr;
    while (en->Next(1, &pidl, nullptr) == S_OK) {
        if (pidl) {
            wchar_t nameBuf[260] = {}, pathBuf[1024] = {};
            STRRET str = {};
            const bool okName = SUCCEEDED(desk->GetDisplayNameOf(pidl, SHGDN_NORMAL, &str)) &&
                                SUCCEEDED(StrRetToBufW(&str, pidl, nameBuf, 260));
            const bool okPath = SUCCEEDED(desk->GetDisplayNameOf(pidl, SHGDN_FORPARSING, &str)) &&
                                SUCCEEDED(StrRetToBufW(&str, pidl, pathBuf, 1024));
            if (okName && okPath && pathBuf[0]) {
                const std::wstring np = norm(pathBuf), nn = norm(nameBuf);
                if (onRealDesktop(np) || nsOnDesktop(np)) {
                    if (seenPath.insert(np).second && seenName.insert(nn).second) {
                        ++m_seen;
                        DeskIcon item;
                        item.name = nameBuf;
                        item.path = pathBuf;
                        m_items.push_back(std::move(item));
                    }
                }
            }
            CoTaskMemFree(pidl);
        }
    }
    en->Release();
    desk->Release();

    ScanApps();               // 本机已安装软件（开始菜单）→ Dock / Launchpad

    if (dev && !m_lpSearch.srv)
        m_lpSearch.Build(dev, L"搜索", 15, 120, 0, 0.80f, 0.82f, 0.86f, false, false);
    if (dev && !m_lpEmpty.srv)
        m_lpEmpty.Build(dev, L"没有找到匹配的应用", 16, 260, 0, 0.78f, 0.82f, 0.90f, false, false);
    if (dev && !m_sbText.srv)
        m_sbText.Build(dev, L"搜索本地文件或云文件", 15, 260, 0, 0.88f, 0.93f, 1.0f, false, false);
    if (dev && !m_sbHint.srv)
        m_sbHint.Build(dev, L"Ctrl+Alt+F", 12, 120, 0, 0.62f, 0.72f, 0.86f, false, false);
    m_lpTextDirty = true;
    return !m_items.empty();
}



// ---------------------------------------------------------------- 本机已安装软件

// 用户眼里的「本机所有软件」就是开始菜单里的快捷方式（全局 + 当前用户）。
// 桌面上的程序 / 快捷方式也会补进来，按名字排序后整排交给 Dock。
static bool IsJunkShortcut(const std::wstring& name)
{
    if (name.empty()) return true;
    std::wstring low = name;
    for (wchar_t& c : low) c = (wchar_t)towlower(c);
    static const wchar_t* bad[] = {
        L"uninstall", L"卸载", L"readme", L"read me", L"说明", L"帮助", L"help",
        L"license", L"许可", L"changelog", L"更新日志", L"网站", L"官网",
        L"website", L"release notes", L"文档", L"manual"
    };
    for (const wchar_t* b : bad)
        if (low.find(b) != std::wstring::npos) return true;
    return false;
}

void DesktopIcons::ScanApps()
{
    m_apps.clear();

    std::vector<std::wstring> roots;
    auto addRoot = [&](REFKNOWNFOLDERID id) {
        PWSTR p = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
            roots.push_back(p);
            CoTaskMemFree(p);
        }
    };
    addRoot(FOLDERID_CommonPrograms);   // C:\ProgramData\...\Start Menu\Programs
    addRoot(FOLDERID_Programs);         // %APPDATA%\...\Start Menu\Programs

    std::set<std::wstring> seenName;
    std::vector<DeskIcon> found;

    // 递归找 .lnk（开始菜单一般只有两三层）
    std::function<void(const std::wstring&, int)> walk = [&](const std::wstring& dir, int depth) {
        if (depth > 4) return;
        WIN32_FIND_DATAW fd = {};
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            const std::wstring full = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                walk(full, depth + 1);
                continue;
            }
            const size_t dot = full.find_last_of(L'.');
            if (dot == std::wstring::npos) continue;
            std::wstring ext = full.substr(dot + 1);
            for (wchar_t& c : ext) c = (wchar_t)towlower(c);
            if (ext != L"lnk") continue;

            std::wstring name = fd.cFileName;
            const size_t d2 = name.find_last_of(L'.');
            if (d2 != std::wstring::npos) name = name.substr(0, d2);
            if (IsJunkShortcut(name)) continue;

            std::wstring low = name;
            for (wchar_t& c : low) c = (wchar_t)towlower(c);
            if (!seenName.insert(low).second) continue;

            DeskIcon app;
            app.name = name;
            app.path = full;
            app.cat  = L"程序";
            found.push_back(std::move(app));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    for (const auto& r : roots) walk(r, 0);

    std::sort(found.begin(), found.end(),
              [](const DeskIcon& a, const DeskIcon& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    m_apps.swap(found);
}

// 每帧补几张图标位图：单张约 5~10ms（Shell 提取 + 文字贴图），
// 用时间预算控制，保证每帧最多占用 budgetMs，菜单栏/Dock/动画仍然流畅。
void DesktopIcons::TextureStep(ID3D11Device* dev, int budgetMs)
{
    if (!dev || !Pending()) return;
    const DWORD t0 = GetTickCount();
    do {
        if (m_texCursor < (int)m_items.size()) {
            DeskIcon& item = m_items[m_texCursor];
            if (IconToTexture(dev, item.path, &item.tex, &item.srv, &item.imgW, &item.imgH)) {
                ++m_textured;
                const std::wstring cap = Ellipsize(item.name, 12, m_cellW - 12);
                item.label.Build(dev, cap.c_str(), 12, m_cellW - 12, 0,
                                 1.0f, 1.0f, 1.0f, false, true);
                item.labelShadow.Build(dev, cap.c_str(), 12, m_cellW - 12, 0,
                                       0.0f, 0.0f, 0.0f, false, true);
            }
        } else {
            const int a = m_texCursor - (int)m_items.size();      // 本机软件图标 + 名字
            DeskIcon& app = m_apps[(size_t)a];
            if (IconToTexture(dev, app.path, &app.tex, &app.srv, &app.imgW, &app.imgH)) {
                const std::wstring cap = Ellipsize(app.name, 14, 128);
                app.label.Build(dev, cap.c_str(), 13, 128, 0, 1.0f, 1.0f, 1.0f, false, true);
                app.labelShadow.Build(dev, cap.c_str(), 13, 128, 0, 0.0f, 0.0f, 0.0f, false, true);
            }
        }
        ++m_texCursor;
    } while (Pending() && (int)(GetTickCount() - t0) < budgetMs);
}

// 一次性全量刷新（菜单「重新扫描」等场景用）
bool DesktopIcons::Refresh(ID3D11Device* dev, int screenW, int screenH)
{
    const bool ok = RefreshBegin(dev, screenW, screenH);
    while (Pending()) TextureStep(dev, 8);
    return ok;
}

void DesktopIcons::ReleaseItem(DeskIcon& it)
{
    it.label.Release();
    it.labelShadow.Release();
    if (it.srv) { it.srv->Release(); it.srv = nullptr; }
    if (it.tex) { it.tex->Release(); it.tex = nullptr; }
}

void DesktopIcons::Release()
{
    for (auto& it : m_items) ReleaseItem(it);
    m_items.clear();
    for (auto& ap : m_apps) {
        if (ap.srv) { ap.srv->Release(); ap.srv = nullptr; }
        if (ap.tex) { ap.tex->Release(); ap.tex = nullptr; }
    }
    m_apps.clear();
    m_texCursor = 0;
    ReleaseRunning();
    m_lpSearch.Release();
    m_lpQueryText.Release();
    m_lpEmpty.Release();
    m_sbText.Release();
    m_sbHint.Release();
    m_lpView.clear();
    m_lpQuery.clear();
    m_lpTextDirty = true;
}

void DesktopIcons::GetWorkArea(float& L, float& T, float& W, float& H) const
{
    L = 0.0f; T = 0.0f; W = (float)m_screenW; H = (float)m_screenH;
    RECT wa = {};
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0) && wa.right > wa.left && wa.bottom > wa.top) {
        L = (float)wa.left;
        T = (float)wa.top;
        W = (float)(wa.right - wa.left);
        H = (float)(wa.bottom - wa.top);
    }
    if (W < 200.0f || H < 200.0f) { L = 0.0f; T = 0.0f; W = (float)m_screenW; H = (float)m_screenH; }
}


void DesktopIcons::SetDockOn(bool on) { m_dockOn = on; SaveMap(); }

// ---------------------------------------------------------------- 运行中的软件（Dock 实时图标）
void DesktopIcons::ReleaseRunning()
{
    for (auto& a : m_running) {
        if (a.srv) { a.srv->Release(); a.srv = nullptr; }
        if (a.tex) { a.tex->Release(); a.tex = nullptr; }
    }
    m_running.clear();
}

// 取窗口对应的可执行文件图标：优先进程路径，退回窗口类
static std::wstring ExePathOf(HWND hwnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return std::wstring();
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return std::wstring();
    wchar_t path[MAX_PATH] = {};
    DWORD len = MAX_PATH;
    std::wstring out;
    if (QueryFullProcessImageNameW(h, 0, path, &len)) out = path;
    CloseHandle(h);
    return out;
}

// 只有 exe 自带图标资源才放进 Dock：kdeskcore.exe / openlist.exe 这类后台组件没有
// 内嵌图标，Shell 只会给「白页 + 蓝块」的通用占位图，放进 Dock 只是噪音。
static bool ExeHasOwnIcon(const std::wstring& exe)
{
    if (exe.empty()) return false;
    HICON big = nullptr, sm = nullptr;
    ExtractIconExW(exe.c_str(), 0, &big, &sm, 1);
    const bool ok = (big != nullptr || sm != nullptr);
    if (big) DestroyIcon(big);
    if (sm) DestroyIcon(sm);
    return ok;
}

void DesktopIcons::RefreshRunningApps(ID3D11Device* dev)
{
    if (!dev || !m_dockOn) return;
    const DWORD now = GetTickCount();
    // 首次启动跳过扫描：EnumWindows + 逐个提取运行程序图标（Shell API）在程序多时
    // 可达数百毫秒，若放在第一帧会阻塞壁纸首次呈现（表现为「启动后壁纸加载很慢」）。
    // 这里把首次扫描推迟到启动后约 2 秒，让壁纸先上屏。
    if (m_lastRunScan == 0) { m_lastRunScan = now; return; }
    if ((now - m_lastRunScan) < 2000) return;   // 2 秒刷新一次
    m_lastRunScan = now;

    ReleaseRunning();

    std::vector<HWND> wins;
    EnumWindows([](HWND h, LPARAM p) -> BOOL {
        if (!IsWindowVisible(h)) return TRUE;
        if (GetWindowTextLengthW(h) <= 0) return TRUE;
        HWND owner = GetWindow(h, GW_OWNER);
        if (owner && IsWindowVisible(owner)) return TRUE;         // 跳过工具/子窗口
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
            !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"DynamicWallpaperMacBar"))
            return TRUE;
        LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TOOLWINDOW) return TRUE;
        if (GetWindowLongPtrW(h, GWL_STYLE) & WS_CHILD) return TRUE;
        ((std::vector<HWND>*)p)->push_back(h);
        return TRUE;
    }, (LPARAM)&wins);

    const DWORD self = GetCurrentProcessId();
    std::set<std::wstring> seenExe;                 // 同一程序多窗口只显示一个
    for (HWND h : wins) {
        if ((int)m_running.size() >= 8) break;      // 最多 8 个，避免 Dock 过长
        const std::wstring exe = ExePathOf(h);
        DWORD pid = 0; GetWindowThreadProcessId(h, &pid);
        if (pid == self || exe.empty()) continue;
        std::wstring key = exe;
        for (wchar_t& c : key) c = (wchar_t)towlower(c);
        if (!seenExe.insert(key).second) continue;
        if (!ExeHasOwnIcon(exe)) continue;         // 无图标的后台组件不占 Dock 位置

        RunningApp a;
        a.hwnd = h;
        wchar_t title[256] = {};
        GetWindowTextW(h, title, 256);
        a.name = title;

        int w = 0, ht = 0;
        if (IconToTexture(dev, exe, &a.tex, &a.srv, &w, &ht)) m_running.push_back(a);
        else { if (a.tex) a.tex->Release(); if (a.srv) a.srv->Release(); }
    }
}

struct RunningActivateJob { HWND hwnd; };
static DWORD WINAPI RunningActivateWorker(LPVOID param)
{
    RunningActivateJob* j = (RunningActivateJob*)param;
    const HWND h = j->hwnd;
    delete j;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    // 切前台放在后台线程执行，主渲染循环不会被卡住（Dock 点运行中的软件不会「假死」）。
    // 唤起逻辑和顶部菜单栏通知区图标共用同一套（ShowWindowAsync+SC_RESTORE → 必要时点它自己的托盘图标），
    // 关到托盘的微信 / UU 都是这条路径叫醒的：能正常点、能关，也不会冒第二个登录窗。
    if (IsWindow(h)) {
        if (GetForegroundWindow() == h && !IsIconic(h)) ShowWindowAsync(h, SW_MINIMIZE);
        else macbar::ForceForeground(h);
    }
    CoUninitialize();
    return 0;
}

bool DesktopIcons::ActivateRunning(int slot)
{
    if (slot < 0 || slot >= (int)m_running.size()) return false;
    HWND h = m_running[(size_t)slot].hwnd;
    if (!IsWindow(h)) return false;
    ActivateWindowAsync(h);
    return true;
}

static void ActivateWindowAsync(HWND h)
{
    if (!h || !IsWindow(h)) return;
    RunningActivateJob* job = new RunningActivateJob{ h };
    HANDLE th = CreateThread(nullptr, 0, RunningActivateWorker, job, 0, nullptr);
    if (th) CloseHandle(th); else delete job;
}

void DesktopIcons::LayoutDock(int W, int H, std::vector<DockCell>& out)
{
    out.clear();
    m_dockX = m_dockY = m_dockW = m_dockH = 0.0f;
    if (!m_dockOn) return;

    const int kAppBase = -1000;      // 本机软件的单元格编号：-1000-k

    m_dock.clear();
    m_trash = -1;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        if (m_items[i].name.find(L"回收站") != std::wstring::npos ||
            m_items[i].name.find(L"Recycle") != std::wstring::npos) { m_trash = i; break; }
    }

    if (m_dockCustom) {
        // 用户拖动 / 删除 / 添加过：严格按保存的顺序，删掉的不会再自动补满
        for (const auto& p : m_dockSaved) {
            if ((int)m_dock.size() >= 150) break;
            int id = ItemByPath(p);
            if (id < 0) {
                const int a = AppByPath(p);          // 可能是本机软件（开始菜单快捷方式）
                if (a >= 0) id = kAppBase - a;
            }
            if (id < 0 || id == m_trash) continue;
            bool dup = false;
            for (int d : m_dock) if (d == id) { dup = true; break; }
            if (!dup) m_dock.push_back(id);
        }
    } else {
        // 默认收藏：桌面上的程序 / 快捷方式等（最多 10 个）
        for (int i = 0; i < (int)m_items.size() && (int)m_dock.size() < 10; ++i) {
            if (i == m_trash) continue;
            const std::wstring low = LowerStr(m_items[i].path);
            const bool appLike = low.size() > 4 && (low.compare(low.size() - 4, 4, L".lnk") == 0 ||
                                 low.compare(low.size() - 4, 4, L".exe") == 0 ||
                                 low.compare(low.size() - 4, 4, L".url") == 0);
            if (!appLike) continue;
            bool dup = false;
            for (int d : m_dock) if (d == i) dup = true;
            if (!dup) m_dock.push_back(i);
        }
    }

    float L = 0, T = 0, WW = (float)W, HH = (float)H;
    GetWorkArea(L, T, WW, HH);

    const int nr = (int)m_running.size();
    const int n  = 2 + (int)m_dock.size() + nr + (m_trash >= 0 ? 1 : 0);   // Launchpad + 互传 + 收藏
    const float sepRun   = (nr > 0) ? 20.0f : 0.0f;          // 收藏 / 运行中 分隔
    const float sepTrash = (m_trash >= 0) ? 20.0f : 0.0f;    // 运行中 / 回收站 分隔

    // 尺寸自适应：先按标准 56px 排一行；软件多到装不下就整体缩小，
    // 缩到 34px 还装不下就折成多行——总之「本机所有软件」都要能在 Dock 上看到。
    float cell = 66.0f, gap = 6.0f, padX = 14.0f, iconSz = 56.0f;
    const float availW = WW - 60.0f;
    const float seps   = sepRun + sepTrash;
    int cols = n, rows = 1;
    auto rowWidth = [&](int c) {
        return padX * 2.0f + c * cell + (c > 1 ? (c - 1) * gap : 0.0f) + seps;
    };
    if (rowWidth(n) > availW) {
        float k = (availW - seps - padX * 2.0f) / (n * cell + (n > 1 ? (n - 1) * gap : 0.0f));
        if (k > 1.0f) k = 1.0f;
        if (k < 0.52f) k = 0.52f;                            // 34px 左右，再小就认不出来了
        cell *= k; gap *= k; padX *= k; iconSz *= k;
        if (rowWidth(n) > availW) {
            cols = (int)((availW - padX * 2.0f + gap) / (cell + gap));
            if (cols < 1) cols = 1;
            rows = (n + cols - 1) / cols;
            if (rows > 6) rows = 6;
        }
    }

    m_dockIconSz = iconSz;
    m_dockCell = cell;
    m_dockGap = gap;
    m_dockPadX = padX;

    const float padY = 5.0f;
    const float shelfH = rows * cell + (rows - 1) * gap + padY * 2.0f;
    const float contentW = cols * cell + (cols > 1 ? (cols - 1) * gap : 0.0f);
    const float dockW = rows == 1 ? rowWidth(n) : padX * 2.0f + contentW;
    const float shelfY = T + HH - shelfH - 18.0f;
    const float x0 = L + (WW - dockW) * 0.5f;
    m_dockX = x0; m_dockY = shelfY; m_dockW = dockW; m_dockH = shelfH;

    // 单元格顺序：Launchpad → 文件互传 → 收藏（本机软件 / 桌面程序）→ 运行中 → 回收站
    std::vector<int> ids;
    ids.push_back(-2);
    ids.push_back(-5);
    for (int d : m_dock) ids.push_back(d);
    for (int i = 0; i < nr; ++i) ids.push_back(-100 - i);
    if (m_trash >= 0) ids.push_back(m_trash);

    if (rows == 1) {
        float cx = x0 + padX + (cell - iconSz) * 0.5f;
        const float cy = shelfY + padY + (cell - iconSz) * 0.5f;
        for (size_t i = 0; i < ids.size(); ++i) {
            if (i == 2 + m_dock.size() && nr > 0)   cx += sepRun;     // 运行中之前
            if (m_trash >= 0 && ids[i] == m_trash)  cx += sepTrash;   // 回收站之前
            out.push_back({ ids[i], cx, cy, iconSz, iconSz });
            cx += cell + gap;
        }
    } else {
        const int limit = cols * rows;
        for (int i = 0; i < (int)ids.size() && i < limit; ++i) {
            const int r = i / cols, c = i % cols;
            const int inRow = std::min(cols, (int)ids.size() - r * cols);
            const float rowW = inRow * cell + (inRow > 1 ? (inRow - 1) * gap : 0.0f);
            const float rx = x0 + padX + (contentW - rowW) * 0.5f;
            out.push_back({ ids[i],
                            rx + c * (cell + gap) + (cell - iconSz) * 0.5f,
                            shelfY + padY + r * (cell + gap) + (cell - iconSz) * 0.5f,
                            iconSz, iconSz });
        }
    }
}

std::wstring DesktopIcons::CellPath(int id) const
{
    if (id <= -1000) {
        const int a = -1000 - id;
        if (a >= 0 && a < (int)m_apps.size()) return m_apps[(size_t)a].path;
        return std::wstring();
    }
    if (id >= 0 && id < (int)m_items.size()) return m_items[(size_t)id].path;
    return std::wstring();
}

std::wstring DesktopIcons::AppPath(int appIdx) const
{
    if (appIdx < 0 || appIdx >= (int)m_apps.size()) return std::wstring();
    return m_apps[(size_t)appIdx].path;
}

int DesktopIcons::AppByPath(const std::wstring& p) const
{
    if (p.empty()) return -1;
    for (int i = 0; i < (int)m_apps.size(); ++i)
        if (_wcsicmp(m_apps[(size_t)i].path.c_str(), p.c_str()) == 0) return i;
    return -1;
}

ID3D11ShaderResourceView* DesktopIcons::CellSrv(int id) const
{
    if (id <= -1000) {
        const int a = -1000 - id;
        if (a >= 0 && a < (int)m_apps.size()) return m_apps[(size_t)a].srv;
        return nullptr;
    }
    if (id >= 0 && id < (int)m_items.size()) return m_items[(size_t)id].srv;
    return nullptr;
}

void DesktopIcons::LaunchApp(int appIdx) const
{
    if (appIdx < 0 || appIdx >= (int)m_apps.size()) return;
    EnqueueOpenAsync(m_apps[(size_t)appIdx].path);
}


void DesktopIcons::DrawDock(Renderer& r, int screenW, int screenH)
{
    std::vector<DockCell> cells;
    LayoutDock(screenW, screenH, cells);
    if (cells.empty()) return;

    const float cr = 18.0f;

    // —— 现代 macOS Dock：柔和投影 + 深色毛玻璃圆角面板 + 上下高光边
    r.DrawShadow(m_dockX + 3.0f, m_dockY + 4.0f, m_dockW - 6.0f, m_dockH, cr + 2.0f, 16.0f, 0.34f);
    r.DrawRoundRect(m_dockX, m_dockY, m_dockW, m_dockH, cr,
                    0.34f, 0.35f, 0.38f, 0.56f, 0.22f, 0.23f, 0.26f, 0.60f,
                    1.0f, 1.0f, 1.0f, 1.0f, 0.30f);
    r.DrawRoundRect(m_dockX, m_dockY, m_dockW, m_dockH * 0.5f, cr,
                    1.0f, 1.0f, 1.0f, 0.10f, 1.0f, 1.0f, 1.0f, 0.0f);
    // 顶边高光 / 底边暗线
    r.DrawRect(m_dockX + cr, m_dockY, m_dockW - cr * 2.0f, 1.0f, 1.0f, 1.0f, 1.0f, 0.55f);
    r.DrawRect(m_dockX + cr, m_dockY + m_dockH - 1.0f, m_dockW - cr * 2.0f, 1.0f,
               0.0f, 0.0f, 0.0f, 0.30f);

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;

    const int nc = (int)cells.size() < 160 ? (int)cells.size() : 160;

    // 必须先确认鼠标真的落在 Dock 的竖直范围内（图标上探区域也算），
    // 否则鼠标在屏幕顶部时，只要 x 对齐某个图标，它就会莫名放大。
    const bool inDockBand = my >= m_dockY - 60.0f && my <= m_dockY + m_dockH + 8.0f;

    // —— 鼠标扫过时的放大动画：macOS 式「距离钟形波」+ 帧率无关的临界阻尼弹簧。
    // 不再只放大「正指着的那一个」：指针下方的图标最大，左右相邻图标跟着轻轻抬起，
    // 鼠标横扫过去是一条连续起伏的波浪，不会一格一格突然胀大/缩回、闪一下亮块。
    if (!m_dockAnimInit) {
        for (int i = 0; i < 160; ++i) { m_dockScale[i] = 1.0f; m_dockScaleVel[i] = 0.0f; }
        m_dockAnimInit = true;
    }
    LARGE_INTEGER qpc = {};
    QueryPerformanceCounter(&qpc);
    float dt = (m_dockAnimQpc > 0)
             ? (float)((double)(qpc.QuadPart - m_dockAnimQpc) / 1.0e7)
             : (1.0f / 60.0f);
    m_dockAnimQpc = qpc.QuadPart;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.05f)  dt = 0.05f;      // 切桌面回来等长帧，避免弹簧一步炸开

    // 竖直方向同样柔和淡出：鼠标从 Dock 上移走时，放大平滑收回而不是瞬间消失
    float dy = 0.0f;
    if (my < m_dockY) dy = m_dockY - my;
    else if (my > m_dockY + m_dockH) dy = my - (m_dockY + m_dockH);
    float vy = 1.0f - ClampF(dy / 72.0f, 0.0f, 1.0f);
    vy = vy * vy * (3.0f - 2.0f * vy);
    if (m_dockDragIdx >= 0) vy = 0.0f;         // 拖动中不放大任何图标，避免抖动

    const float kDockMaxScale = 1.60f;
    const float pitch = m_dockCell + m_dockGap;
    const float radius = pitch * 2.35f;        // 相邻一两格受牵引，再远保持原样
    const float kSpring = 320.0f;              // 刚度：约 0.18s 完成放大、0.25s 收回
    const float kDamp   = 2.0f * sqrtf(kSpring) * 0.92f;   // 接近临界阻尼，带一丝回弹但不晃

    for (int i = 0; i < nc; ++i) {
        const DockCell& c = cells[i];
        float target = 1.0f;
        if (vy > 0.001f) {
            const float d = fabsf(mx - (c.x + c.w * 0.5f));
            if (d < radius) {
                const float t = d / radius;
                const float bell = 0.5f + 0.5f * cosf(t * 3.14159265f);   // 中心 1 → 边缘 0
                target = 1.0f + (kDockMaxScale - 1.0f) * bell * bell * vy;
            }
        }
        float& s = m_dockScale[i];
        float& v = m_dockScaleVel[i];
        v += (kSpring * (target - s) - kDamp * v) * dt;
        s += v * dt;
        if (s < 1.0f) { s = 1.0f; if (v < 0.0f) v = 0.0f; }
        if (s > kDockMaxScale + 0.06f) s = kDockMaxScale + 0.06f;
        if (fabsf(s - target) < 0.0008f && fabsf(v) < 0.004f) { s = target; v = 0.0f; }
    }
    for (int i = nc; i < 160; ++i) { m_dockScale[i] = 1.0f; m_dockScaleVel[i] = 0.0f; }

    // 倒影（上下翻转、越往下越淡，压在玻璃里）
    for (int i = 0; i < nc; ++i) {
        const DockCell& c = cells[i];
        ID3D11ShaderResourceView* srv = nullptr;
        if (c.idx == -2 || c.idx == -5) continue;
        if (c.idx == m_dockDragIdx) continue;          // 拖动中的图标单独画在最上层
        if (c.idx <= -100 && c.idx > -1000) {
            const int k = -100 - c.idx;
            if (k < (int)m_running.size()) srv = m_running[k].srv;
        } else {
            srv = CellSrv(c.idx);
        }
        if (!srv) continue;
        const float sz = c.w * m_dockScale[i];
        const float bx = c.x + c.w * 0.5f - sz * 0.5f;
        const float by = c.y + c.h - sz;
        const float base = by + sz;
        const float refl = std::min(24.0f, m_dockY + m_dockH - base + 20.0f);
        if (refl < 6.0f) continue;
        r.DrawTexture(srv, bx, base, sz, -refl, 0.16f);
        r.DrawTexture(srv, bx, base, sz, -refl * 0.5f, 0.08f);
    }

    // 图标（底边固定，放大时向上长）；按倍率从小到大画，放大的图标始终压在最上层，
    // 鼠标扫过时不会出现半个图标被邻居盖住的断裂感。
    std::vector<int> order((size_t)nc);
    for (int i = 0; i < nc; ++i) order[(size_t)i] = i;
    std::stable_sort(order.begin(), order.end(),
                     [&](int a, int b) { return m_dockScale[a] < m_dockScale[b]; });
    for (int oi = 0; oi < nc; ++oi) {
        const int i = order[(size_t)oi];
        const DockCell& c = cells[i];
        const float cx = c.x + c.w * 0.5f;
        const float sz = c.w * m_dockScale[i];

        if (c.idx == -2) {                       // Launchpad：现代 3×3 圆角小方块
            const float s = std::max(3.0f, c.w * 0.09f), sp = c.w * 0.16f;
            const float bx = cx - (sp * 2 + s) * 0.5f;
            const float by = c.y + c.h * 0.5f - (sp * 2 + s) * 0.5f;
            for (int a = 0; a < 3; ++a)
                for (int b = 0; b < 3; ++b)
                    r.DrawRoundRect(bx + b * sp, by + a * sp, s, s, 1.4f,
                                    1.0f, 1.0f, 1.0f, 0.92f);
            continue;
        }
        if (c.idx == -5) {                       // 文件互传：蓝色圆角方块 + 白色上下反向箭头
            const float bx = cx - sz * 0.5f;
            const float by = c.y + c.h - sz;
            r.DrawShadow(bx + 1.0f, by + sz * 0.62f, sz - 2.0f, sz * 0.36f, 9.0f, 9.0f, 0.22f);
            r.DrawRoundRect(bx, by, sz, sz, sz * 0.24f, 0.24f, 0.44f, 0.97f, 1.0f);
            r.DrawRoundRect(bx + sz * 0.06f, by + sz * 0.05f, sz * 0.88f, sz * 0.42f,
                            sz * 0.18f, 1.0f, 1.0f, 1.0f, 0.10f);       // 顶部高光
            const float th = std::max(2.0f, sz * 0.085f);
            const float len = sz * 0.54f;
            const float x0 = bx + (sz - len) * 0.5f;
            const float step = th * 0.5f;
            auto arrow = [&](float yMid, bool right) {
                const float tipX = right ? (x0 + len) : x0;
                const float rodX = right ? x0 : (x0 + step * 5.0f);
                const float rodW = len - step * 5.0f;
                r.DrawRoundRect(rodX, yMid - th * 0.5f, rodW, th, th * 0.5f, 1.0f, 1.0f, 1.0f, 0.96f);
                for (int k = 0; k < 5; ++k) {
                    const float t = 0.28f + k * 0.18f;                       // 尖端细 → 根部粗
                    const float hh = th * 2.3f * t;
                    const float px = right ? (tipX - (k + 1) * step) : (tipX + k * step);
                    r.DrawRect(px, yMid - hh * 0.5f, step + 0.5f, hh, 1.0f, 1.0f, 1.0f, 0.96f);
                }
            };
            arrow(by + sz * 0.35f, true);        // 上排向右
            arrow(by + sz * 0.65f, false);       // 下排向左
            continue;
        }
        if (c.idx == m_dockDragIdx) continue;      // 拖动中的图标最后画在最上层

        ID3D11ShaderResourceView* srv = nullptr;
        bool isRunning = false;
        if (c.idx <= -100 && c.idx > -1000) {
            const int k = -100 - c.idx;
            if (k < (int)m_running.size()) { srv = m_running[k].srv; isRunning = true; }
        } else {
            srv = CellSrv(c.idx);
        }
        if (!srv) continue;
        const float bx = cx - sz * 0.5f;
        const float by = c.y + c.h - sz;
        // 放大抬起的图标带一层很淡的落地阴影，过渡更立体；静止时完全不画
        const float lift = ClampF((m_dockScale[i] - 1.0f) / (kDockMaxScale - 1.0f), 0.0f, 1.0f);
        if (lift > 0.02f)
            r.DrawShadow(bx + 1.0f, by + sz * 0.60f, sz - 2.0f, sz * 0.40f, 10.0f, 10.0f, 0.20f * lift);
        r.DrawTexture(srv, bx, by, sz, sz, 1.0f);

        // 运行指示点：运行中的软件恒亮；收藏项仅当其对应程序在运行时显示
        bool showDot = isRunning || c.idx == m_trash;
        if (!showDot && c.idx >= 0 && c.idx < (int)m_items.size()) {
            // 收藏项：名称与运行中窗口标题有交集就视为正在运行
            const std::wstring& nm = m_items[c.idx].name;
            for (const auto& a : m_running)
                if (!nm.empty() && a.name.find(nm) != std::wstring::npos) { showDot = true; break; }
        }
        if (showDot) {
            const float dy = m_dockY + m_dockH - 7.0f;
            r.DrawRoundRect(cx - 2.0f, dy, 4.0f, 3.0f, 1.5f, 1.0f, 1.0f, 1.0f, 0.75f);
        }
    }

    // 分隔竖线（收藏 / 运行中 / 回收站）：按实际格子取位置，自定义顺序后也不会错位
    auto SepAt = [&](float x) {
        r.DrawRoundRect(x, m_dockY + 12.0f, 1.0f, m_dockH - 24.0f, 0.5f,
                        1.0f, 1.0f, 1.0f, 0.32f);
    };
    int firstRun = -1;
    for (int i = 0; i < nc; ++i)
        if (cells[i].idx <= -100 && cells[i].idx > -1000) { firstRun = i; break; }
    const bool singleRow = (cells.size() >= 2) &&
                           (fabsf(cells.back().y - cells.front().y) < 1.0f);
    if (singleRow) {
        if (firstRun > 0) SepAt(cells[firstRun].x - 10.0f);
        if (m_trash >= 0 && cells.size() >= 2) SepAt(cells.back().x - 10.0f);
    }

    // —— 拖动中的图标：跟着光标走（略微放大 + 投影）；拖到 Dock 外就变淡提示「松手移除」
    if (m_dockDragIdx != -1 && m_dockDragIdx != -2 && m_dockDragIdx != m_trash &&
        m_dockDragIdx > -1000) {
        ID3D11ShaderResourceView* srv = CellSrv(m_dockDragIdx);
        if (srv) {
            const float sz = m_dockIconSz * (m_dockOut ? 0.82f : 1.16f);
            const float bx = mx - sz * 0.5f;
            const float by = my - sz * 0.5f;
            if (!m_dockOut)
                r.DrawShadow(bx + 1.0f, by + 3.0f, sz, sz, 12.0f, 12.0f, 0.40f);
            r.DrawTexture(srv, bx, by, sz, sz, m_dockOut ? 0.38f : 0.96f);
        }
    }
}

// ---------------------------------------------------------------- Dock 编辑
// macOS 那套手感：按住图标左右拖 = 换位置；拖到 Dock 上方松手 = 从 Dock 移除；
// 桌面图标拖到 Dock 上松手 = 加进 Dock。顺序存 icons.ini，重启后还原。

int DesktopIcons::ItemByPath(const std::wstring& p) const
{
    if (p.empty()) return -1;
    for (int i = 0; i < (int)m_items.size(); ++i)
        if (_wcsicmp(m_items[i].path.c_str(), p.c_str()) == 0) return i;
    return -1;
}

void DesktopIcons::SnapshotDock()
{
    if (m_dockCustom) return;
    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);      // 保证 m_dock 是当前内容
    m_dockSaved.clear();
    for (int id : m_dock) {
        const std::wstring p = CellPath(id);
        if (!p.empty()) m_dockSaved.push_back(p);
    }
    m_dockCustom = true;
}

// 反推鼠标落在第几个收藏槽位：直接找最近的收藏格（Dock 会自动缩小 / 折行，
// 所以不能再按固定 cell 尺寸算）。allowEnd = true 时，落在最后一项右边 = 末尾。
template <typename CellVec>
static int DockSlotAt(const CellVec& cells, size_t favCount,
                      float px, float py, bool allowEnd)
{
    if (favCount == 0) return 0;
    int best = -1;
    float bestD = 1e9f;
    for (size_t i = 0; i < favCount && i + 1 < cells.size(); ++i) {
        const auto& c = cells[i + 1];
        const float dx = px - (c.x + c.w * 0.5f);
        const float dy = py - (c.y + c.h * 0.5f);
        const float d = dx * dx + dy * dy;
        if (d < bestD) { bestD = d; best = (int)i; }
    }
    if (allowEnd && best == (int)favCount - 1 && bestD > 0.0f) {
        const auto& last = cells[favCount];
        if (px > last.x + last.w * 0.5f) return (int)favCount;
    }
    return best < 0 ? 0 : best;
}

void DesktopIcons::BeginDockDrag(int slot, float px, float py)
{
    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);      // 刷新 m_dock / m_dockX
    if (slot < 0 || slot >= (int)m_dock.size()) return;
    const int id = m_dock[(size_t)slot];
    const std::wstring path = CellPath(id);       // 桌面项和本机软件都能拖
    if (path.empty()) return;

    m_dockWasCustom = m_dockCustom;
    SnapshotDock();
    m_dockBackup = m_dockSaved;
    m_dockDragPath = path;
    m_dockDragIdx  = id;
    m_dockOut      = false;
    (void)px; (void)py;
}

void DesktopIcons::DockDragTo(float px, float py)
{
    if (m_dockDragPath.empty()) return;

    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);      // 拿到 Dock 面板位置
    // 拖到面板上方 88px 之外松手 = 从 Dock 移除（和 macOS 一样往上一甩）
    m_dockOut = (py < m_dockY - 88.0f);
    if (m_dockOut) return;

    int cur = -1;
    for (int i = 0; i < (int)m_dockSaved.size(); ++i)
        if (_wcsicmp(m_dockSaved[i].c_str(), m_dockDragPath.c_str()) == 0) { cur = i; break; }
    if (cur < 0) return;

    const int n = (int)m_dockSaved.size();
    const int t = DockSlotAt(cells, m_dock.size(), px, py, false);
    if (t != cur && t >= 0 && t < n) {
        const std::wstring p = m_dockSaved[cur];
        m_dockSaved.erase(m_dockSaved.begin() + cur);
        m_dockSaved.insert(m_dockSaved.begin() + t, p);
    }
}

bool DesktopIcons::EndDockDrag(float px, float py)
{
    if (m_dockDragPath.empty()) return false;
    DockDragTo(px, py);

    bool removed = false;
    if (m_dockOut) {
        for (size_t i = 0; i < m_dockSaved.size(); ++i) {
            if (_wcsicmp(m_dockSaved[i].c_str(), m_dockDragPath.c_str()) == 0) {
                m_dockSaved.erase(m_dockSaved.begin() + (long)i);
                removed = true;
                break;
            }
        }
    }
    m_dockDragPath.clear();
    m_dockDragIdx = -1;
    m_dockOut = false;
    m_dockBackup.clear();
    SaveMap();
    return removed;
}

void DesktopIcons::CancelDockDrag()
{
    if (m_dockDragPath.empty()) return;
    if (m_dockWasCustom) {
        if (!m_dockBackup.empty()) m_dockSaved = m_dockBackup;   // 只是点了一下，还原顺序
    } else {
        // 本来没自定义过：点击不该把 Dock 变成「已自定义」，否则下次任何保存都会
        // 把当时的快照写进 ini，Dock 就再也不会按分类自动补满了。
        m_dockCustom = false;
        m_dockSaved.clear();
    }
    m_dockDragPath.clear();
    m_dockDragIdx = -1;
    m_dockOut = false;
    m_dockBackup.clear();
}

bool DesktopIcons::AddToDock(int itemIdx, float px, float py)
{
    if (!m_dockOn) return false;
    if (itemIdx < 0 || itemIdx >= (int)m_items.size()) return false;
    if (itemIdx == m_trash) return false;

    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);
    if (cells.empty()) return false;
    for (int d : m_dock) if (CellPath(d) == m_items[(size_t)itemIdx].path) return false;   // 已经在 Dock 上了

    SnapshotDock();
    const int n = (int)m_dockSaved.size();
    int t = DockSlotAt(cells, m_dock.size(), px, py, true);
    if (t < 0) t = 0;
    if (t > n) t = n;
    m_dockSaved.insert(m_dockSaved.begin() + t, m_items[itemIdx].path);
    SaveMap();
    return true;
}

void DesktopIcons::ResetDock()
{
    m_dockCustom = false;
    m_dockSaved.clear();
    m_dockBackup.clear();
    m_dockDragPath.clear();
    m_dockDragIdx = -1;
    m_dockOut = false;
    SaveMap();
}

int DesktopIcons::DockSlotHit(float px, float py)
{
    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);
    for (const DockCell& c : cells) {
        if (px >= c.x - 4.0f && px <= c.x + c.w + 4.0f &&
            py >= c.y - 12.0f && py <= c.y + c.h + 6.0f) {
            if (c.idx == -2)   return -2;                        // Launchpad
            if (c.idx == -5)   return -5;                        // 文件互传
            if (c.idx <= -100 && c.idx > -1000) return -3;       // 运行中的软件
            if (c.idx == m_trash) return -4;                     // 回收站
            for (int s = 0; s < (int)m_dock.size(); ++s)
                if (m_dock[s] == c.idx) return s;
            return -4;
        }
    }
    return -1;
}

bool DesktopIcons::DockArea(float px, float py)
{
    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);
    if (cells.empty()) return false;
    return px >= m_dockX && px <= m_dockX + m_dockW &&
           py >= m_dockY - 50.0f && py <= m_dockY + m_dockH + 6.0f;
}

int DesktopIcons::DockHitTest(float px, float py)
{
    std::vector<DockCell> cells;
    LayoutDock(m_screenW, m_screenH, cells);
    for (const DockCell& c : cells) {
        if (px >= c.x - 4.0f && px <= c.x + c.w + 4.0f &&
            py >= c.y - 12.0f && py <= c.y + c.h + 6.0f)
            return c.idx;
    }
    return -1;
}

// ---------------------------------------------------------------- Launchpad

// ---- Launchpad：默认一屏「热门应用」，敲键盘直接搜索本机全部软件 ----

static std::wstring LpLower(const std::wstring& s)
{
    std::wstring out = s;
    for (wchar_t& c : out) c = (wchar_t)towlower(c);
    return out;
}

// 常用中文软件名的拼音 / 英文别名，方便在 Launchpad 里直接敲字母找到
static const wchar_t* LpAliasesFor(const std::wstring& lowName)
{
    struct Alias { const wchar_t* key; const wchar_t* value; };
    static const Alias kAliases[] = {
        { L"微信",       L"weixin wechat wx" },
        { L"qq",         L"qq tengxunqq" },
        { L"豆包",       L"doubao db" },
        { L"剪映",       L"jianying jy capcut" },
        { L"网易云音乐",  L"wangyiyun wyyyy music" },
        { L"百度网盘",    L"baiduwangpan bdwp pan" },
        { L"阿里云盘",    L"aliyunpan aliyun alyp" },
        { L"夸克",       L"kuake quark" },
        { L"迅雷",       L"xunlei thunder xl" },
        { L"格式工厂",    L"geshi formatfactory gs" },
        { L"火绒",       L"huorong hr" },
        { L"红果",       L"hongguo hg" },
        { L"腾讯应用宝",  L"yingyongbao yyb tengxun" },
        { L"无线麦",     L"wuxianmai sayall" },
        { L"此电脑",     L"cidiannao computer pc" },
        { L"回收站",     L"huishouzhan recycle trash" },
        { L"网络",       L"wangluo network" },
        { L"控制面板",    L"kongzhimianban controlpanel" },
    };
    for (const Alias& a : kAliases)
        if (lowName.find(a.key) != std::wstring::npos) return a.value;
    return nullptr;
}

static bool LpNameMatches(const std::wstring& name, const std::wstring& qLower)
{
    const std::wstring low = LpLower(name);
    if (low.find(qLower) != std::wstring::npos) return true;
    const wchar_t* aliases = LpAliasesFor(low);
    if (!aliases) return false;
    std::wstring list = aliases;
    size_t pos = 0;
    while (pos < list.size()) {
        size_t sp = list.find(L' ', pos);
        const std::wstring w = list.substr(pos, sp == std::wstring::npos ? std::wstring::npos : sp - pos);
        if (!w.empty() && w.find(qLower) != std::wstring::npos) return true;
        if (sp == std::wstring::npos) break;
        pos = sp + 1;
    }
    return false;
}

void DesktopIcons::OpenLaunchpad()
{
    m_launchpad = true;
    m_lpPage = 0;
    m_lpSubmit = false;
    m_lpQuery.clear();
    m_lpTextDirty = true;
    RebuildLaunchpadView();
}

void DesktopIcons::CloseLaunchpad()
{
    m_launchpad = false;
    m_lpSubmit = false;
}

void DesktopIcons::LaunchpadType(wchar_t ch)
{
    if (!m_launchpad || ch < 0x20 || ch == 0x7F) return;
    if (m_lpQuery.size() >= 24) return;
    m_lpQuery.push_back(ch);
    m_lpTextDirty = true;
    m_lpSubmit = false;
    m_lpPage = 0;
    RebuildLaunchpadView();
}

void DesktopIcons::LaunchpadBackspace()
{
    if (!m_launchpad || m_lpQuery.empty()) return;
    m_lpQuery.pop_back();
    if (m_lpQuery.size() >= 2 && m_lpQuery[m_lpQuery.size() - 2] >= 0xD800 &&
        m_lpQuery[m_lpQuery.size() - 2] <= 0xDBFF)
        m_lpQuery.pop_back();                       // emoji 代理对一起删
    m_lpTextDirty = true;
    m_lpPage = 0;
    RebuildLaunchpadView();
}

void DesktopIcons::LaunchpadClearQuery()
{
    if (m_lpQuery.empty()) return;
    m_lpQuery.clear();
    m_lpTextDirty = true;
    m_lpPage = 0;
    RebuildLaunchpadView();
}

void DesktopIcons::RebuildLaunchpadView()
{
    m_lpView.clear();
    const std::wstring q = LpLower(m_lpQuery);
    if (!q.empty()) {
        // 搜索：本机全部软件 + 桌面项，按名字 / 拼音别名匹配，同名只留一个
        std::set<std::wstring> seen;
        for (int i = 0; i < (int)m_apps.size(); ++i) {
            const std::wstring low = LpLower(m_apps[(size_t)i].name);
            if (!seen.insert(low).second) continue;
            if (LpNameMatches(m_apps[(size_t)i].name, q)) m_lpView.push_back({ true, i });
        }
        for (int i = 0; i < (int)m_items.size(); ++i) {
            const std::wstring low = LpLower(m_items[(size_t)i].name);
            if (!seen.insert(low).second) continue;
            if (LpNameMatches(m_items[(size_t)i].name, q)) m_lpView.push_back({ false, i });
        }
        return;
    }

    // 默认页：只显示「热门应用」——从本机已装软件 / 桌面程序里按常用程度挑，最多一屏 8×4
    static const wchar_t* kHotKeys[] = {
        L"微信", L"QQ", L"Google Chrome", L"Microsoft Edge", L"WorkBuddy",
        L"豆包", L"WPS文字", L"剪映专业版", L"网易云音乐", L"Adobe Photoshop",
        L"百度网盘", L"阿里云盘", L"夸克", L"迅雷", L"格式工厂",
        L"火绒安全软件", L"红果免费短剧", L"DeepSeek Harness", L"AiCut", L"AiPhoto",
        L"CorelDRAW", L"CAD迷你画图", L"DaVinci Resolve", L"360压缩", L"UU远程",
        L"腾讯应用宝", L"无线麦", L"Bandicam", L"Billfish", L"WPS表格",
        L"WPS演示", L"WPS PDF"
    };
    const int cap = m_lpCols * m_lpRows;
    std::set<std::wstring> usedNames;
    for (const wchar_t* kw : kHotKeys) {
        if ((int)m_lpView.size() >= cap) break;
        const std::wstring k = LpLower(kw);
        auto pick = [&](bool app, int i, const std::wstring& nm) -> bool {
            const std::wstring low = LpLower(nm);
            if (low.find(k) == std::wstring::npos) return false;
            if (!usedNames.insert(low).second) return false;
            m_lpView.push_back({ app, i });
            return true;
        };
        bool added = false;
        for (int i = 0; i < (int)m_apps.size() && !added; ++i)
            added = pick(true, i, m_apps[(size_t)i].name);
        for (int i = 0; i < (int)m_items.size() && !added; ++i)
            added = pick(false, i, m_items[(size_t)i].name);
    }
}

bool DesktopIcons::LaunchpadLaunch(int viewIdx)
{
    if (viewIdx < 0 || viewIdx >= (int)m_lpView.size()) return false;
    const LpEntry& e = m_lpView[(size_t)viewIdx];
    if (e.app) LaunchApp(e.idx);
    else       Launch(e.idx);
    return true;
}

void DesktopIcons::LaunchpadPage(int d)
{
    const int n = (int)m_lpView.size();
    const int per = m_lpCols * m_lpRows;
    const int pages = std::max(1, (n + per - 1) / per);
    m_lpPage = ((m_lpPage + d) % pages + pages) % pages;
}

void DesktopIcons::LayoutLaunchpad(int W, int H, float& gx, float& gy, float& cw, float& ch) const
{
    cw = 136.0f;
    ch = 140.0f;
    const float gw = cw * m_lpCols, gh = ch * m_lpRows;
    gx = ((float)W - gw) * 0.5f;
    gy = ((float)H - gh) * 0.5f - 6.0f;
}

void DesktopIcons::DrawLaunchpad(Renderer& r, int screenW, int screenH)
{
    const int n = (int)m_lpView.size();
    const int per = m_lpCols * m_lpRows;
    const int pages = std::max(1, (n + per - 1) / per);
    if (m_lpPage >= pages) m_lpPage = pages - 1;
    if (m_lpPage < 0) m_lpPage = 0;

    // 现代 Launchpad：深色毛玻璃遮罩（上深下略浅的柔和渐变）
    r.DrawRect(0.0f, 0.0f, (float)screenW, (float)screenH, 0.02f, 0.03f, 0.05f, 0.82f);
    r.DrawRoundRect(0.0f, 0.0f, (float)screenW, (float)screenH * 0.5f, 0.0f,
                    0.05f, 0.06f, 0.10f, 0.16f, 0.05f, 0.06f, 0.10f, 0.0f);

    float gx = 0, gy = 0, cw = 0, ch = 0;
    LayoutLaunchpad(screenW, screenH, gx, gy, cw, ch);

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;

    // 顶部搜索框（macOS Launchpad 标志性元素）：
    // 没输入时显示占位「搜索」；输入后显示关键词 + 闪烁光标，并实时过滤全部应用
    const float searchW = 300.0f, searchH = 30.0f;
    const float searchX = ((float)screenW - searchW) * 0.5f;
    const float searchY = gy - 56.0f;
    r.DrawRoundRect(searchX, searchY, searchW, searchH, 8.0f,
                    1.0f, 1.0f, 1.0f, 0.13f, 1.0f, 1.0f, 1.0f, 0.13f,
                    1.0f, 1.0f, 1.0f, 0.22f);
    {   // 放大镜图标
        const float gx0 = searchX + 13.0f, gy0 = searchY + searchH * 0.5f - 1.0f;
        r.DrawRoundRect(gx0 - 4.0f, gy0 - 4.0f, 9.0f, 9.0f, 4.5f,
                        0.82f, 0.84f, 0.88f, 0.0f, 0.82f, 0.84f, 0.88f, 0.0f,
                        1.4f, 0.82f, 0.84f, 0.88f, 0.85f);
        r.DrawRect(gx0 + 4.0f, gy0 + 3.0f, 5.0f, 1.4f, 0.82f, 0.84f, 0.88f, 0.85f);
    }
    if (m_lpQuery.empty()) {
        if (m_lpSearch.srv)
            r.DrawText(m_lpSearch, searchX + 30.0f, searchY + (searchH - m_lpSearch.h) * 0.5f, 0.72f);
    } else {
        if (m_lpTextDirty && r.Ready()) {
            m_lpQueryText.Release();
            m_lpQueryText.Build(r.Device(), m_lpQuery.c_str(), 15, 248, 0,
                                1.0f, 1.0f, 1.0f, false, false);
            m_lpTextDirty = false;
        }
        float tx = searchX + 30.0f;
        if (m_lpQueryText.srv) {
            r.DrawText(m_lpQueryText, tx, searchY + (searchH - m_lpQueryText.h) * 0.5f, 0.98f);
            tx += (float)m_lpQueryText.w + 2.0f;
        }
        if ((GetTickCount() / 500) % 2 == 0)        // 闪烁光标
            r.DrawRect(tx, searchY + 7.0f, 1.5f, searchH - 14.0f, 1.0f, 1.0f, 1.0f, 0.9f);
    }

    if (n == 0) {
        if (!m_lpQuery.empty() && m_lpEmpty.srv)
            r.DrawText(m_lpEmpty, ((float)screenW - m_lpEmpty.w) * 0.5f, gy + ch * 1.5f, 0.66f);
        return;
    }

    for (int i = 0; i < per; ++i) {
        const int idx = m_lpPage * per + i;
        if (idx >= n) break;
        const LpEntry& e = m_lpView[(size_t)idx];
        const DeskIcon& it = e.app ? m_apps[(size_t)e.idx] : m_items[(size_t)e.idx];
        if (!it.srv) continue;

        const int col = i % m_lpCols, row = i / m_lpCols;
        const float x = gx + col * cw, y = gy + row * ch;

        const bool hot = mx >= x && mx <= x + cw && my >= y && my <= y + ch;
        if (hot)
            r.DrawRoundRect(x + 10.0f, y + 4.0f, cw - 20.0f, ch - 18.0f, 14.0f,
                            1.0f, 1.0f, 1.0f, 0.11f);

        const float sz = hot ? 88.0f : 80.0f;
        r.DrawTexture(it.srv, x + (cw - sz) * 0.5f, y + 6.0f + (80.0f - sz) * 0.5f, sz, sz, 1.0f);

        if (it.label.srv) {
            const float lx = x + (cw - it.label.w) * 0.5f;
            const float ly = y + 96.0f;
            // 标签暗影
            if (it.labelShadow.srv)
                r.DrawText(it.labelShadow, lx, ly + 1.0f, 0.8f);
            r.DrawText(it.label, lx, ly, 0.98f);
        }
    }

    // 翻页箭头：圆角胶囊 + 白色箭头（搜索结果超过一屏时才出现）
    if (pages > 1) {
        const float ay = (float)screenH * 0.5f;
        for (int side = 0; side < 2; ++side) {
            const float ax = (side == 0) ? 40.0f : (float)screenW - 72.0f;
            r.DrawRoundRect(ax, ay - 22.0f, 32.0f, 44.0f, 16.0f,
                            1.0f, 1.0f, 1.0f, 0.10f);
            const float tipX = (side == 0) ? ax + 12.0f : ax + 20.0f;
            for (int k = 0; k < 2; ++k) {
                const float yy = ay - 6.0f + k * 12.0f;
                if (side == 0) {
                    r.DrawRect(tipX - (6.0f - k * 2.0f), yy, 12.0f, 2.4f, 0.95f, 0.95f, 1.0f, 0.85f);
                } else {
                    r.DrawRect(tipX - 6.0f + k * 2.0f, yy, 12.0f, 2.4f, 0.95f, 0.95f, 1.0f, 0.85f);
                }
            }
        }

        // 页码圆点（圆角矩形，当前页实心）
        const float dotY = gy + ch * m_lpRows + 30.0f;
        const float totalW = pages * 18.0f;
        for (int p = 0; p < pages; ++p) {
            const float dx = (screenW - totalW) * 0.5f + p * 18.0f;
            if (p == m_lpPage)
                r.DrawRoundRect(dx, dotY - 1.0f, 11.0f, 11.0f, 5.5f, 1.0f, 1.0f, 1.0f, 0.95f);
            else
                r.DrawRoundRect(dx + 2.0f, dotY + 1.0f, 7.0f, 7.0f, 3.5f, 0.85f, 0.95f, 1.0f, 0.45f);
        }
    }
}

int DesktopIcons::LaunchpadHitTest(float px, float py)
{
    const int n = (int)m_lpView.size();
    const int per = m_lpCols * m_lpRows;
    const int pages = std::max(1, (n + per - 1) / per);

    float gx = 0, gy = 0, cw = 0, ch = 0;
    LayoutLaunchpad(m_screenW, m_screenH, gx, gy, cw, ch);

    if (pages > 1) {
        if (px < 110.0f) return -2;
        if (px > (float)m_screenW - 110.0f) return -3;
    }

    for (int i = 0; i < per; ++i) {
        const int idx = m_lpPage * per + i;
        if (idx >= n) break;
        const int col = i % m_lpCols, row = i / m_lpCols;
        const float x = gx + col * cw, y = gy + row * ch;
        if (px >= x && px <= x + cw && py >= y && py <= y + ch) return idx;
    }
    return -1;
}

void DesktopIcons::DockRect(RECT& out) const
{
    out = {};
    if (!m_dockOn) return;
    std::vector<DockCell> cells;
    const_cast<DesktopIcons*>(this)->LayoutDock(m_screenW, m_screenH, cells);
    if (cells.empty() || m_dockW <= 0.0f) return;
    out.left = (LONG)m_dockX; out.top = (LONG)(m_dockY - 10.0f);
    out.right = (LONG)(m_dockX + m_dockW); out.bottom = (LONG)(m_dockY + m_dockH + 4.0f);
}


// ---------------------------------------------------------------- 桌面项启动 / 回收站

std::wstring DesktopIcons::ItemPath(int idx) const
{
    return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].path : std::wstring();
}

void DesktopIcons::Launch(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    EnqueueOpenAsync(m_items[idx].path);
}

static bool DesktopIcons_IsRecycleName(const std::wstring& n)
{
    return n == L"回收站" || _wcsicmp(n.c_str(), L"Recycle Bin") == 0;
}

bool DesktopIcons::IsRecycleItem(int idx) const
{
    return idx >= 0 && idx < (int)m_items.size() && DesktopIcons_IsRecycleName(m_items[idx].name);
}

bool DesktopIcons::IsRecycleAt(float px, float py)
{
    if (m_dockOn && DockSlotHit(px, py) == -4) return true;
    if (m_dockOn) {
        const int d = DockHitTest(px, py);
        if (d >= 0 && d < (int)m_items.size() && DesktopIcons_IsRecycleName(m_items[d].name)) return true;
    }
    return false;
}



static const float kSbW = 256.0f;
static const float kSbH = 42.0f;
static const float kSbMinW = 160.0f, kSbMaxW = 720.0f;
static const float kSbMinH = 30.0f,  kSbMaxH = 90.0f;

float DesktopIcons::SearchBoxW(int screenW) const
{
    const float maxW = std::max(kSbMinW, std::min(kSbMaxW, (float)screenW - 8.0f));
    return ClampF(m_sbW > 0.0f ? m_sbW : kSbW, kSbMinW, maxW);
}

float DesktopIcons::SearchBoxH() const
{
    return ClampF(m_sbH > 0.0f ? m_sbH : kSbH, kSbMinH, kSbMaxH);
}

float DesktopIcons::SearchBoxX(int screenW) const
{
    const float w = SearchBoxW(screenW);
    if (m_sbPosSet) {
        const float maxX = std::max(4.0f, (float)screenW - w - 4.0f);
        return ClampF(m_sbX, 4.0f, maxX);
    }
    return std::max(4.0f, (float)screenW - w - 12.0f);   // 默认放右下角
}

float DesktopIcons::SearchBoxY(int screenH) const
{
    const float h = SearchBoxH();
    if (m_sbPosSet) {
        const float minY = 4.0f;
        const float maxY = std::max(minY, (float)screenH - h - 4.0f);
        return ClampF(m_sbY, minY, maxY);
    }
    // 底部居中，浮在任务栏上方
    float bottom = (float)screenH;
    HWND tb = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (tb && IsWindowVisible(tb)) {
        RECT rc = {};
        if (GetWindowRect(tb, &rc) && rc.top > screenH / 2 && rc.top < screenH)
            bottom = (float)rc.top;
    }
    return bottom - 14.0f - h;
}

bool DesktopIcons::SearchBoxHitTest(float px, float py) const
{
    if (!m_searchBox) return false;
    const float x = SearchBoxX(m_screenW), y = SearchBoxY(m_screenH);
    const float w = SearchBoxW(m_screenW), h = SearchBoxH();
    return px >= x && px <= x + w && py >= y && py <= y + h;
}

bool DesktopIcons::SearchBoxRect(RECT& out) const
{
    out = {};
    if (!m_searchBox) return false;
    const float x = SearchBoxX(m_screenW), y = SearchBoxY(m_screenH);
    const float w = SearchBoxW(m_screenW), h = SearchBoxH();
    out.left = (LONG)x; out.top = (LONG)y;
    out.right = (LONG)(x + w); out.bottom = (LONG)(y + h);
    return out.right > out.left && out.bottom > out.top;
}

void DesktopIcons::SetSearchBoxOn(bool on)
{
    if (m_searchBox == on) return;
    m_searchBox = on;
    SaveMap();
}

void DesktopIcons::BeginSearchBoxDrag(float px, float py)
{
    m_sbDrag = true;
    m_sbDragOffX = px - SearchBoxX(m_screenW);
    m_sbDragOffY = py - SearchBoxY(m_screenH);
    m_sbBackSet = m_sbPosSet;
    m_sbBackX = m_sbX;
    m_sbBackY = m_sbY;
}

void DesktopIcons::MoveSearchBoxDrag(float px, float py)
{
    if (!m_sbDrag) return;
    const float w = SearchBoxW(m_screenW), h = SearchBoxH();
    const float minX = 4.0f, maxX = std::max(minX, (float)m_screenW - w - 4.0f);
    const float minY = 4.0f;
    const float maxY = std::max(minY, (float)m_screenH - h - 4.0f);
    m_sbPosSet = true;
    m_sbX = ClampF(px - m_sbDragOffX, minX, maxX);
    m_sbY = ClampF(py - m_sbDragOffY, minY, maxY);
}

void DesktopIcons::EndSearchBoxDrag(bool commit)
{
    if (!m_sbDrag) return;
    m_sbDrag = false;
    if (!commit) {                       // 只是点了一下：还原到拖动前的状态
        m_sbPosSet = m_sbBackSet;
        m_sbX = m_sbBackX;
        m_sbY = m_sbBackY;
        return;
    }
    SaveMap();                           // 松手位置写入 icons.ini（按屏幕比例），重启还原
}

void DesktopIcons::ResetSearchBoxPos()
{
    if (!m_sbPosSet && !m_sbDrag && !m_sbResize) return;
    m_sbDrag = false;
    m_sbResize = false;
    m_sbPosSet = false;
    SaveMap();
}

// mode 位掩码：1 右边缘 / 2 左边缘 / 4 下边缘 / 8 上边缘（角 = 两条边组合）
bool DesktopIcons::SearchBoxResizeHitTest(float px, float py, int* mode) const
{
    if (mode) *mode = 0;
    if (!m_searchBox) return false;
    const float x = SearchBoxX(m_screenW), y = SearchBoxY(m_screenH);
    const float w = SearchBoxW(m_screenW), h = SearchBoxH();
    const float r = x + w, b = y + h;
    const float edge = 9.0f;
    if (px < x - 2.0f || px > r + 4.0f || py < y - 2.0f || py > b + 4.0f) return false;
    int m = 0;
    const bool nearL = px <= x + edge;
    const bool nearR = px >= r - edge;
    const bool nearT = py <= y + edge;
    const bool nearB = py >= b - edge;
    if (nearL) m |= 2;
    if (nearR) m |= 1;
    if (nearT) m |= 8;
    if (nearB) m |= 4;
    if (mode) *mode = m;
    return m != 0;
}

void DesktopIcons::BeginSearchBoxResize(float px, float py, int mode)
{
    m_sbResize = true;
    m_sbResizeMode = mode;
    m_sbResizeStartW = SearchBoxW(m_screenW);
    m_sbResizeStartH = SearchBoxH();
    m_sbResizeStartPx = px;
    m_sbResizeStartPy = py;
    m_sbResizeBackW = m_sbW;
    m_sbResizeBackH = m_sbH;
    m_sbBackSet = m_sbPosSet;
    m_sbBackX = m_sbX;
    m_sbBackY = m_sbY;
    // 先把当前默认位置固化成自定义坐标，拖边缘时另一侧边缘保持不动
    m_sbResizeStartX = SearchBoxX(m_screenW);
    m_sbResizeStartY = SearchBoxY(m_screenH);
    m_sbX = m_sbResizeStartX;
    m_sbY = m_sbResizeStartY;
    m_sbPosSet = true;
}

void DesktopIcons::MoveSearchBoxResize(float px, float py)
{
    if (!m_sbResize) return;
    const int mode = m_sbResizeMode;
    const float dx = px - m_sbResizeStartPx;
    const float dy = py - m_sbResizeStartPy;
    const float startW = m_sbResizeStartW, startH = m_sbResizeStartH;
    const float startX = m_sbResizeStartX, startY = m_sbResizeStartY;
    const float minY0 = 4.0f;
    const float maxWAll = std::max(kSbMinW, std::min(kSbMaxW, (float)m_screenW - 8.0f));
    float w = startW, h = startH, x = startX, y = startY;
    if (mode & 1) w = startW + dx;
    if (mode & 2) w = startW - dx;
    if (mode & 4) h = startH + dy;
    if (mode & 8) h = startH - dy;
    w = ClampF(w, kSbMinW, maxWAll);
    h = ClampF(h, kSbMinH, kSbMaxH);
    if (mode & 2) x = startX + (startW - w);       // 拖左边缘：右边缘保持不动
    if (mode & 8) y = startY + (startH - h);       // 拖上边缘：下边缘保持不动
    const float maxX = std::max(4.0f, (float)m_screenW - w - 4.0f);
    const float maxY = std::max(minY0, (float)m_screenH - h - 4.0f);
    m_sbW = w;
    m_sbH = h;
    m_sbX = ClampF(x, 4.0f, maxX);
    m_sbY = ClampF(y, minY0, maxY);
    m_sbPosSet = true;
}

void DesktopIcons::EndSearchBoxResize(bool commit)
{
    if (!m_sbResize) return;
    m_sbResize = false;
    if (!commit) {
        m_sbW = m_sbResizeBackW;
        m_sbH = m_sbResizeBackH;
        m_sbPosSet = m_sbBackSet;
        m_sbX = m_sbBackX;
        m_sbY = m_sbBackY;
        return;
    }
    SaveMap();
}

void DesktopIcons::NudgeSearchBoxSize(float dw, float dh)
{
    const float w0 = SearchBoxW(m_screenW), h0 = SearchBoxH();
    const float maxW = std::max(kSbMinW, std::min(kSbMaxW, (float)m_screenW - 8.0f));
    m_sbW = ClampF(w0 + dw, kSbMinW, maxW);
    m_sbH = ClampF(h0 + dh, kSbMinH, kSbMaxH);
    // 自定义位置时保证不超出屏幕
    if (m_sbPosSet) {
        const float maxX = std::max(4.0f, (float)m_screenW - m_sbW - 4.0f);
        const float minY = 4.0f;
        const float maxY = std::max(minY, (float)m_screenH - m_sbH - 4.0f);
        m_sbX = ClampF(m_sbX, 4.0f, maxX);
        m_sbY = ClampF(m_sbY, minY, maxY);
    }
    SaveMap();
}

void DesktopIcons::DrawSearchBox(Renderer& r, int screenW, int screenH)
{
    const float x = SearchBoxX(screenW), y = SearchBoxY(screenH);
    const float w = SearchBoxW(screenW), h = SearchBoxH();

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;
    const bool hot = m_sbDrag || m_sbResize || (mx >= x && mx <= x + w && my >= y && my <= y + h);

    // 腾讯桌面整理(DeskGo) 风格：1px 细边圆角矩形、内部透明（无胶囊填充、无投影、无顶部高光）；
    // 放大镜 + 占位文字作为一组水平居中，不显示快捷键提示。
    const float rad = std::max(6.0f, std::min(10.0f, h * 0.28f));
    r.DrawRoundRect(x, y, w, h, rad,
                    1.0f, 1.0f, 1.0f, hot ? 0.05f : 0.0f,
                    1.0f, 1.0f, 1.0f, hot ? 0.05f : 0.0f,
                    1.0f, 0.82f, 0.88f, 0.98f, hot ? 0.36f : 0.20f);

    // 放大镜图标（16px 视觉尺寸）+ 文字整体居中
    const float iconW = 20.0f, gap = 8.0f;
    const float tw = m_sbText.srv ? (float)m_sbText.w : 0.0f;
    const float total = iconW + (tw > 0.0f ? gap + tw : 0.0f);
    const float sx = x + (w - total) * 0.5f;
    const float cy = y + h * 0.5f;
    const float gx = sx + 2.0f, gy = cy - 2.0f;      // 镜片圆心
    r.DrawRoundRect(gx - 6.0f, gy - 6.5f, 12.0f, 12.0f, 6.0f,
                    0.86f, 0.92f, 1.0f, 0.0f,
                    0.86f, 0.92f, 1.0f, 0.0f,
                    1.6f, 0.86f, 0.92f, 1.0f, hot ? 0.98f : 0.86f);
    for (int k = 0; k < 4; ++k) {
        const float s = 2.2f - k * 0.28f;
        r.DrawRoundRect(gx + 3.4f + k * 1.15f, gy + 3.4f + k * 1.15f, s, s, s * 0.5f,
                        0.86f, 0.92f, 1.0f, hot ? 0.98f : 0.86f);
    }

    if (m_sbText.srv) {
        const float ty = y + (h - (float)m_sbText.h) * 0.5f;
        r.DrawText(m_sbText, sx + iconW + gap, ty, hot ? 0.95f : 0.90f);
    }

    // 右下角缩放角标（悬停或缩放时显示三条小斜点，提示可拖拽改大小）
    if (hot || m_sbResize) {
        for (int k = 0; k < 3; ++k) {
            const float s = 2.0f;
            r.DrawRoundRect(x + w - 13.0f + k * 3.2f, y + h - 6.0f - k * 3.2f, s, s, 1.0f,
                            0.86f, 0.92f, 1.0f, 0.50f);
        }
    }
}

