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
#include <commoncontrols.h>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cmath>
#include <functional>
#include <vector>
#include <set>
#include <map>
#include <mutex>

// 默认分类（顺序即栅栏顺序，常用放最后）
static const wchar_t* kDefaultGroups[] = {
    L"游戏", L"软件", L"文件夹", L"快捷方式", L"程序", L"图片", L"文档", L"影音", L"其他", L"常用"
};
static const int kDefaultGroupCount =
    (int)(sizeof(kDefaultGroups) / sizeof(kDefaultGroups[0]));

static inline float ClampF(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
static bool PrankItemMoved(const DeskIcon& it);   // 鲸鱼娘捣蛋：该项是否被弄乱（定义见下方「捣蛋」段）
static void FenceDbg(const char* fmt, ...)
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    for (int i = (int)wcslen(path) - 1; i > 0; --i) if (path[i] == L'\\') { path[i + 1] = 0; break; }
    wcscat_s(path, L"fence_dbg.txt");
    FILE* f = _wfopen(path, L"ab");
    if (!f) return;
    va_list ap; va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fclose(f);
}

// Windows 11（build >= 22000）？决定原桌面选中块用 4px 圆角（Fluent 页面内元素圆角）还是直角
static bool IsWin11OrLater()
{
    static int cached = -1;
    if (cached < 0) {
        cached = 0;
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                          0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS) {
            wchar_t buf[32] = {};
            DWORD sz = sizeof(buf), type = 0;
            if (RegQueryValueExW(k, L"CurrentBuildNumber", nullptr, &type, (LPBYTE)buf, &sz) == ERROR_SUCCESS &&
                type == REG_SZ)
                cached = (_wtoi(buf) >= 22000) ? 1 : 0;
            RegCloseKey(k);
        }
    }
    return cached == 1;
}

// 原桌面（explorer）选中项样式：系统高亮色（COLOR_HIGHLIGHT，默认 #0078D7）的浅色半透明圆角块，
// 没有渐变、没有亮色描边 —— 只是把图标 + 名字整块罩上一层淡蓝（Win11 圆角 4px / Win10 直角）。
static void DrawDesktopItemSelection(Renderer& r, float x, float y, float w, float h)
{
    const COLORREF hl = GetSysColor(COLOR_HIGHLIGHT);
    float cr = (float)GetRValue(hl) / 255.0f;
    float cg = (float)GetGValue(hl) / 255.0f;
    float cb = (float)GetBValue(hl) / 255.0f;
    cr += (1.0f - cr) * 0.20f;      // 提亮一档，和原桌面的浅蓝选中块一致
    cg += (1.0f - cg) * 0.20f;
    cb += (1.0f - cb) * 0.20f;
    r.DrawRoundRect(x, y, w, h, IsWin11OrLater() ? 4.0f : 0.0f, cr, cg, cb, 0.42f);
}

// ---------------------------------------------------------------- 分类

// 桌面上的「系统命名空间项」（此电脑 / 回收站 / 网络 …）：解析路径是 ::{CLSID}，
// 不在桌面文件夹里，但确实显示在桌面上。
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

// .lnk → 启动参数（3A 工具快捷方式靠参数区分入口，例如 --tool-driver / --recorder）
static std::wstring ShortcutArgs(const std::wstring& lnk)
{
    std::wstring out;
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl))) return out;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[1024] = {};
            if (SUCCEEDED(sl->GetArguments(buf, 1024))) out = buf;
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
    if (low.size() > 4 && low.compare(low.size() - 4, 4, L".lnk") == 0) {
        // 带参数的快捷方式（3A屏幕截图 / 3A软件卸载 / 3A驱动安装 / 3A屏幕投屏 / 3A屏幕录像等）
        // 与主程序共用同一个 exe，但入口完全不同：不能把已运行的主窗口当目标，否则双击只会唤起主程序
        const std::wstring args = ShortcutArgs(path);
        if (!args.empty()) return nullptr;
        exe = ShortcutTargetExe(path);
    }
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

// ---------------------------------------------------------------- 游戏 / 软件 自动识别

// 纯 ASCII 短词（如 lol / cs2 / gta）按“词边界”匹配，避免误伤更长的单词；中文/长词直接包含匹配
static bool HasKeyword(const std::wstring& low, const wchar_t* kw)
{
    const size_t kl = wcslen(kw);
    if (!kl) return false;
    bool asciiShort = kl <= 6;
    if (asciiShort) {
        for (size_t i = 0; i < kl; ++i)
            if (kw[i] > 127) { asciiShort = false; break; }
    }
    size_t pos = 0;
    while ((pos = low.find(kw, pos)) != std::wstring::npos) {
        if (!asciiShort) return true;
        bool lok = (pos == 0) || !(iswalnum(low[pos - 1]) && low[pos - 1] < 128);
        const size_t e = pos + kl;
        bool rok = (e >= low.size()) || !(iswalnum(low[e]) && low[e] < 128);
        if (lok && rok) return true;
        pos += 1;
    }
    return false;
}

// 根据名称/路径/启动地址判断是不是游戏：安装目录在游戏平台/游戏文件夹下，或名字含游戏关键词
static bool LooksLikeGame(const std::wstring& text)
{
    if (text.empty()) return false;
    const std::wstring low = LowerStr(text);
    static const wchar_t* dirs[] = {
        L"\\steamapps\\", L"\\steam\\", L"\\steamlibrary\\", L"\\epic games\\", L"\\epicgames\\",
        L"\\wegameapps\\", L"\\wegame\\", L"\\riot games\\", L"\\tencent games\\", L"\\txgame",
        L"\\battle.net\\", L"\\blizzard", L"\\gog galaxy\\", L"\\gog games\\", L"\\ubisoft\\",
        L"\\origin games\\", L"\\ea games\\", L"\\xboxgames\\", L"\\microsoft games\\",
        L"\\mihoyo\\", L"\\hoyoverse\\", L"\\kuro games\\", L"\\gameloop", L"\\youxi\\",
        L"\\4399", L"\\games\\", L"\\game\\", L"steam://rungameid", L"com.epicgames.launcher://apps",
        L"uplay://", L"origin2://", L"battlenet://", L"riotclient://", L"wegame://"
    };
    for (const wchar_t* d : dirs)
        if (low.find(d) != std::wstring::npos) return true;

    static const wchar_t* words[] = {
        L"game", L"游戏", L"steam", L"epic", L"wegame", L"英雄联盟", L"lol", L"穿越火线", L"地下城", L"dnf",
        L"原神", L"genshin", L"崩坏", L"星穹铁道", L"starrail", L"绝区零", L"zenless", L"鸣潮", L"wuthering",
        L"永劫无间", L"naraka", L"逆水寒", L"天涯明月刀", L"剑网3", L"剑网三", L"剑侠情缘", L"魔兽", L"warcraft",
        L"炉石", L"hearthstone", L"守望先锋", L"overwatch", L"dota", L"csgo", L"cs2", L"反恐精英", L"pubg",
        L"绝地求生", L"吃鸡", L"三角洲", L"deltaforce", L"delta force", L"无畏契约", L"valorant", L"金铲铲",
        L"云顶之弈", L"teamfight", L"植物大战僵尸", L"plantsvs", L"我的世界", L"minecraft", L"泰拉瑞亚",
        L"terraria", L"星露谷", L"stardew", L"巫师", L"witcher", L"赛博朋克", L"cyberpunk", L"gta", L"黑神话",
        L"荒野大镖客", L"red dead",
        L"blackmyth", L"艾尔登", L"elden", L"只狼", L"sekiro", L"双人成行", L"ittakestwo", L"极限竞速",
        L"forza", L"和平精英", L"王者荣耀", L"蛋仔派对", L"第五人格", L"阴阳师", L"梦幻西游", L"大话西游",
        L"qq飞车", L"qq炫舞", L"跑跑卡丁车", L"尘白禁区", L"暗区突围", L"糖豆人", L"人类一败涂地", L"胡闹厨房",
        L"overcooked", L"饥荒", L"dont starve", L"戴森球", L"dyson sphere", L"群星", L"stellaris", L"文明",
        L"civilization", L"帝国时代", L"age of empires", L"红警", L"星际争霸", L"starcraft", L"暗黑破坏神",
        L"diablo", L"使命召唤", L"call of duty", L"战地", L"battlefield", L"命运方舟", L"lost ark", L"剑灵",
        L"冒险岛", L"极品飞车", L"need for speed", L"神力科莎", L"assetto", L"模拟飞行", L"欧卡", L"euro truck",
        L"都市天际线", L"cities skylines", L"模拟人生", L"足球经理", L"football manager", L"nba2k", L"fifa",
        L"efootball", L"实况足球", L"街头霸王", L"street fighter", L"拳皇", L"铁拳", L"tekken", L"怪物猎人",
        L"monster hunter", L"生化危机", L"resident evil", L"鬼泣", L"devil may cry", L"战神", L"god of war",
        L"最后生还者", L"last of us", L"塞尔达", L"zelda", L"马里奥", L"mario", L"宝可梦", L"pokemon",
        L"空洞骑士", L"hollow knight", L"死亡细胞", L"dead cells", L"哈迪斯", L"hades", L"杀戮尖塔",
        L"slay the spire", L"潜水员戴夫", L"dave the diver", L"猛兽派对", L"party animals", L"鹅鸭杀",
        L"goose goose duck", L"木筏", L"raft", L"腐蚀", L"rust", L"方舟", L"七日杀", L"绿色地狱",
        L"求生之路", L"left 4 dead", L"僵尸毁灭工程", L"project zomboid", L"战锤", L"warhammer", L"全面战争",
        L"total war", L"三国志", L"太吾绘卷", L"鬼谷八荒", L"古剑奇谭", L"仙剑奇侠传", L"轩辕剑", L"大富翁"
    };
    for (const wchar_t* w : words)
        if (HasKeyword(low, w)) return true;
    return false;
}

// 解析快捷方式目标与工作目录（拿不到就返回空串）
static void ShortcutTargetInfo(const std::wstring& lnk, std::wstring& target, std::wstring& workDir)
{
    IShellLinkW* sl = nullptr;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void**)&sl))) return;
    IPersistFile* pf = nullptr;
    if (SUCCEEDED(sl->QueryInterface(IID_IPersistFile, (void**)&pf)) && pf) {
        if (SUCCEEDED(pf->Load(lnk.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH] = {};
            if (SUCCEEDED(sl->GetPath(buf, MAX_PATH, nullptr, SLGP_UNCPRIORITY)) && buf[0]) target = buf;
            wchar_t wd[MAX_PATH] = {};
            if (SUCCEEDED(sl->GetWorkingDirectory(wd, MAX_PATH)) && wd[0]) workDir = wd;
        }
        pf->Release();
    }
    sl->Release();
}

// 应用类快捷方式 / 可执行文件 → 游戏 或 软件（非应用返回空串）
static std::wstring ClassifyApplication(const std::wstring& path, const std::wstring& name,
                                        const std::wstring& ext)
{
    std::wstring probe = name + L" " + path;
    if (ext == L"lnk") {
        std::wstring target, wd;
        ShortcutTargetInfo(path, target, wd);
        if (target.empty()) {
            // 解析不到目标（UWP / 商店应用 / IDList 快捷方式）：按名字判断，默认当作软件
            return LooksLikeGame(name) ? L"游戏" : L"软件";
        }
        std::wstring te;
        const size_t dot = target.find_last_of(L'.');
        if (dot != std::wstring::npos) te = LowerStr(target.substr(dot + 1));
        const bool isAppTarget = (te == L"exe" || te == L"bat" || te == L"cmd" || te == L"com" ||
                                  te == L"msi" || te == L"scr" || te == L"appref-ms");
        if (!isAppTarget) return L"";                       // 指向文件夹/文档/网址的快捷方式不算软件
        probe += L" " + target + L" " + wd;
        return LooksLikeGame(probe) ? L"游戏" : L"软件";
    }
    if (ext == L"url") {
        wchar_t buf[1024] = {};
        GetPrivateProfileStringW(L"InternetShortcut", L"URL", L"", buf, 1024, path.c_str());
        probe += L" "; probe += buf;
        return LooksLikeGame(probe) ? L"游戏" : L"";
    }
    if (ext == L"exe" || ext == L"bat" || ext == L"cmd" || ext == L"msi" || ext == L"com" || ext == L"scr")
        return LooksLikeGame(probe) ? L"游戏" : L"软件";
    return L"";
}

static std::wstring CategoryOf(const std::wstring& path, bool folder)
{
    if (IsNamespacePath(path)) return L"常用";   // 此电脑 / 回收站这类系统项
    if (folder) return L"文件夹";

    std::wstring ext;
    const size_t dot = path.find_last_of(L'.');
    if (dot != std::wstring::npos) {
        ext = path.substr(dot + 1);
        for (auto& c : ext) c = (wchar_t)towlower(c);
    }
    std::wstring base;
    {
        const size_t slash = path.find_last_of(L"\\/");
        base = (slash == std::wstring::npos) ? path : path.substr(slash + 1);
        const size_t d2 = base.find_last_of(L'.');
        if (d2 != std::wstring::npos) base = base.substr(0, d2);
    }
    if (ext == L"lnk" || ext == L"url" || ext == L"exe" || ext == L"bat" || ext == L"cmd" ||
        ext == L"msi" || ext == L"com" || ext == L"scr") {
        const std::wstring ac = ClassifyApplication(path, base, ext);
        if (!ac.empty()) return ac;
        if (ext == L"lnk" || ext == L"url") return L"快捷方式";
        return L"程序";
    }
    if (ext == L"png" || ext == L"jpg" || ext == L"jpeg" || ext == L"bmp" || ext == L"gif" ||
        ext == L"webp" || ext == L"psd" || ext == L"tif" || ext == L"svg") return L"图片";
    if (ext == L"doc" || ext == L"docx" || ext == L"xls" || ext == L"xlsx" || ext == L"ppt" ||
        ext == L"pptx" || ext == L"pdf" || ext == L"txt" || ext == L"md" || ext == L"ini") return L"文档";
    if (ext == L"mp4" || ext == L"mov" || ext == L"avi" || ext == L"mkv" ||
        ext == L"mp3" || ext == L"wav" || ext == L"flac") return L"影音";
    return L"其他";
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

// RDI 风格两行标签：第一行按格宽折行，剩余放第二行（超出用省略号），避免长文件名被截成一个字
static std::wstring WrapTwoLines(const std::wstring& s, int fontPx, int maxW)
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
    auto width = [&](const std::wstring& t) -> int {
        SIZE sz = {};
        GetTextExtentPoint32W(dc, t.c_str(), (int)t.size(), &sz);
        return sz.cx;
    };
    if (width(s) <= maxW) {
        SelectObject(dc, old); DeleteObject(font); DeleteDC(dc); ReleaseDC(nullptr, screen);
        return s;
    }
    std::wstring line1, rest;
    size_t i = 0;
    for (; i < s.size(); ++i) {
        std::wstring probe = line1 + s[i];
        if (!line1.empty() && width(probe) > maxW) break;
        line1.push_back(s[i]);
    }
    // 英文文件名优先在空格/连字符处换行，避免把单词从中间劈开
    size_t brk = std::wstring::npos;
    for (size_t j = i; j > 0; --j) {
        const wchar_t c = s[j - 1];
        if (c == L' ' || c == L'-' || c == L'_' || c == L'.') { brk = j; break; }
    }
    if (brk != std::wstring::npos && brk < i) {
        while (brk > 0 && s[brk - 1] == L' ') --brk;
        line1 = s.substr(0, brk);
        i = brk;
        while (i < s.size() && s[i] == L' ') ++i;
    }
    rest = s.substr(i);
    if (!rest.empty()) {
        std::wstring second;
        for (size_t k = 0; k < rest.size(); ++k) {
            std::wstring probe = second + rest[k];
            if (width(probe) > maxW) break;
            second.push_back(rest[k]);
        }
        if (second.size() < rest.size()) {
            while (!second.empty() && width(second + L"…") > maxW) second.pop_back();
            second += L"…";
        }
        rest = second;
    }
    SelectObject(dc, old);
    DeleteObject(font);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);
    return rest.empty() ? line1 : (line1 + L"\n" + rest);
}

// ---------------------------------------------------------------- 图标贴图

// 回收站 CLSID（桌面枚举给出的解析路径大小写不固定：SHGetNameFromIDList 常返回全大写
// ::{645FF040-5081-101B-9F08-00AA002F954E}，所以这里统一小写后比较）
static bool IsRecycleBinPath(const std::wstring& path)
{
    if (path.empty()) return false;
    std::wstring low = path;
    for (wchar_t& c : low) c = (wchar_t)towlower(c);
    return low.find(L"645ff040-5081-101b-9f08-00aa002f954e") != std::wstring::npos;
}

// 回收站 CLSID（::{645ff040-5081-101b-9f08-00aa002f954e}）用 IShellItemImageFactory
// 取到的是固定「满」图标，清空后不会变。这里改用 explorer 自己用的 IExtractIcon：
// 它返回的 iIcon 是 imageres.dll 资源 ID，满=-54、空=-55（实测 2026-12-21），随回收站状态动态变化。
// 成功时置 *handled=true 并返回该 HICON；否则返回 nullptr 交给通用路径。
static HICON RecycleBinDynamicIcon(const std::wstring& path, bool* handled)
{
    *handled = false;
    if (!IsRecycleBinPath(path))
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
                        icon = (HICON)LoadImageW(mod, MAKEINTRESOURCE(-idx), IMAGE_ICON,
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

// RDI thumbable 集合：图片 + 视频 + PDF 显示真实缩略图，其余用系统图标
static bool IsThumbExtPath(const std::wstring& path)
{
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos) return false;
    std::wstring e = path.substr(dot + 1);
    for (wchar_t& c : e) c = (wchar_t)towlower(c);
    static const wchar_t* kThumbExts[] = {
        L"png", L"jpg", L"jpeg", L"jfif", L"gif", L"bmp", L"webp", L"svg", L"ico",
        L"tif", L"tiff", L"heic", L"heif", L"avif", L"psd", L"raw", L"dng", L"cr2", L"cr3",
        L"nef", L"arw", L"orf", L"rw2", L"raf",
        L"mp4", L"mkv", L"avi", L"mov", L"wmv", L"webm", L"flv", L"f4v", L"m4v",
        L"mpg", L"mpeg", L"m2ts", L"mts", L"3gp", L"ogv", L"vob", L"rmvb", L"asf",
        L"pdf"
    };
    for (const wchar_t* x : kThumbExts) if (e == x) return true;
    return false;
}

// 快速系统图标：SHGetFileInfo(SYSICONINDEX) + SHGetImageList 直接画 48px，
// 对齐 RDI 的 shell/icons.rs，避免每个图标都走 IShellItemImageFactory（几十毫秒/个）。
static bool ShellImageListToTexture(ID3D11Device* dev, const std::wstring& path,
                                    ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
                                    int* outW, int* outH)
{
    static const GUID kIID_IImageList = {0x46EB5926, 0x582E, 0x4017, {0x9F, 0xDF, 0xE8, 0x99, 0x8D, 0xAA, 0x09, 0x50}};
    SHFILEINFOW sfi = {};
    DWORD_PTR ok = 0;
    if (IsNamespacePath(path)) {
        PIDLIST_ABSOLUTE pidl = PidlOfPath(path);
        if (pidl) {
            ok = SHGetFileInfoW((LPCWSTR)pidl, 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_PIDL);
            CoTaskMemFree(pidl);
        }
    } else {
        ok = SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_SYSICONINDEX | SHGFI_LARGEICON);
    }
    if (!ok) return false;

    IImageList* list = nullptr;
    if (FAILED(SHGetImageList(SHIL_EXTRALARGE, kIID_IImageList, (void**)&list)) || !list) {
        list = nullptr;
        if (FAILED(SHGetImageList(SHIL_JUMBO, kIID_IImageList, (void**)&list)) || !list) return false;
    }

    const int px = 48;
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = px;
    bmi.bmiHeader.biHeight = -px;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HBITMAP dib = CreateDIBSection(screen, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool done = false;
    if (dib && bits) {
        HDC mem = CreateCompatibleDC(screen);
        HGDIOBJ old = SelectObject(mem, dib);
        memset(bits, 0, (size_t)px * px * 4);
        IMAGELISTDRAWPARAMS d = {};
        d.cbSize = sizeof(d);
        d.himl = (HIMAGELIST)list;
        d.i = sfi.iIcon;
        d.hdcDst = mem;
        d.x = 0; d.y = 0; d.cx = px; d.cy = px;
        d.rgbBk = CLR_NONE;
        d.fStyle = ILD_TRANSPARENT;
        if (SUCCEEDED(list->Draw(&d))) {
            GdiFlush();
            std::vector<BYTE> buf((size_t)px * px * 4, 0);
            memcpy(buf.data(), bits, buf.size());
            BYTE* p = buf.data();
            for (size_t i = 0, n = (size_t)px * px; i < n; ++i, p += 4) {
                const BYTE a = p[3];
                if (a == 0) p[0] = p[1] = p[2] = 0;
                else if (a != 255) {
                    p[0] = (BYTE)std::min(255, p[0] * 255 / a);
                    p[1] = (BYTE)std::min(255, p[1] * 255 / a);
                    p[2] = (BYTE)std::min(255, p[2] * 255 / a);
                }
            }
            D3D11_TEXTURE2D_DESC td = {};
            td.Width = px; td.Height = px;
            td.MipLevels = 1; td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_DEFAULT;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
            D3D11_SUBRESOURCE_DATA init = {};
            init.pSysMem = buf.data();
            init.SysMemPitch = px * 4;
            if (SUCCEEDED(dev->CreateTexture2D(&td, &init, outTex))) {
                D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
                sd.Format = td.Format;
                sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                sd.Texture2D.MipLevels = 1;
                if (SUCCEEDED(dev->CreateShaderResourceView(*outTex, &sd, outSrv))) {
                    *outW = px; *outH = px;
                    done = true;
                } else {
                    (*outTex)->Release(); *outTex = nullptr;
                }
            }
        }
        SelectObject(mem, old);
        DeleteDC(mem);
    }
    if (dib) DeleteObject(dib);
    ReleaseDC(nullptr, screen);
    list->Release();
    return done;
}

static bool IconToTexture(ID3D11Device* dev, const std::wstring& path,
                          ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv,
                          int* outW, int* outH, bool allowThumb = true)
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
        bool tryThumb = allowThumb && IsThumbExtPath(path);
        if (tryThumb) {
            // 特大体积极端情况仍设上限，避免主线程被单张大图卡住
            WIN32_FILE_ATTRIBUTE_DATA fad = {};
            if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
                const unsigned long long bytes =
                    ((unsigned long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                if (bytes > 256ULL * 1024 * 1024) tryThumb = false;
            }
        }
        if (tryThumb) {
            IShellItemImageFactory* factory = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                                      IID_PPV_ARGS(&factory))) && factory) {
                SIZE sz = { 128, 128 };
                if (FAILED(factory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hbm)))
                    hbm = nullptr;
                factory->Release();
            }
        }
        if (!hbm) {
            // RDI 快速路径：系统图像列表直接画 48px 图标（快捷方式/文件夹/系统项只需微秒级）
            if (ShellImageListToTexture(dev, path, outTex, outSrv, outW, outH)) return true;
        }
        if (!hbm) {
            IShellItemImageFactory* factory = nullptr;
            if (SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr,
                                                      IID_PPV_ARGS(&factory))) && factory) {
                SIZE sz = { 48, 48 };
                factory->GetImage(sz, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm);
                factory->Release();
            }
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

// RDI blit_fit：缩略图按原始宽高比放进方形图标框，居中绘制，不拉伸变形
static void DrawDeskIconFit(Renderer& r, const DeskIcon& it, float x, float y, float box, float alpha = 1.0f)
{
    if (!it.srv) return;
    float w = box, h = box;
    if (it.imgW > 0 && it.imgH > 0) {
        const float s = std::min(box / (float)it.imgW, box / (float)it.imgH);
        w = (float)it.imgW * s;
        h = (float)it.imgH * s;
    }
    r.DrawTexture(it.srv, x + (box - w) * 0.5f, y + (box - h) * 0.5f, w, h, alpha);
}

// ---------------------------------------------------------------- 配置存档

std::wstring DesktopIcons::IniPath() const
{
    // 两套桌面各自一份完整配置：Windows = icons.ini，macOS = icons_mac.ini。
    // 图标位置、整理框、搜索框、Dock 全部各存各的，切桌面互不覆盖。
    return UserCfgFile(m_style == 1 ? L"icons_mac.ini" : L"icons.ini");
}

// macOS 配置档第一次使用时，从 Windows 配置复制一份作为初始布局
static void EnsureDesktopProfileFile(int style)
{
    if (style != 1) return;
    const std::wstring mac = UserCfgFile(L"icons_mac.ini");
    const std::wstring win = UserCfgFile(L"icons.ini");
    if (GetFileAttributesW(mac.c_str()) == INVALID_FILE_ATTRIBUTES &&
        GetFileAttributesW(win.c_str()) != INVALID_FILE_ATTRIBUTES)
        CopyFileW(win.c_str(), mac.c_str(), FALSE);
}

static std::wstring Utf8ToWide(const char* s, int len)
{
    if (!s || len <= 0) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s, len, nullptr, 0);
    std::wstring out((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, len, &out[0], n);
    return out;
}

static std::vector<std::string> SplitBar(const std::string& s)
{
    std::vector<std::string> out;
    size_t a = 0;
    for (;;) {
        const size_t b = s.find('|', a);
        if (b == std::string::npos) { out.push_back(s.substr(a)); break; }
        out.push_back(s.substr(a, b - a));
        a = b + 1;
    }
    return out;
}

// 规则匹配：填了的条件全部满足才算命中（扩展名/关键词分号分隔，任一命中即可）
static bool RuleMatches(const AutoRule& r, const DeskIcon& it)
{
    const std::wstring lowName = LowerStr(it.name);
    if (!r.exts.empty()) {
        if (it.isFolder) return false;
        std::wstring ext;
        const size_t dot = it.name.find_last_of(L'.');
        if (dot != std::wstring::npos) ext = LowerStr(it.name.substr(dot + 1));
        if (ext.empty()) return false;
        bool hit = false;
        std::wstring list = r.exts;
        for (wchar_t& c : list) if (c == L',' || c == L';' || c == L'\x3001' || c == L' ') c = L';';
        size_t a = 0;
        while (a <= list.size() && !hit) {
            const size_t b = list.find(L';', a);
            std::wstring one = (b == std::wstring::npos) ? list.substr(a) : list.substr(a, b - a);
            while (!one.empty() && one.front() == L'.') one.erase(one.begin());
            if (!one.empty() && one == ext) hit = true;
            if (b == std::wstring::npos) break;
            a = b + 1;
        }
        if (!hit) return false;
    }
    if (!r.keywords.empty()) {
        bool hit = false;
        std::wstring list = LowerStr(r.keywords);
        size_t a = 0;
        while (a <= list.size() && !hit) {
            const size_t b = list.find_first_of(L";,，、", a);
            std::wstring one = (b == std::wstring::npos) ? list.substr(a) : list.substr(a, b - a);
            while (!one.empty() && one.front() == L' ') one.erase(one.begin());
            while (!one.empty() && one.back() == L' ') one.pop_back();
            if (!one.empty() && lowName.find(one) != std::wstring::npos) hit = true;
            if (b == std::wstring::npos) break;
            a = b + 1;
        }
        if (!hit) return false;
    }
    if (r.minBytes > 0 && it.sortSize < r.minBytes) return false;
    if (r.maxAgeDays > 0) {
        if (it.sortTime == 0) return false;
        FILETIME nowFt = {};
        GetSystemTimeAsFileTime(&nowFt);
        const unsigned long long now = ((unsigned long long)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime;
        if (now <= it.sortTime) return true;
        const unsigned long long age100ns = now - it.sortTime;
        const unsigned long long limit = (unsigned long long)r.maxAgeDays * 86400ULL * 10000000ULL;
        if (age100ns > limit) return false;
    }
    return true;
}

void DesktopIcons::LoadRulesFromIni()
{
    FILE* f = _wfopen(IniPath().c_str(), L"rb");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        std::string t(line);
        while (!t.empty() && (t.back() == '\n' || t.back() == '\r')) t.pop_back();
        if (t.rfind("@rule|", 0) != 0) continue;
        const std::vector<std::string> tk = SplitBar(t);
        // @rule|target|exts|keywords|minBytes|maxAgeDays
        if (tk.size() < 3) continue;
        AutoRule r;
        r.target = Utf8ToWide(tk[1].c_str(), (int)tk[1].size());
        if (r.target.empty()) continue;
        if (tk.size() > 2) r.exts = Utf8ToWide(tk[2].c_str(), (int)tk[2].size());
        if (tk.size() > 3) r.keywords = Utf8ToWide(tk[3].c_str(), (int)tk[3].size());
        if (tk.size() > 4) r.minBytes = _strtoi64(tk[4].c_str(), nullptr, 10);
        if (tk.size() > 5) r.maxAgeDays = atoi(tk[5].c_str());
        if (r.minBytes < 0) r.minBytes = 0;
        if (r.maxAgeDays < 0) r.maxAgeDays = 0;
        m_rules.push_back(std::move(r));
    }
    fclose(f);
}

// 统一成反斜杠路径：Shell 解析（SHCreateItemFromParsingName）对正斜杠路径会失败，
// 门户 / 规则从配置读入时也要容错（用户手改 icons.ini 常见写成 C:/...）。
static std::wstring WinPath(std::wstring p)
{
    for (wchar_t& c : p) if (c == L'/') c = L'\\';
    return p;
}

void DesktopIcons::LoadMap(ID3D11Device* dev)
{
    m_dockSaved.clear();      // 重新读盘：避免多次 Refresh 累积重复项
    m_winSavedPos.clear();
    m_macSavedPos.clear();
    m_macGridVer = 0;
    m_dockCustom = false;
    m_searchBox = true;
    m_sbW = 0.0f; m_sbH = 0.0f;
    m_sbPosSet = false;       // 搜索框自定义位置：以文件为准，没有则回默认居中
    m_sbDrag = false;
    FILE* f = _wfopen(IniPath().c_str(), L"rb");
    if (!f) return;

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        std::string s(line);
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
        const size_t bar = s.find('|');
        if (bar == std::string::npos) continue;
        if (s.rfind("@rule|", 0) == 0) continue;   // 规则由 LoadRulesFromIni 单独读取

        // "@dock|0/1" —— 底部 Dock 栏
        if (s.rfind("@dock|", 0) == 0) {
            m_dockOn = (s.size() > 6 && s[6] == '1');
            continue;
        }

        // "@dockcustom|0/1" —— Dock 内容是否被用户改过（改过后不再自动按分类补满）
        if (s.rfind("@dockcustom|", 0) == 0) {
            m_dockCustom = (s.size() > 12 && s[12] == '1');
            continue;
        }

        // "@dockitem|<解析路径>" —— 自定义 Dock 顺序，一行一个
        if (s.rfind("@dockitem|", 0) == 0) {
            const std::wstring p = Utf8ToWide(s.c_str() + 10, (int)(s.size() - 10));
            if (!p.empty() && m_dockSaved.size() < 32) m_dockSaved.push_back(p);
            continue;
        }

        // "@style|0/1" —— 旧文件里的样式字段：桌面模式由当前配置档决定，这里忽略，避免把目标档样式改回去
        if (s.rfind("@style|", 0) == 0) continue;

        // "@macgrid|2" —— macOS 图标格距版本（2 = 疏朗格距 112×116；旧版格距过挤自动重排）
        if (s.rfind("@macgrid|", 0) == 0) {
            int ver = 0;
            if (sscanf_s(s.c_str() + 9, "%d", &ver) == 1) m_macGridVer = ver;
            continue;
        }

        // "@fenceset|框1|框2..." —— 本桌面现有整理框名单（切桌面时删掉另一套桌面里不存在的旧框）
        if (s.rfind("@fenceset|", 0) == 0) {
            std::vector<std::wstring> keep;
            std::string rest = s.substr(10);
            size_t pos = 0;
            while (pos <= rest.size()) {
                size_t nx = rest.find('|', pos);
                std::string one = rest.substr(pos, nx == std::string::npos ? std::string::npos : nx - pos);
                if (!one.empty()) keep.push_back(Utf8ToWide(one.c_str(), (int)one.size()));
                if (nx == std::string::npos) break;
                pos = nx + 1;
            }
            std::vector<IconFence> out;
            out.reserve(m_fences.size());
            for (auto& fn : m_fences) {
                bool has = false;
                for (const auto& k : keep) if (k == fn.name) { has = true; break; }
                if (has) out.push_back(std::move(fn));
                else fn.title.Release();
            }
            m_fences.swap(out);
            continue;
        }

        // "@macpos|图标名|x|y" —— macOS 显示方式下的图标位置（与 Windows 布局分开保存）
        if (s.rfind("@macpos|", 0) == 0) {
            const std::string rest = s.substr(8);
            const size_t p2 = rest.rfind('|');
            if (p2 != std::string::npos) {
                const size_t p1 = rest.rfind('|', p2 - 1);
                if (p1 != std::string::npos) {
                    const std::wstring nm = Utf8ToWide(rest.c_str(), (int)p1);
                    float mx = 0, my = 0;
                    if (!nm.empty() && sscanf_s(rest.c_str() + p1 + 1, "%f|%f", &mx, &my) == 2)
                        m_macSavedPos[nm] = { mx, my };
                }
            }
            continue;
        }

        // "@grid|3|w|h" —— 自绘桌面格网版本 + 当时的格网间距
        // （0/1 = 旧 76×101 坐标；2 = 104×104；3 = 对齐 explorer 真实图标间距，w/h 是当时实测的间距）
        if (s.rfind("@grid|", 0) == 0) {
            int ver = 0, sw = 0, sh = 0;
            const int nf = sscanf_s(s.c_str() + 6, "%d|%d|%d", &ver, &sw, &sh);
            m_gridVer = ver;
            if (nf >= 3) { m_savedGridW = sw; m_savedGridH = sh; }
            continue;
        }

        // "@auto|0/1" —— 桌面散放图标是否自动排列
        if (s.rfind("@auto|", 0) == 0) {
            m_autoLoose = (s.size() > 6 && s[6] == '1');
            continue;
        }

        // "@autoarrange|0/1" —— Windows「自动排列图标」镜像状态（开启后桌面布局以模型为准，持续守护）
        if (s.rfind("@autoarrange|", 0) == 0) {
            m_autoArrange = (s.size() > 13 && s[13] == '1');
            continue;
        }

        // "@searchbox|0/1" —— 桌面右下角搜索框
        if (s.rfind("@searchbox|", 0) == 0) {
            m_searchBox = (s.size() > 11 && s[11] == '1');
            continue;
        }

        // "@searchboxpos|fx|fy" —— 搜索框自定义位置（胶囊左上角占屏幕宽高的比例）
        if (s.rfind("@searchboxpos|", 0) == 0) {
            float fx = 0.0f, fy = 0.0f;
            if (sscanf_s(s.c_str() + 14, "%f|%f", &fx, &fy) == 2) {
                m_sbPosSet = true;
                m_sbX = ClampF(fx, 0.0f, 1.0f) * (float)m_screenW;
                m_sbY = ClampF(fy, 0.0f, 1.0f) * (float)m_screenH;
            }
            continue;
        }

        // "@searchboxsize|w|h" —— 搜索框自定义尺寸（像素）
        if (s.rfind("@searchboxsize|", 0) == 0) {
            float sw = 0.0f, sh = 0.0f;
            if (sscanf_s(s.c_str() + 15, "%f|%f", &sw, &sh) == 2 && sw > 0.0f && sh > 0.0f) {
                m_sbW = ClampF(sw, 160.0f, 720.0f);
                m_sbH = ClampF(sh, 30.0f, 90.0f);
            }
            continue;
        }

        // "#分类名|x|y|w|h|lk|cl|vm|sk|sd[|portalPath|portalView]" —— 栅栏的自定义位置 / 尺寸 / 门户
        if (s[0] == '#') {
            const std::vector<std::string> tk = SplitBar(s.substr(1));
            if (tk.size() >= 5) {
                const std::wstring g = Utf8ToWide(tk[0].c_str(), (int)tk[0].size());
                if (g.empty()) continue;
                int gi = GroupByName(g);
                if (gi < 0) {
                    IconFence fn;
                    fn.name = g;
                    if (dev) fn.title.Build(dev, g.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
                    m_fences.push_back(fn);
                    gi = (int)m_fences.size() - 1;
                }
                IconFence& fn = m_fences[gi];
                fn.custom = true;
                fn.x = (float)atof(tk[1].c_str()); fn.y = (float)atof(tk[2].c_str());
                fn.w = (float)atof(tk[3].c_str()); fn.h = (float)atof(tk[4].c_str());
                const int lk = tk.size() > 5 ? atoi(tk[5].c_str()) : 0;
                const int cl = tk.size() > 6 ? atoi(tk[6].c_str()) : 0;
                const int vm = tk.size() > 7 ? atoi(tk[7].c_str()) : 0;
                const int sk = tk.size() > 8 ? atoi(tk[8].c_str()) : -1;
                const int sd = tk.size() > 9 ? atoi(tk[9].c_str()) : 0;
                fn.locked    = (lk != 0);
                fn.collapsed = (cl != 0);
                fn.viewMode  = (vm == 1) ? 1 : 0;
                fn.sortKey   = (sk >= 0 && sk <= 3) ? sk : -1;
                fn.sortDesc  = (sd != 0);
                if (tk.size() > 10) fn.portalPath = WinPath(Utf8ToWide(tk[10].c_str(), (int)tk[10].size()));
                if (tk.size() > 11) fn.portalView = WinPath(Utf8ToWide(tk[11].c_str(), (int)tk[11].size()));
                if (!fn.portalPath.empty() && fn.portalView.empty()) fn.portalView = fn.portalPath;
            }
            continue;
        }

        const std::wstring name = Utf8ToWide(s.c_str(), (int)bar);
        if (name.empty()) continue;

        // 第二段可能是分类名，也可能是 "@loose|x|y"
        const std::string rest = s.substr(bar + 1);
        const size_t bar2 = rest.find('|');
        const std::wstring group = Utf8ToWide(rest.c_str(), (int)(bar2 == std::string::npos ? rest.size() : bar2));

        // "图标名|@loose|x|y" —— 散放在桌面上的图标（用户手工摆放/被整理过，manual）
        // "图标名|@new|x|y"   —— 新出现在桌面上的图标：自动追加在最后位置、未手工摆放（manual=false，
        //                        之后用户加规则 / 点整理时仍可被归类）
        if (group == L"@loose" || group == L"@new") {
            float lx = 0, ly = 0;
            if (bar2 != std::string::npos && sscanf_s(rest.c_str() + bar2 + 1, "%f|%f", &lx, &ly) == 2) {
                const bool manual = (group == L"@loose");
                m_winSavedPos[name] = { lx, ly };
                for (auto& it : m_items) {
                    if (it.name == name) { it.group = -1; it.manual = manual; it.x = lx; it.y = ly; it.hasPos = true; break; }
                }
            }
            continue;
        }
        if (group.empty()) continue;

        int gi = GroupByName(group);
        if (gi < 0) {
            IconFence fn;
            fn.name = group;
            if (dev) fn.title.Build(dev, group.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
            m_fences.push_back(fn);
            gi = (int)m_fences.size() - 1;
        }
        for (auto& it : m_items) {
            if (it.name == name) { it.group = gi; it.manual = true; break; }
        }
    }
    fclose(f);
}

void DesktopIcons::SaveMap() const
{
    FILE* f = _wfopen(IniPath().c_str(), L"wb");
    if (!f) return;
    fprintf(f, "@auto|%d\n", m_autoLoose ? 1 : 0);
    fprintf(f, "@autoarrange|%d\n", m_autoArrange ? 1 : 0);
    fprintf(f, "@style|%d\n", m_style);
    fprintf(f, "@macgrid|%d\n", m_macGridVer);
    fprintf(f, "@fenceset");
    for (const auto& fn : m_fences) {
        char nmU[256] = {};
        WideCharToMultiByte(CP_UTF8, 0, fn.name.c_str(), -1, nmU, sizeof(nmU), nullptr, nullptr);
        fprintf(f, "|%s", nmU);
    }
    fprintf(f, "\n");
    fprintf(f, "@grid|%d|%d|%d\n", m_gridVer < 2 ? 2 : m_gridVer, m_cellW, m_cellH);
    fprintf(f, "@searchbox|%d\n", m_searchBox ? 1 : 0);
    if (m_sbPosSet && m_screenW > 0 && m_screenH > 0)
        fprintf(f, "@searchboxpos|%.6f|%.6f\n", m_sbX / (float)m_screenW, m_sbY / (float)m_screenH);
    if (m_sbW > 0.0f && m_sbH > 0.0f)
        fprintf(f, "@searchboxsize|%.1f|%.1f\n", m_sbW, m_sbH);
    fprintf(f, "@dock|%d\n", m_dockOn ? 1 : 0);
    // 自动归类规则（先于图标映射写入，下次启动 RefreshBegin 一开始就加载）
    for (const auto& r : m_rules) {
        char tgt[256] = {}, ext[512] = {}, kw[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, r.target.c_str(), -1, tgt, sizeof(tgt), nullptr, nullptr);
        WideCharToMultiByte(CP_UTF8, 0, r.exts.c_str(), -1, ext, sizeof(ext), nullptr, nullptr);
        WideCharToMultiByte(CP_UTF8, 0, r.keywords.c_str(), -1, kw, sizeof(kw), nullptr, nullptr);
        fprintf(f, "@rule|%s|%s|%s|%lld|%d\n", tgt, ext, kw, r.minBytes, r.maxAgeDays);
    }
    // Dock 自定义顺序：拖过之后严格按这里存的顺序显示（用户删掉的图标不会自己长回来）
    fprintf(f, "@dockcustom|%d\n", m_dockCustom ? 1 : 0);
    for (const auto& p : m_dockSaved) {
        char pathU[1024] = {};
        WideCharToMultiByte(CP_UTF8, 0, p.c_str(), -1, pathU, sizeof(pathU), nullptr, nullptr);
        fprintf(f, "@dockitem|%s\n", pathU);
    }
    // 已确认 explorer 桌面不显示的 Shell 项（网络 / 用户文件夹等）：记住名字，后续刷新不再补回来占位
    for (const auto& g : m_ghostNames) {
        char gU[512] = {};
        WideCharToMultiByte(CP_UTF8, 0, g.c_str(), -1, gU, sizeof(gU), nullptr, nullptr);
        fprintf(f, "@ghost|%s\n", gU);
    }
    // 栅栏自定义几何：以 # 开头，避免和“图标|分类”冲突；门户格子追加 |portalPath|portalView
    for (const auto& fn : m_fences) {
        if (!fn.custom && !fn.locked && !fn.collapsed && fn.viewMode == 0 && fn.sortKey < 0 && fn.portalPath.empty()) continue;
        char nameU[256] = {};
        WideCharToMultiByte(CP_UTF8, 0, fn.name.c_str(), -1, nameU, sizeof(nameU), nullptr, nullptr);
        if (!fn.portalPath.empty()) {
            char pp[1024] = {}, pv[1024] = {};
            WideCharToMultiByte(CP_UTF8, 0, fn.portalPath.c_str(), -1, pp, sizeof(pp), nullptr, nullptr);
            WideCharToMultiByte(CP_UTF8, 0, fn.portalView.c_str(), -1, pv, sizeof(pv), nullptr, nullptr);
            fprintf(f, "#%s|%.0f|%.0f|%.0f|%.0f|%d|%d|%d|%d|%d|%s|%s\n", nameU, fn.x, fn.y, fn.w, fn.h,
                    fn.locked ? 1 : 0, fn.collapsed ? 1 : 0, fn.viewMode, fn.sortKey, fn.sortDesc ? 1 : 0, pp, pv);
        } else {
            fprintf(f, "#%s|%.0f|%.0f|%.0f|%.0f|%d|%d|%d|%d|%d\n", nameU, fn.x, fn.y, fn.w, fn.h,
                    fn.locked ? 1 : 0, fn.collapsed ? 1 : 0, fn.viewMode, fn.sortKey, fn.sortDesc ? 1 : 0);
        }
    }
    // 先在当前模式对应的坐标表里记一份快照（两种模式的位置互相独立）
    if (m_style == 1) {
        for (const auto& it : m_items)
            if (!it.portal) m_macSavedPos[it.name] = { it.x, it.y };
    } else {
        for (const auto& it : m_items)
            if (!it.portal && it.group < 0) m_winSavedPos[it.name] = { it.x, it.y };
    }
    float wL = 0, wT = 0, wW = (float)m_screenW, wH = (float)m_screenH;
    GetWorkArea(wL, wT, wW, wH);
    const int wCols = std::max(1, (int)((wW - m_marginX * 2) / (float)std::max(1, m_cellW)));
    int noWinPos = 0;
    for (const auto& it : m_items) {
        if (it.portal) continue;   // 门户内容是源文件夹的实时映射，不写进桌面归属
        char nameU[1024] = {}, grpU[256] = {};
        if (it.group < 0) {
            // 散放在桌面上的图标：记录自由坐标（macOS 模式下写回 Windows 布局的坐标，绝不拿 mac 坐标覆盖）
            float wx = it.x, wy = it.y;
            if (m_style == 1) {
                auto f2 = m_winSavedPos.find(it.name);
                if (f2 != m_winSavedPos.end()) {
                    wx = f2->second.first; wy = f2->second.second;
                } else {
                    // macOS 模式下新出现的图标：给一个 Windows 左侧默认格位，回去时不会落在屏幕外
                    wx = wL + m_marginX + (noWinPos % wCols) * (float)m_cellW;
                    wy = wT + m_marginY + (noWinPos / wCols) * (float)m_cellH;
                    ++noWinPos;
                }
            }
            WideCharToMultiByte(CP_UTF8, 0, it.name.c_str(), -1, nameU, sizeof(nameU), nullptr, nullptr);
            fprintf(f, "%s|%s|%.0f|%.0f\n", nameU, it.manual ? "@loose" : "@new", wx, wy);
            continue;
        }
        if (it.group >= (int)m_fences.size()) continue;
        WideCharToMultiByte(CP_UTF8, 0, it.name.c_str(), -1, nameU, sizeof(nameU), nullptr, nullptr);
        WideCharToMultiByte(CP_UTF8, 0, m_fences[it.group].name.c_str(), -1, grpU, sizeof(grpU), nullptr, nullptr);
        fprintf(f, "%s|%s\n", nameU, grpU);
    }
    // macOS 布局位置单独存一行一份
    for (const auto& kv : m_macSavedPos) {
        char nmU[1024] = {};
        WideCharToMultiByte(CP_UTF8, 0, kv.first.c_str(), -1, nmU, sizeof(nmU), nullptr, nullptr);
        fprintf(f, "@macpos|%s|%.0f|%.0f\n", nmU, kv.second.first, kv.second.second);
    }
    fclose(f);
}

// ---------------------------------------------------------------- 枚举桌面

bool DesktopIcons::RefreshBegin(ID3D11Device* dev, int screenW, int screenH)
{
    EnsureDesktopProfileFile(m_style);
    // 刷新桌面（新建/删除文件等）时复用已有图标纹理：否则每来一个文件就要把全部桌面图标和开始菜单
    // 重新走一遍 Shell 图标提取，既拖慢刷新又容易在大文件/缩略图上卡主线程
    struct CachedTex { ID3D11ShaderResourceView* srv; ID3D11Texture2D* tex; int w, h; };
    std::map<std::wstring, CachedTex> texCache;
    auto texKey = [](const std::wstring& p) {
        std::wstring k = p;
        for (wchar_t& c : k) c = (wchar_t)towlower(c);
        return k;
    };
    if (dev && m_dev == dev) {
        for (auto& it : m_items) {
            if (!it.srv) continue;
            texCache[texKey(it.path)] = { it.srv, it.tex, it.imgW, it.imgH };
            it.srv = nullptr; it.tex = nullptr; it.imgW = it.imgH = 0;
        }
        for (auto& ap : m_apps) {
            if (!ap.srv) continue;
            const std::wstring k = L"@app:" + texKey(ap.path);
            if (texCache.find(k) == texCache.end()) {
                texCache[k] = { ap.srv, ap.tex, ap.imgW, ap.imgH };
            } else {
                ap.srv->Release();
                if (ap.tex) ap.tex->Release();
            }
            ap.srv = nullptr; ap.tex = nullptr; ap.imgW = ap.imgH = 0;
        }
    }
    Release();
    m_dev = dev;
    m_screenW = screenW;
    m_screenH = screenH;
    m_seen = m_textured = 0;
    m_texCursor = 0;
    m_rules.clear();
    LoadRulesFromIni();        // 规则要先于 AssignByType / LoadMap 读入，新文件才能按规则归类
    // 读回已记住的「幽灵项」名字（真桌面模式下 explorer 桌面不显示的 Shell 项），枚举时直接跳过
    m_ghostNames.clear();
    {
        FILE* gf = _wfopen(IniPath().c_str(), L"rb");
        if (gf) {
            char line[1024];
            while (fgets(line, sizeof(line), gf)) {
                if (strncmp(line, "@ghost|", 7) != 0) continue;
                char* p = line + 7;
                size_t len = strlen(p);
                while (len > 0 && (p[len - 1] == '\n' || p[len - 1] == '\r')) p[--len] = '\0';
                std::wstring g = Utf8ToWide(p, (int)len);
                for (wchar_t& c : g) c = (wchar_t)towlower(c);
                if (!g.empty()) m_ghostNames.insert(g);
            }
            fclose(gf);
        }
    }

    IShellFolder* desk = nullptr;
    if (FAILED(SHGetDesktopFolder(&desk)) || !desk) return false;

    IEnumIDList* en = nullptr;
    if (FAILED(desk->EnumObjects(nullptr, SHCONTF_FOLDERS | SHCONTF_NONFOLDERS, &en)) || !en) {
        desk->Release();
        return false;
    }

    // 去重：Shell 桌面枚举在虚拟桌面/OneDrive 重定向等场景下可能把同一项返回多次，
    // 导致桌面上出现成对的重复图标。用「解析路径 + 显示名」做大小写不敏感去重。
    std::set<std::wstring> seenPath, seenName;
    auto norm = [](std::wstring s) {
        for (wchar_t& c : s) c = (wchar_t)towlower(c);
        while (!s.empty() && s.back() == L'\\') s.pop_back();
        return s;
    };

    // 只保留「真的显示在桌面上」的东西：
    // ① 真实桌面文件夹（用户桌面 + 公共桌面）里的项；
    // ② 系统命名空间项（此电脑 / 回收站 / 网络 / 控制面板 / 用户文件夹）——
    //    它们的解析路径是 ::{CLSID}，不在 Desktop 目录下，但确实属于桌面。
    // 用户在「桌面图标设置」里关掉的命名空间项要尊重，读 HideDesktopIcons 判断。
    auto knownPath = [](REFKNOWNFOLDERID id) -> std::wstring {
        PWSTR p = nullptr;
        std::wstring out;
        if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) { out = p; CoTaskMemFree(p); }
        return out;
    };
    std::wstring roots[2] = { norm(knownPath(FOLDERID_Desktop)),
                              norm(knownPath(FOLDERID_PublicDesktop)) };
    // 桌面上的「用户文件夹」图标（显示名 = 用户名，解析路径 C:\Users\<名>，不是 Desktop 目录也不是 CLSID）：
    // 以前被过滤掉了，模型少这一项 → 真桌面摆放时它一直占着左上角第一格，把「此电脑」挤得整列错位。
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
            // 「显示用户文件」被用户在桌面图标设置里关掉时（HideDesktopIcons 里 UserFiles 的 CLSID = 1）不显示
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
            // 注册表里 HideDesktopIcons\NewStartPanel 的该 CLSID = 1 表示用户在桌面上关掉了它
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
                if (!onRealDesktop(np) && !nsOnDesktop(np)) {    // 不是桌面上的东西
                    CoTaskMemFree(pidl);
                    continue;
                }
                if (!seenPath.insert(np).second || !seenName.insert(nn).second) {
                    CoTaskMemFree(pidl);
                    continue;                       // 重复项，跳过
                }
                if (m_native && !m_ghostNames.empty() && !onRealDesktop(np)) {
                    // 已确认 explorer 桌面不显示的 Shell 项（网络 / 用户文件夹等）：
                    // 刷新时别再补回模型，否则会作为「新图标」反复追加占位，散放布局又出现空洞。
                    // 只对系统命名空间项生效：桌面目录里的真实文件即使同名也绝不能被当成幽灵跳过。
                    std::wstring low = nn;
                    for (wchar_t& c : low) c = (wchar_t)towlower(c);
                    if (m_ghostNames.count(low)) { CoTaskMemFree(pidl); continue; }
                }
                ++m_seen;
                const DWORD attr = GetFileAttributesW(pathBuf);

                DeskIcon item;
                item.name = nameBuf;
                item.path = pathBuf;
                item.isFolder = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
                item.cat  = CategoryOf(pathBuf, item.isFolder);
                // 与 Windows 桌面「排序方式 → 名称」完全一致的顺序：
                //   系统命名空间项（此电脑 / 回收站 / 用户文件夹…）固定在前且按 Shell 枚举顺序；
                //   其后是用户桌面的项，再后是公共桌面的项（C:\Users\Public\Desktop），两组各自按名称排。
                // （实测原生桌面 ListView 顺序 = 这个排列：此电脑, 回收站, CAD…, CorelDRAW…（公共） 之间
                //   夹着用户桌面项时并不是全局排序，而是按来源分组的。）
                if (!onRealDesktop(np)) item.nameGroup = 0;
                else if (!roots[1].empty() && np.compare(0, roots[1].size(), roots[1]) == 0 &&
                         np.size() > roots[1].size() && np[roots[1].size()] == L'\\') item.nameGroup = 2;
                else item.nameGroup = 1;
                item.nameOrder = m_seen;
                {
                    WIN32_FILE_ATTRIBUTE_DATA fad = {};
                    if (GetFileAttributesExW(pathBuf, GetFileExInfoStandard, &fad)) {
                        item.sortSize = ((long long)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
                        item.sortTime = ((unsigned long long)fad.ftLastWriteTime.dwHighDateTime << 32) |
                                        fad.ftLastWriteTime.dwLowDateTime;
                    }
                    if (item.isFolder) item.sortType = L"文件夹";
                    else {
                        const wchar_t* dot = wcsrchr(nameBuf, L'.');
                        if (dot && dot[1]) item.sortType = dot + 1;
                        else item.sortType = L"文件";
                    }
                }
                m_items.push_back(std::move(item));   // 位图稍后由 TextureStep 增量提取
            }
            CoTaskMemFree(pidl);
        }
    }
    en->Release();
    desk->Release();

    ScanApps();               // 本机已安装软件（开始菜单）→ Dock 默认显示全部

    // 默认分类只在「第一次运行」（还没有 icons.ini）时建一次。
    // 用户已经整理好的桌面（删掉/改过分类、只留自己的格子）重扫时绝不能把默认格子又塞回来，
    // 否则桌面上一出现新文件，就会凭空多出几个格子。
    const bool firstRun = (GetFileAttributesW(IniPath().c_str()) == INVALID_FILE_ATTRIBUTES);
    if (firstRun) EnsureGroups();
    for (auto& fn : m_fences) {
        if (!fn.title.srv && dev)
            fn.title.Build(dev, fn.name.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    }
    if (dev && !m_lpSearch.srv)
        m_lpSearch.Build(dev, L"搜索", 15, 120, 0, 0.80f, 0.82f, 0.86f, false, false);
    if (dev && !m_lpEmpty.srv)
        m_lpEmpty.Build(dev, L"没有找到匹配的应用", 16, 260, 0, 0.78f, 0.82f, 0.90f, false, false);
    if (dev && !m_sbText.srv)
        m_sbText.Build(dev, L"搜索本地文件或云文件", 15, 260, 0, 0.88f, 0.93f, 1.0f, false, false);
    if (dev && !m_sbHint.srv)
        m_sbHint.Build(dev, L"Ctrl+Alt+F", 12, 120, 0, 0.62f, 0.72f, 0.86f, false, false);
    m_sbQuery.clear();
    m_sbQueryText.Release();
    m_sbFocused = false;
    m_sbQueryDirty = true;
    m_lpTextDirty = true;

    std::vector<std::wstring> carryNew = m_newAuto;   // 还没在真桌面摆好的新图标：刷新期间继续保留待摆放标记
    m_newAuto.clear();
    int freshNew = 0;
    if (firstRun) {
        // 第一次运行（还没有 icons.ini）：按类型建立默认分类并整体排一次
        AssignByType();
        LoadMap(dev);
        ScanPortals();
        for (const auto& it : m_items)
            if (!it.manual && !it.portal && it.group >= 0) m_newAuto.push_back(it.name);
        LayoutFences();
        if (m_style == 1) ArrangeMacAll();
    } else {
        LoadMap(dev);
        // 旧格网（76×101 / 104×104）→ explorer 真实图标间距的迁移放在 ApplyExplorerGridMetrics → SetExplorerGrid 里：
        // 那里能实测到当前系统的图标间距，并且只在第一次迁移时整排一次（之后启动不重排）。
        ScanPortals();             // 文件夹门户：按配置读入源目录当前内容（归属已加载后才排进去）
        // 桌面上新出现的文件 / 图标（icons.ini 里没有记录、还没有摆放位置的）：
        // 不再自动归类进框，也不重排整个桌面 —— 统一散放并追加到「桌面图标最后一个」位置。
        // 其它已有图标保持 icons.ini 里的归属与坐标一动不动（真正按需整理：Organize / 规则编辑 / 手动）。
        for (auto& it : m_items) {
            if (it.portal) continue;
            if (!it.manual) it.group = -1;     // 未记录归属的新图标：保持散放（不自动进框）
            if (!it.manual && !it.hasPos) {    // 本次新出现、还没位置的：交给 AppendNewLoose 排到末尾
                ++freshNew;
                m_newAuto.push_back(it.name);
            }
        }
        // 增量布局：重建各框内容与框内位置，散放图标保留原坐标；新图标在布局末尾追加
        m_appendNewLayout = true;
        LayoutFences();
        m_appendNewLayout = false;
        if (m_style == 0) {
            // 兜底：LayoutFences 在个别状态下（例如拖动整理框/图标期间）会提前返回，
            // 没排到坐标的新图标绝不能留在 (0,0)——那里和「此电脑」重叠，点上去命中的是旧图标，
            // 新文件就表现为「拖不动」。这里补一次追加布局，保证每个新项都有独立坐标。
            bool anyUnplaced = false;
            for (const auto& it : m_items)
                if (!it.portal && it.group < 0 && !it.hasPos) { anyUnplaced = true; break; }
            if (anyUnplaced) AppendNewLoose();
        }
        if (m_style == 1) ArrangeMacAll(true);     // macOS 风格：右侧成列自动排（沿用本桌面已保存位置）
        // 上一次刷新发现、但主线程还没在真桌面摆到位的新图标：只要还在模型里就继续保留待摆放队列
        for (const auto& nm : carryNew) {
            bool present = false, dup = false;
            for (const auto& it : m_items) if (it.name == nm && it.group < 0) { present = true; break; }
            for (const auto& q : m_newAuto) if (q == nm) { dup = true; break; }
            if (present && !dup) m_newAuto.push_back(nm);
        }
        if (freshNew > 0) {
            char b[96];
            sprintf(b, "desktop: %d new item(s) appended at end, no relayout", freshNew);
            Dbg(b);
        }
        SaveMap();   // 新图标 / 被删除或改名的图标都同步写回 icons.ini，避免配置里残留过期项
    }
    // 同理：把刷新前缓存下来的图标纹理按路径接回去
    auto restoreTex = [&](DeskIcon& d, const std::wstring& key) -> bool {
        if (d.srv) return false;
        auto f = texCache.find(key);
        if (f == texCache.end()) return false;
        d.srv = f->second.srv;
        d.tex = f->second.tex;
        d.imgW = f->second.w;
        d.imgH = f->second.h;
        texCache.erase(f);
        return true;
    };
    for (auto& it : m_items) restoreTex(it, texKey(it.path));
    for (auto& ap : m_apps) restoreTex(ap, L"@app:" + texKey(ap.path));
    for (auto& kv : texCache) {
        if (kv.second.srv) kv.second.srv->Release();
        if (kv.second.tex) kv.second.tex->Release();
    }
    m_deskSig = CalcDeskSig();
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
    if (!dev) return;
    const DWORD t0 = GetTickCount();
    // 优先补「还没有图标纹理」的项（新出现在桌面的文件 / 上次提取失败）：
    // 以前提取失败只把游标往前推、永不重试，新文件一旦首次取图标失败就 srv=null，
    // Draw 直接跳过 → 图标看不见也点不中，看起来像新文件「拖不动」。现在按 600ms 退避重试。
    for (size_t i = 0; i < m_items.size(); ++i) {
        DeskIcon& item = m_items[i];
        if (item.srv) continue;
        const DWORD nowR = GetTickCount();
        if (item.texRetryAt && (LONG)(nowR - item.texRetryAt) < 0) continue;
        const bool allowThumb = (!m_native || item.portal);
        if (IconToTexture(dev, item.path, &item.tex, &item.srv, &item.imgW, &item.imgH, allowThumb)) {
            item.texRetryAt = 0;
            ++m_textured;
            if (!item.label.srv) {
                const int labelW = std::max(m_style == 1 ? 100 : 48, m_style == 1 ? 100 : m_cellW - 10);
                const std::wstring cap = WrapTwoLines(item.name, 12, labelW);
                item.label.Build(dev, cap.c_str(), 12, labelW, 0,
                                 1.0f, 1.0f, 1.0f, false, true);
                item.labelShadow.Build(dev, cap.c_str(), 12, labelW, 0,
                                       0.0f, 0.0f, 0.0f, false, true);
            }
        } else {
            item.texRetryAt = GetTickCount() + 600;
        }
        if ((int)(GetTickCount() - t0) >= budgetMs) return;
    }
    if (!Pending()) return;
    do {
        if (m_texCursor < (int)m_items.size()) {
            DeskIcon& item = m_items[m_texCursor];
            const bool hadTex = (item.srv != nullptr);
            // 真桌面模式普通图标由 explorer 绘制：只为搜索框保留普通图标，不再同步解大图缩略图
            const bool allowThumb = (!m_native || item.portal);
            bool haveTex = hadTex;
            if (!haveTex) {
                const DWORD nowC = GetTickCount();
                if (!(item.texRetryAt && (LONG)(nowC - item.texRetryAt) < 0)) {
                    haveTex = IconToTexture(dev, item.path, &item.tex, &item.srv, &item.imgW, &item.imgH, allowThumb);
                    if (haveTex) { item.texRetryAt = 0; ++m_textured; }
                    else item.texRetryAt = GetTickCount() + 600;
                }
            }
            if (haveTex) {
                if (!item.label.srv) {
                    // RDI 风格：格宽内自动折成两行，超出第二行才省略
                    const int labelW = std::max(m_style == 1 ? 100 : 48, m_style == 1 ? 100 : m_cellW - 10);
                    const std::wstring cap = WrapTwoLines(item.name, 12, labelW);
                    item.label.Build(dev, cap.c_str(), 12, labelW, 0,
                                     1.0f, 1.0f, 1.0f, false, true);
                    item.labelShadow.Build(dev, cap.c_str(), 12, labelW, 0,
                                           0.0f, 0.0f, 0.0f, false, true);
                }
            }
        } else {
            const int a = m_texCursor - (int)m_items.size();      // 本机软件图标 + 名字
            DeskIcon& app = m_apps[(size_t)a];
            const bool hadTex = (app.srv != nullptr);
            if (hadTex || IconToTexture(dev, app.path, &app.tex, &app.srv, &app.imgW, &app.imgH)) {
                if (!app.label.srv) {
                    const std::wstring cap = Ellipsize(app.name, 14, 128);
                    app.label.Build(dev, cap.c_str(), 13, 128, 0, 1.0f, 1.0f, 1.0f, false, true);
                    app.labelShadow.Build(dev, cap.c_str(), 13, 128, 0, 0.0f, 0.0f, 0.0f, false, true);
                }
            }
        }
        ++m_texCursor;
    } while (Pending() && (int)(GetTickCount() - t0) < budgetMs);
}

// 一次性全量刷新（菜单「刷新桌面图标」/ F5 / 右键刷新 / 重新扫描等明确的手动刷新场景用）
bool DesktopIcons::Refresh(ID3D11Device* dev, int screenW, int screenH)
{
    const bool ok = RefreshBegin(dev, screenW, screenH);
    // 手动刷新 = 用户明确要求「重排一下」：不管「自动排列 / 自动刷新」开关当前是勾是关，
    // 都强制按当前排序键（Windows 桌面「排序方式」；没设则按名称升序）把
    // ① 每个整理格子里的图标 ② 桌面散放图标（列优先紧凑填空、绕开格子） 整体排一遍，
    // 排完写回 icons.ini；真桌面模式再让主循环把真图标按新坐标摆过去。
    // 平时桌面文件变化走的是 RefreshBegin（不重排，新文件只追加在图标最后），只有这里才整体重排。
    if (ok && m_style == 0) {
        const bool savedAA = m_autoArrange;
        m_autoArrange = true;                       // 强制启用排序键（AutoArrangeSortKey 默认名称升序）
        m_appendNewLayout = false;
        for (auto& fn : m_fences) fn.scroll = 0;    // 重排后内容回到顶部
        ReflowLoose();
        LayoutFences();
        m_autoArrange = savedAA;
        SaveMap();
        if (m_native) m_layoutDirty = true;         // 真桌面：让主循环把真图标重新摆一遍
        Dbg("manual refresh: sorted all fences + loose icons");
    } else if (ok && m_style == 1) {
        ArrangeMacAll();
    }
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
    for (auto& fn : m_fences) fn.title.Release();
    m_fences.clear();
    m_lpSearch.Release();
    m_lpQueryText.Release();
    m_lpEmpty.Release();
    m_sbText.Release();
    m_sbHint.Release();
    m_sbQueryText.Release();
    m_sbQuery.clear();
    m_sbFocused = false;
    m_sbQueryDirty = false;
    m_roll = -1;
    m_lpView.clear();
    m_lpQuery.clear();
    m_lpTextDirty = true;
}

// ---------------------------------------------------------------- 分类与布局

void DesktopIcons::EnsureGroups()
{
    for (int i = 0; i < kDefaultGroupCount; ++i) {
        if (GroupByName(kDefaultGroups[i]) < 0) {
            IconFence fn;
            fn.name = kDefaultGroups[i];
            m_fences.push_back(fn);
        }
    }
}

int DesktopIcons::GroupByName(const std::wstring& n) const
{
    for (int i = 0; i < (int)m_fences.size(); ++i)
        if (m_fences[i].name == n) return i;
    return -1;
}

int DesktopIcons::GroupByNameCreate(const std::wstring& n)
{
    int gi = GroupByName(n);
    if (gi >= 0) return gi;
    IconFence fn;
    fn.name = n;
    if (m_dev) fn.title.Build(m_dev, n.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    m_fences.push_back(fn);
    return (int)m_fences.size() - 1;
}

void DesktopIcons::AssignByType()
{
    for (auto& it : m_items) {
        if (it.manual || it.portal) continue;
        // 先按用户规则（icons.ini @rule，顺序优先），没命中再按内置分类找「已经存在」的格子。
        // 这里一律 GroupByName（不自动新建）：桌面上新出现的文件不能擅自造出一个新格子，
        // 找不到对应格子就散放在桌面（group=-1），交给用户自己决定拖进哪个格子或新建格子。
        int gi = -1;
        for (const auto& r : m_rules) {
            if (!RuleMatches(r, it)) continue;
            gi = GroupByName(r.target);
            if (gi >= 0) break;      // 规则指向的格子已被删掉：不自动建回来，留给用户选择
        }
        if (gi < 0) gi = GroupByName(it.cat);
        if (gi < 0) gi = GroupByName(L"其他");
        it.group = gi;
    }
}

void DesktopIcons::PushUndo()
{
    std::vector<UndoItem> snap;
    snap.reserve(m_items.size());
    for (const auto& it : m_items) {
        if (it.portal) continue;
        snap.push_back({ it.path, it.group, it.manual });
    }
    m_undo.push_back(std::move(snap));
    if (m_undo.size() > 20) m_undo.erase(m_undo.begin());
}

bool DesktopIcons::UndoLast()
{
    if (m_undo.empty()) return false;
    std::vector<UndoItem> snap = std::move(m_undo.back());
    m_undo.pop_back();
    for (const auto& u : snap) {
        for (auto& it : m_items) {
            if (!it.portal && it.path == u.path) { it.group = u.group; it.manual = u.manual; break; }
        }
    }
    LayoutFences();
    if (m_style == 1) ArrangeMacAll();
    SaveMap();
    return true;
}

static std::wstring PreviewRulesText(const std::vector<DeskIcon>& items, const std::vector<AutoRule>& rules)
{
    if (rules.empty()) return L"还没有自动归类规则。请先「新增规则…」。";
    std::wstring out;
    int hits = 0, shown = 0;
    for (const auto& it : items) {
        if (it.portal || it.manual || it.path.empty()) continue;
        for (const auto& r : rules) {
            if (!RuleMatches(r, it)) continue;
            ++hits;
            if (shown < 40) {
                out += L"  " + it.name + L"   →   " + r.target + L"\n";
                ++shown;
            }
            break;
        }
    }
    if (hits == 0) return L"当前没有会被规则命中的桌面图标（未被手工固定的散放图标）。";
    std::wstring head = L"规则命中预览（只读，不会改动任何归属）\n\n";
    if (hits > shown) out += L"  … 其余 " + std::to_wstring(hits - shown) + L" 项省略\n";
    return head + out + L"\n共命中 " + std::to_wstring(hits) + L" 个图标";
}

std::wstring DesktopIcons::PreviewRules() const
{
    return PreviewRulesText(m_items, m_rules);
}

bool DesktopIcons::AddRule(const std::wstring& target, const std::wstring& exts,
                           const std::wstring& keywords, long long minBytes, int maxAgeDays)
{
    if (target.empty()) return false;
    PushUndo();
    AutoRule r;
    r.target   = target;
    r.exts     = exts;
    r.keywords = keywords;
    r.minBytes = minBytes < 0 ? 0 : minBytes;
    r.maxAgeDays = maxAgeDays < 0 ? 0 : maxAgeDays;
    m_rules.push_back(r);
    const int gi = GroupByNameCreate(target);
    // 立刻让桌面上当前还没被手工拖过的、符合新规则的图标归位
    int moved = 0;
    for (auto& it : m_items) {
        if (it.portal || it.manual) continue;
        if (!RuleMatches(r, it)) continue;
        it.group = gi;
        ++moved;
    }
    LayoutFences();
    SaveMap();
    char b[256];
    char tgt[128] = {};
    WideCharToMultiByte(CP_UTF8, 0, target.c_str(), -1, tgt, sizeof(tgt), nullptr, nullptr);
    sprintf(b, "rule: added -> '%s' (matched %d existing loose/new icons, total rules %d)", tgt, moved, (int)m_rules.size());
    FenceDbg("%s\n", b);
    return true;
}

void DesktopIcons::ApplyRules()
{
    PushUndo();
    AssignByType();
    LayoutFences();
    SaveMap();
}

bool DesktopIcons::SetRule(int idx, const AutoRule& in)
{
    if (idx < 0 || idx >= (int)m_rules.size() || in.target.empty()) return false;
    PushUndo();
    AutoRule r = in;
    if (r.minBytes < 0) r.minBytes = 0;
    if (r.maxAgeDays < 0) r.maxAgeDays = 0;
    m_rules[idx] = r;
    const int gi = GroupByNameCreate(r.target);
    // 规则变了：没被手工拖过的图标里，现在命中这条规则的都收进新目标格（不反向移出，避免误伤）
    int moved = 0;
    for (auto& it : m_items) {
        if (it.portal || it.manual) continue;
        if (!RuleMatches(r, it)) continue;
        if (it.group != gi) { it.group = gi; ++moved; }
    }
    LayoutFences();
    SaveMap();
    FenceDbg("rule: updated -> index %d (matched %d icons, total rules %d)\n", idx, moved, (int)m_rules.size());
    return true;
}

bool DesktopIcons::RemoveRule(int idx)
{
    if (idx < 0 || idx >= (int)m_rules.size()) return false;
    m_rules.erase(m_rules.begin() + idx);
    SaveMap();
    FenceDbg("rule: removed -> index %d (total rules %d)\n", idx, (int)m_rules.size());
    return true;
}

bool DesktopIcons::MoveRule(int from, int to)
{
    const int n = (int)m_rules.size();
    if (from < 0 || from >= n || to < 0 || to >= n || from == to) return false;
    PushUndo();
    AutoRule r = m_rules[from];
    m_rules.erase(m_rules.begin() + from);
    m_rules.insert(m_rules.begin() + to, r);
    // 优先级变了：让还没被手工摆放过的图标按新顺序重新匹配（icons.ini 里记录过的归属不受影响）
    AssignByType();
    LayoutFences();
    SaveMap();
    FenceDbg("rule: moved %d -> %d (total rules %d)\n", from, to, (int)m_rules.size());
    return true;
}

// ---------------------------------------------------------------- 文件夹门户

void DesktopIcons::ClearPortalItems()
{
    bool any = false;
    for (auto& it : m_items) if (it.portal) { ReleaseItem(it); any = true; }
    if (!any) return;
    m_items.erase(std::remove_if(m_items.begin(), m_items.end(),
                                 [](const DeskIcon& d) { return d.portal; }),
                  m_items.end());
}

void DesktopIcons::ScanPortals()
{
    ClearPortalItems();
    int firstNew = -1;
    for (int fi = 0; fi < (int)m_fences.size(); ++fi) {
        IconFence& fn = m_fences[fi];
        if (fn.portalPath.empty()) continue;
        std::wstring dir = WinPath(fn.portalView.empty() ? fn.portalPath : fn.portalView);
        DWORD attr = GetFileAttributesW(dir.c_str());
        if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) {
            if (dir != fn.portalPath) { fn.portalView = fn.portalPath; dir = fn.portalPath; attr = GetFileAttributesW(dir.c_str()); }
            if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
        }
        WIN32_FIND_DATAW fd = {};
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
            DeskIcon it;
            std::wstring disp = fd.cFileName;
            const size_t dot = disp.find_last_of(L'.');
            std::wstring extLow;
            if (dot != std::wstring::npos) {
                extLow = LowerStr(disp.substr(dot + 1));
                if (extLow == L"lnk" || extLow == L"url") disp = disp.substr(0, dot);
            }
            it.name = disp;
            it.path = dir + L"\\" + fd.cFileName;
            it.isFolder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            it.group = fi;
            it.manual = true;
            it.portal = true;
            it.cat = CategoryOf(it.path, it.isFolder);
            it.sortSize = ((long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            it.sortTime = ((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            if (it.isFolder) it.sortType = L"文件夹";
            else it.sortType = extLow.empty() ? L"文件" : extLow;
            if (firstNew < 0) firstNew = (int)m_items.size();
            m_items.push_back(std::move(it));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (firstNew >= 0 && m_texCursor > firstNew) m_texCursor = firstNew;
}

bool DesktopIcons::AddPortalFence(const std::wstring& rawPath, float px, float py)
{
    std::wstring path = WinPath(rawPath);
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    // 名称取路径最后一段（盘符根目录用盘符）
    std::wstring base = path;
    const size_t pos = base.find_last_of(L"\\/");
    if (pos != std::wstring::npos && pos + 1 < base.size()) base = base.substr(pos + 1);
    if (base.empty()) base = L"文件夹门户";
    std::wstring nm = base;
    for (int n = 2; GroupByName(nm) >= 0 && n < 500; ++n) {
        wchar_t b[320] = {};
        swprintf(b, 320, L"%ls (%d)", base.c_str(), n);
        nm = b;
    }
    IconFence fn;
    fn.name = nm;
    fn.custom = true;
    fn.portalPath = path;
    fn.portalView = path;
    fn.w = (float)(m_pad * 2 + 3 * m_cellW);
    fn.h = (float)m_titleH + CellTopGap() + 2 * m_cellH + CellBotGap();
    fn.x = ClampF(px - fn.w * 0.5f, (float)m_marginX, std::max((float)m_marginX, (float)m_screenW - fn.w - (float)m_marginX));
    fn.y = ClampF(py - fn.h * 0.5f, (float)(m_marginY + m_titleH), std::max((float)m_marginY, (float)m_screenH - fn.h - (float)m_marginY));
    if (m_dev) fn.title.Build(m_dev, nm.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    m_fences.push_back(fn);
    ScanPortals();
    LayoutFences();
    SaveMap();
    return true;
}

bool DesktopIcons::SetFencePortal(int idx, const std::wstring& rawPath)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return false;
    std::wstring path = WinPath(rawPath);
    while (path.size() > 3 && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    DWORD attr = GetFileAttributesW(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || !(attr & FILE_ATTRIBUTE_DIRECTORY)) return false;
    IconFence& fn = m_fences[idx];
    // 原格子里的桌面图标放回桌面（不删文件），之后由门户内容接管这个格子
    for (auto& it : m_items) if (!it.portal && it.group == idx) { it.group = -1; it.manual = false; }
    fn.portalPath = path;
    fn.portalView = path;
    fn.custom = true;
    ScanPortals();
    LayoutFences();
    SaveMap();
    return true;
}

void DesktopIcons::ClearFencePortal(int idx)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    m_fences[idx].portalPath.clear();
    m_fences[idx].portalView.clear();
    ScanPortals();
    LayoutFences();
    SaveMap();
}

bool DesktopIcons::PortalBack(int idx)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return false;
    IconFence& fn = m_fences[idx];
    if (fn.portalPath.empty()) return false;
    std::wstring v = fn.portalView.empty() ? fn.portalPath : fn.portalView;
    if (v.size() <= fn.portalPath.size()) return false;
    const size_t p = v.find_last_of(L"\\/");
    if (p == std::wstring::npos) return false;
    std::wstring up = v.substr(0, p);
    if (up.size() < fn.portalPath.size()) up = fn.portalPath;
    if (up == v) return false;
    fn.portalView = up;
    ScanPortals();
    LayoutFences();
    SaveMap();
    return true;
}

void DesktopIcons::PortalOpenRoot(int idx) const
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    const IconFence& fn = m_fences[idx];
    if (!fn.portalPath.empty()) ShellOpenPath(fn.portalPath);
}

// ---- 真实文件夹抽屉 ----
static bool DrawerSafeFolderName(const std::wstring& in, std::wstring& out)
{
    std::wstring s;
    for (wchar_t c : in) {
        if (c < 32) continue;
        if (wcschr(L"<>:\"/\\|?*", c)) continue;
        s.push_back(c);
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();
    while (!s.empty() && s.front() == L' ') s.erase(s.begin());
    if (s.empty()) return false;
    out = s;
    return true;
}

int DesktopIcons::FenceMoveableFileCount(int fenceIdx) const
{
    if (fenceIdx < 0 || fenceIdx >= (int)m_fences.size()) return 0;
    int c = 0;
    for (int i : m_fences[fenceIdx].items) {
        if (i < 0 || i >= (int)m_items.size()) continue;
        const DeskIcon& it = m_items[i];
        if (it.portal || it.isFolder || it.path.empty() || IsNamespacePath(it.path)) continue;
        const DWORD a = GetFileAttributesW(it.path.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY)) ++c;
    }
    return c;
}

bool DesktopIcons::CreateDrawer(int fenceIdx, const std::wstring& folderName, bool moveItems,
                                std::wstring& outDir, int& movedCount)
{
    movedCount = 0;
    if (fenceIdx < 0 || fenceIdx >= (int)m_fences.size()) return false;
    std::wstring safe;
    if (!DrawerSafeFolderName(folderName, safe)) return false;
    PWSTR docs = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &docs)) || !docs) return false;
    std::wstring base = std::wstring(docs) + L"\\3A桌面抽屉";
    CoTaskMemFree(docs);
    CreateDirectoryW(base.c_str(), nullptr);
    std::wstring dir = base + L"\\" + safe;
    for (int n = 2; n < 500; ++n) {
        if (GetFileAttributesW(dir.c_str()) == INVALID_FILE_ATTRIBUTES) break;
        wchar_t b[600] = {};
        swprintf_s(b, L"%ls\\%ls (%d)", base.c_str(), safe.c_str(), n);
        dir = b;
    }
    if (!CreateDirectoryW(dir.c_str(), nullptr) && GetLastError() != ERROR_ALREADY_EXISTS) return false;
    IconFence& fn = m_fences[fenceIdx];

    std::vector<int> src;
    if (moveItems) {
        for (int i : fn.items) {
            if (i < 0 || i >= (int)m_items.size()) continue;
            const DeskIcon& it = m_items[i];
            if (it.portal || it.isFolder || it.path.empty() || IsNamespacePath(it.path)) continue;
            const DWORD a = GetFileAttributesW(it.path.c_str());
            if (a == INVALID_FILE_ATTRIBUTES || (a & FILE_ATTRIBUTE_DIRECTORY)) continue;
            src.push_back(i);
        }
    }
    for (int i : src) {
        const DeskIcon& it = m_items[i];
        const size_t sl = it.path.find_last_of(L"\\/");
        if (sl == std::wstring::npos) continue;
        const std::wstring fname = it.path.substr(sl + 1);
        if (fname.empty()) continue;
        std::wstring dst = dir + L"\\" + fname;
        for (int n = 1; n < 500 && GetFileAttributesW(dst.c_str()) != INVALID_FILE_ATTRIBUTES; ++n) {
            const size_t dot = fname.find_last_of(L'.');
            wchar_t b[700] = {};
            if (dot != std::wstring::npos && dot > 0)
                swprintf_s(b, L"%ls\\%ls (%d)%ls", dir.c_str(), fname.substr(0, dot).c_str(), n, fname.substr(dot).c_str());
            else
                swprintf_s(b, L"%ls\\%ls (%d)", dir.c_str(), fname.c_str(), n);
            dst = b;
        }
        if (!CopyFileW(it.path.c_str(), dst.c_str(), TRUE)) continue;
        // 复制后校验文件大小，确认一致才把原文件移入回收站（可还原）
        WIN32_FILE_ATTRIBUTE_DATA fa = {}, fb = {};
        const bool gotA = GetFileAttributesExW(it.path.c_str(), GetFileExInfoStandard, &fa) != FALSE;
        const bool gotB = GetFileAttributesExW(dst.c_str(), GetFileExInfoStandard, &fb) != FALSE;
        if (!(gotA && gotB && fa.nFileSizeHigh == fb.nFileSizeHigh && fa.nFileSizeLow == fb.nFileSizeLow)) {
            DeleteFileW(dst.c_str());
            continue;
        }
        std::wstring from = it.path;
        from.push_back(L'\0');
        SHFILEOPSTRUCTW op = {};
        op.wFunc  = FO_DELETE;
        op.pFrom  = from.c_str();
        op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
        SHFileOperationW(&op);
        // SHFileOperation 的返回值并不可靠（实测有成功仍返回 2）；直接看原文件是否还在：
        // 还在（被占用 / 无权限 / 用户取消）就删掉刚复制的抽屉副本，避免同一文件同时出现在桌面和抽屉里。
        if (GetFileAttributesW(it.path.c_str()) != INVALID_FILE_ATTRIBUTES) {
            DeleteFileW(dst.c_str());
            continue;
        }
        if (!op.fAnyOperationsAborted) ++movedCount;
    }

    // 整理框变成真实文件夹抽屉：原先散在框里的桌面图标放回桌面
    for (auto& it : m_items) {
        if (!it.portal && it.group == fenceIdx) { it.group = -1; it.manual = false; }
    }
    fn.portalPath = dir;
    fn.portalView = dir;
    fn.custom = true;
    if (fn.name.empty()) fn.name = safe;
    ScanPortals();
    LayoutFences();
    SaveMap();
    outDir = dir;
    return true;
}

void DesktopIcons::MoveItemToGroup(int idx, int group)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    if (group < 0 || group >= (int)m_fences.size()) return;
    m_items[idx].group  = group;
    m_items[idx].manual = true;
    LayoutFences();
}

// 把图标从框里放出来，直接摆在桌面上（自由位置）
void DesktopIcons::DetachIcon(int idx, float px, float py)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    DeskIcon& it = m_items[idx];
    const float wl = (m_workW > 0) ? m_workL : 0.0f;
    const float wt = (m_workT > 0) ? m_workT : 0.0f;
    const float ww = (m_workW > 0) ? m_workW : (float)m_screenW;
    const float wh = (m_workH > 0) ? m_workH : (float)m_screenH;
    it.group = -1;
    it.manual = true;
    it.x = ClampF(px - m_cellW * 0.5f, wl, wl + ww - m_cellW);
    it.y = ClampF(py - m_cellH * 0.5f, wt, wt + wh - m_cellH);
    it.hasPos = true;
    if (!m_autoLoose) PlaceLooseAt(idx, px, py);
    LayoutFences();
}

void DesktopIcons::Organize()
{
    PushUndo();
    EnsureGroups();
    // 「整理桌面图标」= 按当前规则与内置分类（含 游戏 / 软件 自动识别）重新归类全部图标，
    // 否则上一次保存后所有图标都会被当成手动摆放（manual）而永远不再被整理移动。
    for (auto& it : m_items) if (!it.portal) it.manual = false;
    AssignByType();
    if (m_style == 1) { ArrangeMacAll(); return; }
    // 「整理桌面图标」= 明确要排一遍：同手动刷新，强制按排序键把格子内 + 散放图标整体排齐；
    // 没勾自动排列时也排一次（否则只收空洞、不换位，看起来像没反应）。
    const bool savedAA = m_autoArrange;
    m_autoArrange = true;
    for (auto& fn : m_fences) fn.scroll = 0;
    ReflowLoose();
    LayoutFences();
    m_autoArrange = savedAA;
}

static int CompareDeskName(const DeskIcon& a, const DeskIcon& b);

void DesktopIcons::SetExplorerSort(int key, bool desc)
{
    if (key == m_sortKey && desc == m_sortDesc) return;
    if (m_items.empty()) return;   // 图标尚未加载完成，别提前记住状态
    m_sortKey = key;
    m_sortDesc = desc;
    // 散放在桌面上的图标也按同一排序规则重排到原有位置（保持桌面网格位置不变，只换图标顺序）
    auto lessByKey = [&](int a, int b) {
        const DeskIcon& ia = m_items[a];
        const DeskIcon& ib = m_items[b];
        int c = 0;
        if (key == 0) c = CompareDeskName(ia, ib);
        else if (key == 1) c = (ia.sortSize < ib.sortSize) ? -1 : (ia.sortSize > ib.sortSize ? 1 : 0);
        else if (key == 2) c = _wcsicmp(ia.sortType.c_str(), ib.sortType.c_str());
        else if (key == 3) c = (ia.sortTime < ib.sortTime) ? -1 : (ia.sortTime > ib.sortTime ? 1 : 0);
        if (desc) c = -c;
        if (c != 0) return c < 0;
        return CompareDeskName(ia, ib) < 0;
    };
    std::vector<int> loose;
    for (int i = 0; i < (int)m_items.size(); ++i)
        if (m_items[i].group < 0 && m_items[i].hasPos) loose.push_back(i);
    std::vector<std::pair<float, float>> slots;
    slots.reserve(loose.size());
    for (int i : loose) slots.push_back({ m_items[i].x, m_items[i].y });
    std::sort(slots.begin(), slots.end(), [](const std::pair<float, float>& a, const std::pair<float, float>& b) {
        if (std::fabs(a.second - b.second) > 20.0f) return a.second < b.second;
        return a.first < b.first;
    });
    std::stable_sort(loose.begin(), loose.end(), lessByKey);
    for (size_t i = 0; i < loose.size() && i < slots.size(); ++i) {
        m_items[loose[i]].x = slots[i].first;
        m_items[loose[i]].y = slots[i].second;
    }
    LayoutFences();
}

// ---------------------------------------------------------------- explorer 图标格网
// explorer 手动摆放图标时，会把 LVM_SETITEMPOSITION 的坐标吸附到它自己的格网：x = ox + gw*k, y = oy + gh*r
// （本机实测 gw/gh = 76/98，原点 (14,2)；自动排列开着时读回来是另一套相位 (0,5)，所以必须先关掉再读）。
// 模型里所有坐标（框位置、框内格子、散放格子）都直接摆在这套格点上：Tidy 写过去是精确命中，零偏移。
float DesktopIcons::GridSnapX(float x) const
{
    if (!m_gridValid || m_cellW <= 0) return x;
    return (float)m_gridOX + (float)m_cellW * floorf((x - (float)m_gridOX) / (float)m_cellW + 0.5f);
}

float DesktopIcons::GridSnapY(float y) const
{
    if (!m_gridValid || m_cellH <= 0) return y;
    return (float)m_gridOY + (float)m_cellH * floorf((y - (float)m_gridOY) / (float)m_cellH + 0.5f);
}

void DesktopIcons::SetExplorerGrid(int ox, int oy, int gw, int gh)
{
    if (gw < 48 || gw > 240 || gh < 48 || gh > 260) return;
    const int nox = ((ox % gw) + gw) % gw;
    const int noy = ((oy % gh) + gh) % gh;
    const bool firstAlign = !m_gridValid;
    const bool sizeChanged = firstAlign || m_cellW != gw || m_cellH != gh;
    // 上次保存格网时记下的间距（0 = 老配置没记）和这次实测不一致 → 系统图标间距真的变了
    const bool spacingChanged = (m_savedGridW > 0 && m_savedGridH > 0 &&
                                 (m_savedGridW != gw || m_savedGridH != gh));
    m_cellW = gw;
    m_cellH = gh;
    m_gridOX = nox;
    m_gridOY = noy;
    m_gridValid = true;
    if (m_style != 0) return;
    if (m_native) {
        if (sizeChanged) {
            ReflowLoose();     // 先按新格网重排散放图标（旧坐标这时已不可信，不能再拿来给框避让）
            LayoutFences();    // 再重算框的尺寸、位置和框内图标格点
        }
        return;
    }
    // 自绘桌面：格网间距和原桌面一致（LVM_GETITEMSPACING 实测，如 76×98），不再用偏大的 104×104。
    // 只在「第一次从旧格网迁移」或「系统间距真的变了（改 DPI / 任务栏高度）」时整体重排一次；
    // 之后每次启动保留 icons.ini 里的坐标（新文件只追加在末尾，只有手动刷新才排齐）。
    if (m_gridVer < 3 || (sizeChanged && spacingChanged)) {
        m_gridVer = 3;
        ReflowLoose();
        LayoutFences();
        SaveMap();
    }
}

// 自绘桌面用的紧凑格网（76×90）：以前 104×104 的格子里图标之间空一大片，整理框看着很松散。
// 只做一次迁移（@grid 版本升到 4）：旧版按 104 格距存下来的锁定整理框会按新格距重算尺寸，
// 避免图标缩在左上角、框右下留出大片空白；散放图标也一起收拢一次，之后保持用户摆好的位置。
void DesktopIcons::EnsureCompactGrid(int gw, int gh)
{
    if (gw < 48 || gw > 240 || gh < 48 || gh > 260) return;
    const bool changed = (m_gridVer < 4) || m_cellW != gw || m_cellH != gh;
    m_cellW = gw;
    m_cellH = gh;
    m_gridOX = 0;
    m_gridOY = 0;
    m_gridValid = true;
    if (m_style != 0 || !changed) return;
    m_gridVer = 4;
    for (size_t fi = 0; fi < m_fences.size(); ++fi) {
        IconFence& fn = m_fences[fi];
        if (!fn.custom || !fn.locked || fn.viewMode != 0 || !fn.portalPath.empty()) continue;   // 只收拾旧版自动生成的锁定格子
        int n = 0;
        for (const auto& it : m_items) if (!it.portal && it.group == (int)fi) ++n;
        if (n <= 0) continue;
        int cols = std::max(1, (int)((fn.w - (float)(m_pad * 2)) / (float)gw));
        const int rows = (n + cols - 1) / cols;
        fn.w = (float)(m_pad * 2 + cols * gw);
        fn.h = (float)m_titleH + CellTopGap() + (float)(rows * gh) + CellBotGap();
    }
    ReflowLoose();
    LayoutFences();
    SaveMap();
    char dbg[96];
    sprintf(dbg, "compact grid %dx%d fences=%d", gw, gh, (int)m_fences.size());
    Dbg(dbg);
}

// 「按名称排序」比较器：与 Windows 原生桌面一致 —— 先命名空间项（保持系统枚举顺序），
// 再用户桌面文件（StrCmpLogicalW：数字/英文在前、中文按拼音），最后公共桌面文件。
static int CompareDeskName(const DeskIcon& a, const DeskIcon& b)
{
    if (a.nameGroup != b.nameGroup) return a.nameGroup < b.nameGroup ? -1 : 1;
    if (a.nameGroup == 0 && a.nameOrder != b.nameOrder)
        return a.nameOrder < b.nameOrder ? -1 : 1;
    const int c = StrCmpLogicalW(a.name.c_str(), b.name.c_str());
    if (c != 0) return c;
    const int r = a.name.compare(b.name);
    return r < 0 ? -1 : (r > 0 ? 1 : 0);
}

// 图标排序比较器（key：0 名称 1 大小 2 类型 3 修改时间；desc 降序；同值按名称兜底保证稳定）
static bool DeskIconLess(const DeskIcon& ia, const DeskIcon& ib, int key, bool desc)
{
    int c = 0;
    if (key == 1) c = (ia.sortSize < ib.sortSize) ? -1 : (ia.sortSize > ib.sortSize ? 1 : 0);
    else if (key == 2) c = _wcsicmp(ia.sortType.c_str(), ib.sortType.c_str());
    else if (key == 3) c = (ia.sortTime < ib.sortTime) ? -1 : (ia.sortTime > ib.sortTime ? 1 : 0);
    else c = CompareDeskName(ia, ib);
    if (c == 0) return CompareDeskName(ia, ib) < 0;
    return desc ? c > 0 : c < 0;
}

// 自动排列用的排序键：优先跟随系统桌面的「排序方式」，没设就按名称升序
static void AutoArrangeSortKey(int sysKey, bool sysDesc, int& key, bool& desc)
{
    key  = (sysKey >= 0) ? sysKey : 0;
    desc = (sysKey >= 0) ? sysDesc : false;
}

void DesktopIcons::LayoutFences()
{
    if (m_style == 1) {                 // macOS 显示方式：不摆框，图标由 ArrangeMacAll 摆
        GetWorkArea(m_workL, m_workT, m_workW, m_workH);
        return;
    }

    // 真桌面（native）模式：图标是 explorer 的真图标，没法被我们藏起来或压成 30px 列表行。
    // 「缩小」「紧凑列表」在这个模式下没有意义还会把图标摆乱，一律按普通展开的网格框处理。
    if (m_native) {
        for (auto& fn : m_fences) {
            fn.collapsed = false;
            if (fn.viewMode != 0) fn.viewMode = 0;
        }
    }

    for (auto& fn : m_fences) fn.items.clear();

    std::vector<int> order(m_items.size());
    for (int i = 0; i < (int)order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        const DeskIcon& ia = m_items[a];
        const DeskIcon& ib = m_items[b];
        if (ia.group != ib.group) return ia.group < ib.group;
        if (m_sortKey >= 0) {
            int c = 0;
            if (m_sortKey == 0) c = CompareDeskName(ia, ib);
            else if (m_sortKey == 1) c = (ia.sortSize < ib.sortSize) ? -1 : (ia.sortSize > ib.sortSize ? 1 : 0);
            else if (m_sortKey == 2) c = _wcsicmp(ia.sortType.c_str(), ib.sortType.c_str());
            else if (m_sortKey == 3) c = (ia.sortTime < ib.sortTime) ? -1 : (ia.sortTime > ib.sortTime ? 1 : 0);
            if (m_sortDesc) c = -c;
            if (c != 0) return c < 0;
        }
        return false;   // 未指定排序方式时保持原有排列顺序
    });

    for (int i : order) {
        int gi = m_items[i].group;
        if (gi < 0) continue;                       // 散放在桌面上的图标不归任何框
        if (gi >= (int)m_fences.size()) { gi = (int)m_fences.size() - 1; m_items[i].group = gi; }
        m_items[i].slot = (int)m_fences[gi].items.size();
        m_fences[gi].items.push_back(i);
    }

    // 每个格子自己的排序方式（右键 → 排序方式，存 icons.ini 的 # 行第 9/10 列）：
    // 只影响本格 items 的先后顺序 → 落到格子里哪一格由它决定（真桌面模式下就是真图标摆到哪）。
    // Windows「自动排列图标」勾着时（m_autoArrange），没单独设排序的格子也按系统排序（默认名称）排齐。
    for (auto& fn : m_fences) {
        if (fn.items.size() < 2) continue;
        int key = fn.sortKey;
        bool desc = fn.sortDesc;
        if (key < 0) {
            if (!m_autoArrange) continue;
            AutoArrangeSortKey(m_sortKey, m_sortDesc, key, desc);
        }
        std::stable_sort(fn.items.begin(), fn.items.end(), [&](int a, int b) {
            return DeskIconLess(m_items[a], m_items[b], key, desc);
        });
        for (size_t k = 0; k < fn.items.size(); ++k) m_items[fn.items[k]].slot = (int)k;
    }

    // 统一宽度、逐行铺排；所有盒子都限制在“工作区”内（不含任务栏），且互不重叠
    float workL = 0.0f, workT = 0.0f, workW = (float)m_screenW, workH = (float)m_screenH;
    GetWorkArea(workL, workT, workW, workH);
    workT += m_topInset;                       // 顶部菜单栏让位
    workH -= m_topInset;
    m_workL = workL; m_workT = workT; m_workW = workW; m_workH = workH;

    // 真桌面模式：explorer 的「将图标与网格对齐」(FWF_SNAPTOGRID) 已由 main.cpp 统一关闭，
    // LVM_SETITEMPOSITION 写过去的任意坐标都不会再被吸附。于是模型不需要迁就 explorer 的格点，
    // 直接用和自绘模式同一套布局（框从工作区顶部 marginY 起排、散放图标也从顶部起排），
    // 不再为了把框底对齐 explorer 整行格点而把框/图标整体往下推一整行（顶部 60~100px 空白）。
    const bool lattice = false;
    const float gTop = CellTopGap();
    const float gBot = CellBotGap();
    // 框左上角吸附：让框里第一个图标格落在 (m_gridOX + k*gw, m_gridOY + r*gh)
    auto snapBoxX = [&](float bx) {
        if (!lattice) return bx;
        return (float)m_gridOX + (float)m_cellW * floorf((bx + (float)m_pad - (float)m_gridOX) / (float)m_cellW + 0.5f) - (float)m_pad;
    };
    auto snapBoxY = [&](float by) {
        if (!lattice) return by;
        return (float)m_gridOY + (float)m_cellH * floorf((by + (float)m_titleH + gTop - (float)m_gridOY) / (float)m_cellH + 0.5f)
               - (float)m_titleH - gTop;
    };

    const int maxCols = std::max(1, (int)((workW - m_marginX * 2 + m_gap) / (m_cellW + m_gap)));
    const int maxRows = std::max(1, (int)((workH - m_marginY * 2 - m_titleH - gTop - gBot) / m_cellH));

    const float boxW = (float)(m_pad * 2 + m_perRow * m_cellW);
    float colX = workL + m_marginX;
    float curY = workT + m_marginY;
    float lastW = boxW;

    struct Box { float x, y, w, h; };
    std::vector<Box> placed;

    // 盒子之间至少留 6px：边框和文字都不能互相压住
    auto boxFree = [&](float x, float y, float w, float h) {
        if (x < workL - 0.5f || y < workT - 0.5f ||
            x + w > workL + workW + 0.5f || y + h > workT + workH + 0.5f) return false;
        for (const Box& b : placed)
            if (x < b.x + b.w + 6.0f && x + w + 6.0f > b.x &&
                y < b.y + b.h + 6.0f && y + h + 6.0f > b.y) return false;
        // 真桌面模式：还要避开散放图标占着的格子。否则新出现的自动分类框（例如第一次收到 mp4 时的"影音"）
        // 会被放到左上角散放列上——框里图标和散放图标在模型里抢同一个格子，explorer 互相挤，Tidy 永远不收敛。
        if (m_native) {
            for (const auto& it : m_items) {
                if (it.group >= 0 || !it.hasPos) continue;
                if (x < it.x + m_cellW + 4.0f && x + w + 4.0f > it.x &&
                    y < it.y + m_cellH + 4.0f && y + h + 4.0f > it.y) return false;
            }
        }
        return true;
    };

    // 先试原位置，再按图标格扫描，取离期望位置最近且不重叠的落点。
    // 这样一来锁定的框可以先落位，其他框自动绕开，而不是把锁定框挤走。
    auto findSpot = [&](float wantX, float wantY, float w, float h,
                        float& outX, float& outY) {
        wantX = ClampF(wantX, workL + m_marginX, workL + workW - w - m_marginX);
        wantY = ClampF(wantY, workT + m_marginY, workT + workH - h - m_marginY);
        float bestX = wantX, bestY = wantY, bestD = 1e18f;
        bool found = false;
        auto tryAt = [&](float x, float y) {
            if (!boxFree(x, y, w, h)) return;
            const float dx = x - wantX, dy = y - wantY;
            const float d = dx * dx + dy * dy;
            if (!found || d < bestD) { bestD = d; bestX = x; bestY = y; found = true; }
        };
        if (lattice) {
            // native：候选落点 = 框左上角的格网相位 + 整数格步进（整框吸附，框和图标同相位）
            const float sx = snapBoxX(wantX), sy = snapBoxY(wantY);
            tryAt(sx, sy);
            const float bx0 = (float)m_gridOX - (float)m_pad;
            const float by0 = (float)m_gridOY - (float)m_titleH - gTop;
            const int cols = std::max(1, (int)(workW / (float)m_cellW) + 3);
            const int rows = std::max(1, (int)(workH / (float)m_cellH) + 3);
            for (int r = 0; r < rows; ++r)
                for (int c = 0; c < cols; ++c)
                    tryAt(bx0 + c * (float)m_cellW, by0 + r * (float)m_cellH);
        } else {
            tryAt(wantX, wantY);
            const int cols = std::max(1, (int)((workW - m_marginX * 2) / m_cellW) + 1);
            const int rows = std::max(1, (int)((workH - m_marginY * 2) / m_cellH) + 1);
            for (int r = 0; r < rows; ++r)
                for (int c = 0; c < cols; ++c)
                    tryAt(workL + m_marginX + c * (float)m_cellW,
                          workT + m_marginY + r * (float)m_cellH);
        }
        outX = found ? bestX : wantX;
        outY = found ? bestY : wantY;
    };

    // 落位顺序：锁定的框 → 手工摆放的框 → 自动顺排的框
    std::vector<int> fenceOrder;
    for (int i = 0; i < (int)m_fences.size(); ++i)
        if (m_fences[i].locked) fenceOrder.push_back(i);
    for (int i = 0; i < (int)m_fences.size(); ++i)
        if (!m_fences[i].locked && m_fences[i].custom) fenceOrder.push_back(i);
    for (int i = 0; i < (int)m_fences.size(); ++i)
        if (!m_fences[i].locked && !m_fences[i].custom) fenceOrder.push_back(i);

    for (int fi : fenceOrder) {
        IconFence& fn = m_fences[fi];
        const int n = (int)fn.items.size();
        if (n == 0 && !fn.custom) { fn.w = fn.h = 0.0f; continue; }
        if (n == 0 && fn.custom) {
            // 新建的空格子：保持尺寸可见
            if (fn.w <= 0) fn.w = (float)(m_pad * 2 + 2 * m_cellW);
            if (fn.h <= 0) fn.h = (float)m_titleH + gTop + m_cellH + gBot;
        }

        const bool listView = (fn.viewMode == 1);
        const bool resizing = (m_dragMode == 2 && m_dragFence >= 0 &&
                               &fn == &m_fences[m_dragFence]);

        int cols = m_perRow, rows = 1;
        if (listView) {
            cols = 1;
            rows = n;
            if (!fn.custom && !resizing) {
                fn.w = 236.0f;
                fn.h = (float)(m_titleH + m_pad + rows * 30 + 4);
                fn.scroll = 0;
            } else {
                fn.w = ClampF(fn.w, 170.0f, std::max(170.0f, workW - m_marginX * 2));
                if (!resizing)
                    fn.h = ClampF(fn.h, (float)(m_titleH + m_pad + 30 + 4),
                                  std::max((float)(m_titleH + m_pad + 30 + 4), workH - m_marginY * 2));
                const float contentH = fn.h - (float)m_titleH - gTop - gBot;
                const int visRows = std::max(1, (int)(contentH / 30.0f));
                const int maxScroll = std::max(0, (rows - visRows) * 30);
                fn.scroll = std::max(0, std::min(fn.scroll, maxScroll));
            }
        } else {
            if (fn.custom) {
                if (lattice) {
                    // 整列吸附：宽 = pad*2 + cols*gw（四舍五入到最近的整数列）
                    cols = std::max(1, (int)llround((fn.w - (float)(m_pad * 2)) / (float)m_cellW));
                } else {
                    const int cw = (int)((fn.w - m_pad * 2) / m_cellW);
                    if (cw >= 1) cols = cw;
                }
            }
            cols = std::max(1, std::min(cols, maxCols));

            if (lattice) {
                // ---- 真桌面：框按整列 / 整行吸附，尺寸只由列数、行数决定 ----
                // 先按可用宽度收窄列数，保证框不超出工作区
                const float maxW = workW - m_marginX * 2;
                while (cols > 1 && (float)(m_pad * 2) + cols * (float)m_cellW > maxW) --cols;

                int rowsWanted = 1;
                if (fn.custom) {
                    // 用户框高决定的容量行数（整行吸附）；图标装不下就自动加高到装得下（真图标没法裁剪）
                    const int capRows = std::max(1, (int)floorf((fn.h - (float)m_titleH - gTop - gBot + 0.5f) / (float)m_cellH));
                    rowsWanted = std::max(capRows, (n + cols - 1) / cols);
                } else {
                    rowsWanted = (n + cols - 1) / cols;
                    if (rowsWanted > maxRows) {        // 放不下就往宽里长，保证所有图标都看得见
                        cols = std::min(maxCols, (n + maxRows - 1) / maxRows);
                        rowsWanted = (n + cols - 1) / cols;
                    }
                }
                const float roomH = std::max((float)(m_titleH + gTop + m_cellH + gBot),
                                             std::min(workH - (float)(m_marginY * 2), workT + workH - fn.y - (float)m_marginY));
                const int rowsFit = std::max(1, (int)floorf((roomH - (float)m_titleH - gTop - gBot + 0.5f) / (float)m_cellH));
                rows = std::max(1, std::min(rowsWanted, rowsFit));
                fn.w = (float)(m_pad * 2 + cols * m_cellW);
                fn.h = (float)m_titleH + gTop + (float)rows * m_cellH + gBot;
                fn.scroll = 0;
            } else if (fn.custom || resizing) {
                // 用户调过尺寸 / 正在拖动缩放：宽高跟随用户
                const float minW = (float)(m_pad * 2 + m_cellW);
                const float minH = (float)m_titleH + gTop + m_cellH + gBot;
                const float maxW = std::max(minW, std::min(workW - m_marginX * 2, workL + workW - fn.x - 4.0f));
                const float maxH = std::max(minH, std::min(workH - m_marginY * 2, workT + workH - fn.y - 4.0f));
                fn.w = ClampF(fn.w, minW, maxW);
                fn.h = ClampF(fn.h, minH, maxH);
                cols = std::max(1, std::min((int)((fn.w - m_pad * 2) / m_cellW), maxCols));
                rows = (n + cols - 1) / cols;
                if (!m_native && !resizing && n > 0) {
                    // RDI auto_height：格子装不下时自动加高到刚好容纳全部图标（不裁掉/不出现滚动条）
                    const float needH = (float)m_titleH + gTop + (float)rows * m_cellH + gBot;
                    if (needH > fn.h && needH <= maxH) fn.h = needH;
                }
                if (m_native && !resizing) {
                    // 真桌面图标是 explorer 摆在模型坐标上的，没法裁剪 / 滚动：
                    // 卡片必须自动加高到装得下全部图标，否则 explorer 格网变大（实测 76x98 → 106x160）
                    // 时列数变少、行数变多，多余的图标就会掉到卡片外（看起来像排序错乱）。
                    // 高度顶到工作区还装不下时，加宽列数来减少行数。
                    const float needH = (float)m_titleH + gTop + rows * m_cellH + gBot;
                    if (needH > fn.h) {
                        float wantH = std::min(maxH, needH);
                        const int fitRows = std::max(1, (int)((wantH - (float)m_titleH - gTop - gBot + 0.5f) / (float)m_cellH));
                        if (fitRows < rows) {
                            cols = std::min(maxCols, (n + fitRows - 1) / fitRows);
                            rows = (n + cols - 1) / cols;
                            wantH = std::min(maxH, (float)m_titleH + gTop + rows * m_cellH + gBot);
                        }
                        fn.h = wantH;
                        fn.w = ClampF((float)(m_pad * 2 + cols * m_cellW), minW, maxW);
                    }
                    fn.scroll = 0;
                } else {
                    // 自绘模式可以滚动 / 裁剪，宽高完全跟随用户
                    const int visRows = std::max(1, (int)((fn.h - m_titleH - gTop - gBot) / m_cellH));
                    const int maxScroll = std::max(0, (rows - visRows) * m_cellH);
                    fn.scroll = std::max(0, std::min(fn.scroll, maxScroll));
                }
            } else {
                rows = (n + cols - 1) / cols;
                if (rows > maxRows) {               // 放不下就往宽里长，保证所有图标都看得见
                    cols = std::min(maxCols, (n + maxRows - 1) / maxRows);
                    rows = (n + cols - 1) / cols;
                }
                fn.w = (float)(m_pad * 2 + cols * m_cellW);
                fn.h = (float)m_titleH + gTop + rows * m_cellH + gBot;
                fn.scroll = 0;
            }
        }

        // 缩小（折叠）时只占标题条的高度，下面的框可以自动靠上来
        const float effH = fn.collapsed ? (float)m_titleH + 4.0f : fn.h;

        // 位置：锁定框固定在原处（别人绕开它）；手工框尽量留在原处；自动框顺排且严格避让
        if (fn.locked) {
            fn.x = ClampF(fn.x, workL, workL + workW - fn.w);
            fn.y = ClampF(fn.y, workT, workT + workH - effH);
            if (lattice) {
                // 锁定的旧配置也对齐格网；对齐后如果压到了别的框就保持原样，别把锁定框挪坏
                const float sx = snapBoxX(fn.x), sy = snapBoxY(fn.y);
                if (boxFree(sx, sy, fn.w, effH)) { fn.x = sx; fn.y = sy; }
            }
            // 正常情况锁定框先落位必然空闲；仅修复旧配置里两个锁定框本身就重叠的异常
            if (!boxFree(fn.x, fn.y, fn.w, effH)) {
                float px = fn.x, py = fn.y;
                findSpot(fn.x, fn.y, fn.w, effH, px, py);
                fn.x = px; fn.y = py;
            }
        } else if (!fn.custom) {
            if (curY + effH > workT + workH - m_marginY && curY > workT + m_marginY + 1.0f) {
                colX += lastW + m_gap;              // 换列时按“上一个盒子的实际宽度”推进
                curY = workT + m_marginY;
            }
            if (colX + fn.w > workL + workW) { colX = workL + m_marginX; curY = workT + m_marginY; }
            float px = snapBoxX(colX), py = snapBoxY(curY);
            findSpot(px, py, fn.w, effH, px, py);
            fn.x = px;
            fn.y = py;
            colX = fn.x;
            curY = fn.y + effH + m_gap;
            lastW = fn.w;
        } else {
            const float x0 = fn.x, y0 = fn.y;
            const bool moving = (m_dragMode == 1 && m_dragFence >= 0 &&
                                 &fn == &m_fences[m_dragFence]);
            float px = snapBoxX(x0), py = snapBoxY(y0);
            if (!moving) findSpot(px, py, fn.w, effH, px, py);   // 拖动时先跟随，松手再避让
            fn.x = px;
            fn.y = py;
        }
        placed.push_back({ fn.x, fn.y, fn.w, effH });

        for (int i = 0; i < n; ++i) {
            DeskIcon& it = m_items[fn.items[i]];
            if (listView) {
                it.x = fn.x + m_pad;
                it.y = fn.y + (float)m_titleH + 4.0f + i * 30.0f - (float)fn.scroll;
            } else {
                const int r = i / cols, c = i % cols;
                it.x = fn.x + m_pad + c * m_cellW;
                it.y = fn.y + m_titleH + gTop + r * m_cellH - (float)fn.scroll;
            }
        }
        if (n == 0) { /* empty custom fence stays visible at its own size */ }

        // 用户调宽的格子需要滚动条时，记录内容总行数供绘制/滚轮使用（不存盘，按当前布局算）
    }

    // 桌面上的散放图标也一起排整齐
    bool draggingIcon = false;
    for (const auto& it : m_items) if (it.dragging && it.dragLift) { draggingIcon = true; break; }
    if (draggingIcon || m_dragFence >= 0) return;
    // 刚松手把图标放到新位置：保留用户这次拖放的结果，不要按自动排列/排序立刻把它弹回原格。
    if (m_dropLayout) {
        if (m_native) m_layoutDirty = true;
        return;
    }
    // 桌面文件变化触发的同步刷新：不重排已有散放图标，只把新出现的追加到最后一个位置
    if (m_appendNewLayout) { AppendNewLoose(); if (m_native) m_layoutDirty = true; return; }
    // 平时只给「还没有位置」的散放图标找空位，已有图标一个都不挪（点击、拖放、进出框都不重排桌面）。
    // 整体重排（ReflowLoose：按自动排列/排序规则收拢）只在用户明确刷新/整理时做，
    // 否则桌面上来了新文件后随便点一下图标，全部图标就会被重新排一遍（用户反馈的问题）。
    if (m_native && m_autoArrange) ReflowLoose();   // 真桌面「自动排列」仍保持整体排齐
    else if (m_autoLoose || m_autoArrange) ArrangeLoose();
    if (m_native) m_layoutDirty = true;     // 框/散放位置重算过：让主循环补一次 Tidy 同步真图标
}

// 新出现的散放图标：按桌面网格「列优先（同一列自上而下，排满再换下一列）」的既有顺序，
// 直接接在最后一个已有散放图标后面；已有图标坐标一个都不动。不填中间空洞（Windows 手动摆放语义）。
void DesktopIcons::AppendNewLoose()
{
    std::vector<int> fresh;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (it.portal || it.group >= 0 || it.hasPos) continue;
        fresh.push_back(i);
    }
    if (fresh.empty()) return;

    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);
    const float cw = (float)m_cellW, ch = (float)m_cellH;
    float baseX = 0, baseY = 0;
    int cols = 1, rows = 1;
    LooseGrid(L, T, W, H, baseX, baseY, cols, rows);
    if (cols <= 0 || rows <= 0) return;

    std::vector<char> used((size_t)cols * rows, 0);
    // 整理框占住的格子
    for (const auto& fn : m_fences) {
        if (fn.w <= 1.0f || fn.h <= 1.0f) continue;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const float x = baseX + c * cw, y = baseY + r * ch;
                if (x + cw > fn.x - 2.0f && x < fn.x + fn.w + 2.0f &&
                    y + ch > fn.y - 2.0f && y < fn.y + fn.h + 2.0f)
                    used[(size_t)r * cols + c] = 1;
            }
        }
    }
    // 已有散放图标占的格子，同时找出「最后一个」图标（列优先顺序下最靠后：列最大，同列行最大）
    int lastC = -1, lastR = -1;
    for (const auto& it : m_items) {
        if (it.group >= 0 || !it.hasPos) continue;
        const int c = (int)floorf((it.x - baseX) / cw + 0.5f);
        const int r = (int)floorf((it.y - baseY) / ch + 0.5f);
        if (c < 0 || c >= cols || r < 0 || r >= rows) continue;
        used[(size_t)r * cols + c] = 1;
        if (c > lastC || (c == lastC && r > lastR)) { lastC = c; lastR = r; }
    }

    // 从最后一个已有图标的下一个格子开始找空位（列优先）
    int c = (lastC < 0) ? 0 : lastC;
    int r = (lastC < 0) ? 0 : lastR + 1;
    auto nextFree = [&](int& oc, int& orow) -> bool {
        while (oc < cols) {
            while (orow < rows) {
                if (!used[(size_t)orow * cols + oc]) return true;
                ++orow;
            }
            ++oc;
            orow = 0;
        }
        return false;
    };

    int placed = 0;
    for (int idx : fresh) {
        if (!nextFree(c, r)) {
            // 末尾之后已没有空位：从头找任意空位（桌面真满则叠在右下最后一个格子）
            c = 0; r = 0;
            if (!nextFree(c, r)) { c = cols - 1; r = rows - 1; }
        }
        const int pc = std::max(0, std::min(c, cols - 1));
        const int pr = std::max(0, std::min(r, rows - 1));
        used[(size_t)pr * cols + pc] = 1;
        m_items[idx].x = baseX + pc * cw;
        m_items[idx].y = baseY + pr * ch;
        m_items[idx].hasPos = true;
        c = pc;
        r = pr + 1;       // 多个新图标接着往后排
        ++placed;
    }
    char b[96];
    sprintf(b, "append new loose: %d item(s), last at col=%d row=%d", placed, lastC, lastR);
    Dbg(b);
}

// ---------------------------------------------------------------- 桌面散放图标排列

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

// 桌面散放格网的起点与行列数：原生桌面（native）对齐 explorer 吸附格网，保证格子落在真图标格点上；
// 非 native 沿用旧的 margin 起点（自绘图标，不需要对齐 explorer）。
void DesktopIcons::LooseGrid(float L, float T, float W, float H,
                             float& baseX, float& baseY, int& cols, int& rows) const
{
    const float cw = (float)m_cellW, ch = (float)m_cellH;
    // 两种模式统一从工作区左上角 margin 起排（真桌面已关闭 explorer 吸附，见 LayoutFences 注释）
    baseX = L + (float)m_marginX;
    baseY = T + (float)m_marginY;
    cols = std::max(1, (int)((W - m_marginX) / cw));
    rows = std::max(1, (int)((H - m_marginY) / ch));
}

// 桌面散放图标自动排列：像 Windows「自动排列图标」那样，从上往下填满一列再换下一列，
// 绕开所有整理框，不出工作区、彼此不重叠。
void DesktopIcons::ArrangeLoose()
{
    std::vector<int> loose;
    for (int i = 0; i < (int)m_items.size(); ++i)
        if (m_items[i].group < 0) loose.push_back(i);
    if (loose.empty()) return;
    // 保持原有排列：已有坐标的散放图标不排序、不挪动，只给新出现的图标找空位

    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);

    const float cw = (float)m_cellW, ch = (float)m_cellH;
    float baseX = 0, baseY = 0;
    int cols = 1, rows = 1;
    LooseGrid(L, T, W, H, baseX, baseY, cols, rows);

    std::vector<char> used((size_t)cols * rows, 0);

    // 整理框占住的格子先标掉
    for (const auto& fn : m_fences) {
        if (fn.w <= 1.0f || fn.h <= 1.0f) continue;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const float x = baseX + c * cw, y = baseY + r * ch;
                if (x + cw > fn.x - 2.0f && x < fn.x + fn.w + 2.0f &&
                    y + ch > fn.y - 2.0f && y < fn.y + fn.h + 2.0f)
                    used[(size_t)r * cols + c] = 1;
            }
        }
    }

    // 已保存位置的散放图标先占位（保持原排列不动）
    for (int idx : loose) {
        if (!m_items[idx].hasPos) continue;
        const int c = (int)floorf((m_items[idx].x - baseX) / cw + 0.5f);
        const int r = (int)floorf((m_items[idx].y - baseY) / ch + 0.5f);
        if (c >= 0 && c < cols && r >= 0 && r < rows) used[(size_t)r * cols + c] = 1;
    }

    int searchC = 0, searchR = 0;
    for (int idx : loose) {
        if (m_items[idx].hasPos) continue;   // 保留原有位置
        bool placed = false;
        for (int c = searchC; c < cols && !placed; ++c) {
            const int r0 = (c == searchC) ? searchR : 0;
            for (int r = r0; r < rows; ++r) {
                if (used[(size_t)r * cols + c]) continue;
                m_items[idx].x = baseX + c * cw;
                m_items[idx].y = baseY + r * ch;
                used[(size_t)r * cols + c] = 1;
                searchC = c; searchR = r;
                m_items[idx].hasPos = true;
                placed = true;
                break;
            }
        }
        if (!placed) {   // 桌面真满了：叠在最后一个空位附近，至少不出界
            m_items[idx].x = ClampF(m_items[idx].x, L, L + W - cw);
            m_items[idx].y = ClampF(m_items[idx].y, T, T + H - ch);
        }
    }
}

// 真桌面模式：剔除模型里 explorer 实际上没有的散放项，避免它们在桌面留下空洞。
// Win11 上「网络 / 用户文件夹(Administrator)」这类系统图标：Shell 枚举能拿到（进了 m_items 和 icons.ini），
// 但 explorer 默认不在真桌面显示它们（SysListView32 里没有），Tidy 时 nomatch 跳过 → 那一格永远空着。
// 只清「散放（group<0）+ 非门户 + 名字不在 liveNames 里」的项；归进框里的项一律不动（误删会破坏用户的整理）。
bool DesktopIcons::PruneGhostLoose(const std::vector<std::wstring>& liveNames)
{
    if (!m_native || liveNames.empty()) return false;
    auto alive = [&](const std::wstring& n) {
        for (const auto& s : liveNames) if (s == n) return true;
        return false;
    };
    // 新文件刚出现在 Shell 枚举、但 Explorer 列表视图还没刷新时，也会短暂「不在 liveNames」里；
    // 只要文件仍在磁盘上就绝不能判成幽灵，否则新建文件会被跳过/不再参与自动摆放。
    auto ghost = [&](const DeskIcon& it) {
        if (it.group >= 0 || it.portal || alive(it.name)) return false;
        if (GetFileAttributesW(it.path.c_str()) != INVALID_FILE_ATTRIBUTES) return false;
        return true;
    };
    const size_t before = m_items.size();
    for (const auto& it : m_items) {
        if (ghost(it) && IsNamespacePath(it.path)) {
            std::wstring low = it.name;
            for (wchar_t& c : low) c = (wchar_t)towlower(c);
            m_ghostNames.insert(low);
        }
    }
    m_items.erase(std::remove_if(m_items.begin(), m_items.end(), [&](const DeskIcon& it) {
        return ghost(it);
    }), m_items.end());
    const int removed = (int)(before - m_items.size());
    if (removed <= 0) return false;

    // 删掉幽灵项后原来的坐标出现空洞：把散放图标紧凑重排、重算框内布局，并写回 icons.ini
    ReflowLoose();
    LayoutFences();
    SaveMap();
    char b[96];
    sprintf(b, "native: pruned %d ghost loose item(s), reflowed", removed);
    Dbg(b);
    return true;
}

// 散放图标强制重排：不管原来有没有坐标，全部按「列优先从上到下」收进空格子（绕开整理框）。
// 和 ArrangeLoose（只给新图标找位、不挪已有）区别：这个是「整理」，会把散落的图标摆齐。
void DesktopIcons::ReflowLoose()
{
    std::vector<int> loose;
    for (int i = 0; i < (int)m_items.size(); ++i)
        if (m_items[i].group < 0) loose.push_back(i);
    if (loose.empty()) return;

    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);

    const float cw = (float)m_cellW, ch = (float)m_cellH;
    float baseX = 0, baseY = 0;
    int cols = 1, rows = 1;
    LooseGrid(L, T, W, H, baseX, baseY, cols, rows);

    std::vector<char> used((size_t)cols * rows, 0);
    // 整理框占住的格子先标掉
    for (const auto& fn : m_fences) {
        if (fn.w <= 1.0f || fn.h <= 1.0f) continue;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const float x = baseX + c * cw, y = baseY + r * ch;
                if (x + cw > fn.x - 2.0f && x < fn.x + fn.w + 2.0f &&
                    y + ch > fn.y - 2.0f && y < fn.y + fn.h + 2.0f)
                    used[(size_t)r * cols + c] = 1;
            }
        }
    }
    // 按模型顺序（名称排序）列优先填空；Windows「自动排列图标」勾着时按排序键（默认名称）排。
    // 未开启自动排列时：保持图标的现有视觉顺序（列优先：先比列，再比行）再紧凑填空，
    // 这样启动/整理/格网刷新只会收掉空洞，不会因为 Shell 枚举顺序变化就把图标互相换位。
    if (m_autoArrange && loose.size() > 1) {
        int key = 0;
        bool desc = false;
        AutoArrangeSortKey(m_sortKey, m_sortDesc, key, desc);
        std::stable_sort(loose.begin(), loose.end(), [&](int a, int b) {
            return DeskIconLess(m_items[a], m_items[b], key, desc);
        });
    } else if (loose.size() > 1) {
        std::stable_sort(loose.begin(), loose.end(), [&](int a, int b) {
            const DeskIcon& A = m_items[a];
            const DeskIcon& B = m_items[b];
            if (A.hasPos != B.hasPos) return A.hasPos;      // 已有坐标的排在前面，新图标按原顺序接在后面
            if (!A.hasPos) return false;
            const int ca = (int)floorf((A.x - baseX) / cw + 0.5f);
            const int cb = (int)floorf((B.x - baseX) / cw + 0.5f);
            if (ca != cb) return ca < cb;
            if (std::fabs(A.y - B.y) > 1.0f) return A.y < B.y;
            return false;
        });
    }
    size_t k = 0;
    for (int c = 0; c < cols && k < loose.size(); ++c) {
        for (int r = 0; r < rows && k < loose.size(); ++r) {
            if (used[(size_t)r * cols + c]) continue;
            m_items[loose[k]].x = baseX + c * cw;
            m_items[loose[k]].y = baseY + r * ch;
            m_items[loose[k]].hasPos = true;
            used[(size_t)r * cols + c] = 1;
            ++k;
        }
    }
    char dbg[96];
    sprintf(dbg, "reflow loose n=%d (cols=%d rows=%d)", (int)loose.size(), cols, rows);
    Dbg(dbg);
}

// 手动摆放时：吸附到最近的空格子（避开整理框和别的散放图标）
void DesktopIcons::PlaceLooseAt(int idx, float px, float py, bool allowSwap)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;

    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);

    const float cw = (float)m_cellW, ch = (float)m_cellH;
    float baseX = 0, baseY = 0;
    int cols = 1, rows = 1;
    LooseGrid(L, T, W, H, baseX, baseY, cols, rows);

    std::vector<char> blocked((size_t)cols * rows, 0);   // 整理框占住的格子
    for (const auto& fn : m_fences) {
        if (fn.w <= 1.0f || fn.h <= 1.0f) continue;
        for (int r = 0; r < rows; ++r) {
            for (int c = 0; c < cols; ++c) {
                const float x = baseX + c * cw, y = baseY + r * ch;
                if (x + cw > fn.x - 2.0f && x < fn.x + fn.w + 2.0f &&
                    y + ch > fn.y - 2.0f && y < fn.y + fn.h + 2.0f)
                    blocked[(size_t)r * cols + c] = 1;
            }
        }
    }
    std::vector<char> used = blocked;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        if (i == idx || m_items[i].group >= 0) continue;
        const int c = (int)floorf((m_items[i].x - baseX) / cw + 0.5f);
        const int r = (int)floorf((m_items[i].y - baseY) / ch + 0.5f);
        if (c >= 0 && c < cols && r >= 0 && r < rows) used[(size_t)r * cols + c] = 1;
    }

    const float tx = px - cw * 0.5f, ty = py - ch * 0.5f;

    // 用户拖放：先看落点最近的格子。空格直接落进去；落在别的散放图标上就交换位置，
    // 这样图标密集（每格都占满）时拖动也能立刻看到它移到目标位置，而不是悄悄弹回原格。
    if (allowSwap) {
        const int tc = (int)floorf((tx - baseX) / cw + 0.5f);
        const int tr = (int)floorf((ty - baseY) / ch + 0.5f);
        if (tc >= 0 && tc < cols && tr >= 0 && tr < rows && !blocked[(size_t)tr * cols + tc]) {
            if (!used[(size_t)tr * cols + tc]) {
                m_items[idx].x = baseX + tc * cw;
                m_items[idx].y = baseY + tr * ch;
                m_items[idx].hasPos = true;
                return;
            }
            int occIdx = -1;
            for (int i = 0; i < (int)m_items.size(); ++i) {
                if (i == idx) continue;
                const DeskIcon& oi = m_items[i];
                if (oi.group >= 0 || oi.portal || !oi.hasPos || oi.dragging) continue;
                const int c = (int)floorf((oi.x - baseX) / cw + 0.5f);
                const int r = (int)floorf((oi.y - baseY) / ch + 0.5f);
                if (c == tc && r == tr) { occIdx = i; break; }
            }
            const DeskIcon& di = m_items[idx];
            if (occIdx >= 0 && di.group < 0 && di.hasPos) {
                // 注意：拖拽期间 DragTo 已经把 di.x/y 挪到光标位置了，原格坐标要用起拖前保存的 dragOrig。
                const int dc = (int)floorf((di.dragOrigX - baseX) / cw + 0.5f);
                const int dr = (int)floorf((di.dragOrigY - baseY) / ch + 0.5f);
                if (dc >= 0 && dc < cols && dr >= 0 && dr < rows &&
                    !blocked[(size_t)dr * cols + dc] && !used[(size_t)dr * cols + dc] &&
                    (dc != tc || dr != tr)) {
                    m_items[idx].x = baseX + tc * cw;
                    m_items[idx].y = baseY + tr * ch;
                    m_items[idx].hasPos = true;
                    m_items[idx].manual = true;
                    m_items[occIdx].x = baseX + dc * cw;
                    m_items[occIdx].y = baseY + dr * ch;
                    m_items[occIdx].hasPos = true;
                    m_items[occIdx].manual = true;
                    return;
                }
            }
        }
    }

    float bx = ClampF(tx, L, L + W - cw), by = ClampF(ty, T, T + H - ch);
    float bestD = 1e18f;
    bool found = false;
    for (int r = 0; r < rows; ++r) {
        for (int c = 0; c < cols; ++c) {
            if (used[(size_t)r * cols + c]) continue;
            const float x = baseX + c * cw, y = baseY + r * ch;
            const float d = (x - tx) * (x - tx) + (y - ty) * (y - ty);
            if (d < bestD) { bestD = d; bx = x; by = y; found = true; }
        }
    }
    if (!found) { bx = ClampF(tx, L, L + W - cw); by = ClampF(ty, T, T + H - ch); }

    m_items[idx].x = bx;
    m_items[idx].y = by;
    m_items[idx].hasPos = true;
}

void DesktopIcons::SetAutoLoose(bool on)
{
    m_autoLoose = on;
    if (on && m_style == 0) ArrangeLoose();
    SaveMap();
}

// Windows 桌面右键「查看 → 自动排列图标」：立刻把所有整理格子（按本格排序键 / 系统排序 / 名称）
// 和桌面散放图标（列优先紧凑铺排、绕开整理框）全部自动排齐。
// 调用前/后由调用方用 SetAutoArrange 决定是否持续保持（勾着 = 一直保持，之后每次布局都自动排）。
void DesktopIcons::AutoArrangeAll()
{
    if (m_style == 1) { ArrangeMacAll(); return; }   // macOS 桌面本来就固定成列
    const bool saved = m_autoArrange;
    m_autoArrange = true;
    for (auto& fn : m_fences) fn.scroll = 0;         // 自动排列后内容回到顶部
    // 自绘桌面模式下 LayoutFences 末尾只走 ArrangeLoose（不挪已有散放图标），
    // 所以这里必须显式 ReflowLoose：把桌面散放图标也按排序键一起排齐（对齐 Windows「自动排列图标」）。
    m_appendNewLayout = false;
    ReflowLoose();
    LayoutFences();                                  // 格子内按排序键排齐；真桌面模式内部也会再排散放图标
    m_autoArrange = saved;
    char dbg[96];
    sprintf(dbg, "auto arrange n=%d fences=%d", (int)m_items.size(), (int)m_fences.size());
    Dbg(dbg);
}

// ---------------------------------------------------------------- macOS 显示方式

// 像 macOS 桌面那样：没有整理框，图标贴屏幕右侧一列列往下排，排满一列往左再起一列。
void DesktopIcons::CaptureWinPositions()
{
    for (const auto& it : m_items)
        if (!it.portal) m_winSavedPos[it.name] = { it.x, it.y };
}

void DesktopIcons::RestoreWinPositions()
{
    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);
    T += m_topInset;
    const int cols = std::max(1, (int)((W - m_marginX * 2) / (float)std::max(1, m_cellW)));
    int fallback = 0;
    for (auto& it : m_items) {
        if (it.portal) continue;
        auto f = m_winSavedPos.find(it.name);
        if (f != m_winSavedPos.end()) {
            it.x = f->second.first;
            it.y = f->second.second;
            it.hasPos = true;
            continue;
        }
        if (it.group < 0) {
            // 只在 macOS 期间新出现、还没有 Windows 坐标的图标：放到左侧默认格位
            it.x = L + m_marginX + (fallback % cols) * (float)m_cellW;
            it.y = T + m_marginY + (fallback / cols) * (float)m_cellH;
            it.hasPos = true;
            ++fallback;
        }
    }
}

// macOS 桌面图标格距：比 Windows 紧凑格网（76×90）更疏朗，64px 图标 + 100px 标签不挤
static const float kMacCellW = 112.0f;
static const float kMacCellH = 116.0f;

void DesktopIcons::ArrangeMacAll(bool useSaved)
{
    if (m_items.empty()) return;

    float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
    GetWorkArea(L, T, W, H);
    T += m_topInset;
    H -= m_topInset;
    if (m_dockOn && m_style == 1) H -= 132.0f;       // 给 Dock 让出底部空间（Dock 已上移避开任务栏区域）
    m_workL = L; m_workT = T; m_workW = W; m_workH = H;

    std::vector<int> order(m_items.size());
    for (int i = 0; i < (int)order.size(); ++i) order[i] = i;
    std::stable_sort(order.begin(), order.end(), [&](int a, int b) {
        return _wcsicmp(m_items[a].name.c_str(), m_items[b].name.c_str()) < 0;
    });

    const float cw = kMacCellW, ch = kMacCellH;
    const int rows = std::max(1, (int)((H - m_marginY * 2) / ch));
    const int maxCols = std::max(1, (int)((W - m_marginX * 2) / cw));

    int col = 0, row = 0;
    for (int idx : order) {
        if (col >= maxCols) { col = 0; row = (row + 1) % rows; }   // 极端情况：绕回左侧
        float mx = L + W - m_marginX - (col + 1) * cw;
        float my = T + m_marginY + row * ch;
        int slot = col * rows + row;
        if (useSaved && m_macGridVer >= 2) {
            auto f = m_macSavedPos.find(m_items[idx].name);
            if (f != m_macSavedPos.end()) { mx = f->second.first; my = f->second.second; }
        }
        m_items[idx].x = mx;
        m_items[idx].y = my;
        m_items[idx].slot = slot;
        m_items[idx].hasPos = true;
        ++row;
        if (row >= rows) { row = 0; ++col; }
    }
    m_macGridVer = 2;
    for (const auto& it : m_items)
        if (!it.portal) m_macSavedPos[it.name] = { it.x, it.y };
}

void DesktopIcons::SetStyle(int s)
{
    const int ns = (s == 1) ? 1 : 0;
    if (ns == m_style) return;
    // 先保存当前桌面的整套配置（位置 / 整理框 / 搜索框 / Dock）
    SaveMap();
    m_style = ns;
    EnsureDesktopProfileFile(m_style);
    // 切换桌面 = 读取另一套完整配置档并整体重建（RefreshBegin 会用新 m_style 的 IniPath）
    if (m_dev) {
        RefreshBegin(m_dev, m_screenW, m_screenH);
        while (Pending()) TextureStep(m_dev, 8);
    } else {
        SaveMap();
    }
}

// ---------------------------------------------------------------- 底部 Dock 栏

void DesktopIcons::SetDockOn(bool on) { m_dockOn = on; SaveMap(); }

void DesktopIcons::Relayout()
{
    if (m_style == 1) ArrangeMacAll(true);
    else              LayoutFences();
}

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
    if (!dev || !m_dockOn || m_style != 1) return;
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

// 把窗口真正提到前台：桌面是 WS_EX_NOACTIVATE 的覆盖窗，前台锁会拦下裸的 SetForegroundWindow。
// 这里不用 AttachThreadInput：调用方是后台线程（没有消息循环），并进前台线程的输入队列后
// 对方同步输入状态时会一直等这个不泵消息的线程 → 目标软件假死。
// 改成 ShowWindowAsync + SetForegroundWindow，不行再 SwitchToThisWindow（任务栏切换同款接口）。
static void ForceForegroundWin(HWND h)
{
    if (!h || !IsWindow(h)) return;
    if (IsHungAppWindow(h)) return;
    if (IsIconic(h)) ShowWindowAsync(h, SW_RESTORE);
    else if (!IsWindowVisible(h)) {
        // 主窗口被程序自己藏起来（关到托盘）：先让它自己还原，
        // 还是不显示再用 SW_SHOWNORMAL 从外面叫（实测 SW_SHOW 出来的是点不动的空壳，
        // SW_SHOWNORMAL 才会让 Qt/Electron 把渲染表面真正建起来）。
        PostMessageW(h, WM_SYSCOMMAND, SC_RESTORE, 0);
        for (int i = 0; i < 10; ++i) { Sleep(40); if (IsWindowVisible(h)) break; }
        if (!IsWindowVisible(h)) {
            ShowWindowAsync(h, SW_SHOWNORMAL);
            for (int i = 0; i < 12; ++i) { Sleep(40); if (IsWindowVisible(h)) break; }
        }
    }
    // 窗口如果躺在屏幕外（多显示器拔掉/被挪走），挪回主屏可见区域
    {
        RECT r = {}, wa = {};
        if (GetWindowRect(h, &r) && SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
            if (r.right <= wa.left || r.left >= wa.right || r.bottom <= wa.top || r.top >= wa.bottom) {
                const int w = r.right - r.left, hh = r.bottom - r.top;
                SetWindowPos(h, nullptr, wa.left + 60, wa.top + 60, w, hh, SWP_NOZORDER | SWP_NOACTIVATE);
            }
        }
    }
    if (GetForegroundWindow() == h) return;
    // 先抬 z 序，再抢焦点；抢不到就用 ALT 解前台锁（和通知区图标那边同一套）
    BringWindowToTop(h);
    SetWindowPos(h, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOOWNERZORDER);
    SetForegroundWindow(h);
    for (int i = 0; i < 4 && GetForegroundWindow() != h; ++i) Sleep(15);
    if (GetForegroundWindow() == h) return;
    keybd_event(VK_MENU, 0, 0, 0);
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    SetForegroundWindow(h);
    for (int i = 0; i < 4 && GetForegroundWindow() != h; ++i) Sleep(15);
    if (GetForegroundWindow() == h) return;
    typedef void (WINAPI *SwitchFn)(HWND, BOOL);
    static SwitchFn sw = (SwitchFn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "SwitchToThisWindow");
    if (sw) sw(h, TRUE);
    if (GetForegroundWindow() != h) SetForegroundWindow(h);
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

void DesktopIcons::SetTopInset(float px)
{
    if (px == m_topInset) return;
    m_topInset = px;
    if (m_style == 1) ArrangeMacAll();
    else              LayoutFences();
}

void DesktopIcons::LayoutDock(int W, int H, std::vector<DockCell>& out)
{
    out.clear();
    m_dockX = m_dockY = m_dockW = m_dockH = 0.0f;
    if (!m_dockOn || m_items.empty() || m_style != 1) return;   // Dock 只跟着 macOS 显示方式出现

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
        // 默认内容保持精简（全部软件在 Launchpad 里，点 3×3 才展开）：
        // 「常用」优先，不够用「程序」「快捷方式」补齐，最多 10 个。
        auto pushGroup = [&](const wchar_t* gname) {
            for (int i = 0; i < (int)m_items.size(); ++i) {
                if ((int)m_dock.size() >= 10) return;
                if (i == m_trash) continue;
                const int gi = m_items[i].group;
                if (gi < 0 || gi >= (int)m_fences.size()) continue;
                if (m_fences[gi].name != gname) continue;
                bool dup = false;
                for (int d : m_dock) if (d == i) dup = true;
                if (!dup) m_dock.push_back(i);
            }
        };
        pushGroup(L"常用");
        pushGroup(L"程序");
        pushGroup(L"快捷方式");           // 机器上程序多是快捷方式，占位补足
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
    const float shelfY = T + HH - shelfH - 34.0f;   // 再上移一点，避开底部 Windows 任务栏窗口阴影/闪现区域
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
    if (!m_dockOn || m_style != 1) return false;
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
    if (!m_tidyOn) return false;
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

int DesktopIcons::FenceAt(float px, float py) const
{
    if (m_style == 1 || m_hidden || !m_tidyOn) return -1;
    for (int i = (int)m_fences.size() - 1; i >= 0; --i) {
        const IconFence& fn = m_fences[i];
        if ((fn.items.empty() && !fn.custom) || fn.w <= 0.0f) continue;
        const bool rolled = fn.collapsed && i == m_roll;
        const float hh = (fn.collapsed && !rolled) ? (float)m_titleH + 4.0f : fn.h;
        if (px >= fn.x && px <= fn.x + fn.w && py >= fn.y && py <= fn.y + hh) return i;
    }
    return -1;
}

void DesktopIcons::TidyFence(int idx)
{
    PushUndo();
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    std::stable_sort(m_fences[idx].items.begin(), m_fences[idx].items.end(), [&](int a, int b) {
        return CompareDeskName(m_items[a], m_items[b]) < 0;
    });
    LayoutFences();
}

// ---------------------------------------------------------------- 栅栏拖动 / 缩放

int DesktopIcons::FenceTitleAt(float px, float py) const
{
    if (m_style == 1 || m_hidden || !m_tidyOn) return -1;
    for (int i = 0; i < (int)m_fences.size(); ++i) {
        const IconFence& fn = m_fences[i];
        if ((fn.items.empty() && !fn.custom) || fn.w <= 0.0f) continue;
        if (px >= fn.x && px <= fn.x + fn.w && py >= fn.y && py <= fn.y + m_titleH) return i;
    }
    return -1;
}

int DesktopIcons::FenceCornerAt(float px, float py) const
{
    if (m_style == 1 || m_hidden || !m_tidyOn) return -1;
    const float k = 20.0f;
    for (int i = 0; i < (int)m_fences.size(); ++i) {
        const IconFence& fn = m_fences[i];
        if ((fn.items.empty() && !fn.custom) || fn.w <= 0.0f) continue;
        if (fn.locked || (fn.collapsed && i != m_roll)) continue;
        if (px >= fn.x + fn.w - k && px <= fn.x + fn.w &&
            py >= fn.y + fn.h - k && py <= fn.y + fn.h) return i;
    }
    return -1;
}

// 标题条上的小按钮：1 = 缩小/展开（左侧箭头），2 = 锁定/解锁
int DesktopIcons::FenceButtonAt(float px, float py) const
{
    if (m_style == 1 || m_hidden || !m_tidyOn) return -1;
    for (int i = (int)m_fences.size() - 1; i >= 0; --i) {
        const IconFence& fn = m_fences[i];
        if ((fn.items.empty() && !fn.custom) || fn.w <= 0.0f) continue;
        if (py < fn.y + 4.0f || py > fn.y + (float)m_titleH - 2.0f) continue;
        if (px >= fn.x + 8.0f && px <= fn.x + 26.0f) return (i << 4) | 1;
        if (px >= fn.x + 28.0f && px <= fn.x + 48.0f) return (i << 4) | 2;
    }
    return -1;
}

void DesktopIcons::BeginFenceMove(int idx, float px, float py)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    if (m_fences[idx].locked) return;
    m_dragFence = idx;
    m_dragMode  = 1;
    m_grabDX = px - m_fences[idx].x;
    m_grabDY = py - m_fences[idx].y;
    RaiseFence(idx);
}

void DesktopIcons::BeginFenceResize(int idx, float px, float py)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    if (m_fences[idx].locked || m_fences[idx].collapsed) return;
    m_dragFence = idx;
    m_dragMode  = 2;
    m_grabDX = px;   // 记录按下点，用位移增量改尺寸
    m_grabDY = py;
    RaiseFence(idx);
}

void DesktopIcons::ToggleFenceLock(int idx)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    IconFence& fn = m_fences[idx];
    fn.locked = !fn.locked;
    if (fn.locked) fn.custom = true;      // 锁定时把当前位置固定下来
    if (fn.locked && m_dragFence == idx) { m_dragFence = -1; m_dragMode = 0; }
    LayoutFences();
    SaveMap();
}

void DesktopIcons::ToggleFenceCollapse(int idx)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    if (m_native) return;          // 真图标模式：藏不住 explorer 的图标，「缩小」不可用
    m_fences[idx].collapsed = !m_fences[idx].collapsed;
    LayoutFences();
    SaveMap();
}

void DesktopIcons::SetFenceViewMode(int idx, int mode)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    const int m = (mode == 1) ? 1 : 0;
    if (m_native && m == 1) return;   // 真图标没法压成紧凑列表（30px 行距会和 101px 图标格打架）
    if (m_fences[idx].viewMode == m) return;
    m_fences[idx].viewMode = m;
    LayoutFences();
    SaveMap();
}

void DesktopIcons::SetFenceSort(int idx, int key, int descMode)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    IconFence& fn = m_fences[idx];
    if (descMode == 1) {
        // 显式切换升降序（菜单「降序排列」）：没有排序键时按名称降序起步
        if (fn.sortKey < 0) fn.sortKey = 0;
        fn.sortDesc = !fn.sortDesc;
    } else if (key < 0) {
        fn.sortKey = -1;
        fn.sortDesc = false;
    } else if (fn.sortKey == key) {
        fn.sortDesc = !fn.sortDesc;      // 再点同一个键：升/降序互换
    } else {
        fn.sortKey = key;
        fn.sortDesc = false;             // 换了键：从升序开始
    }
    LayoutFences();
    SaveMap();
}

void DesktopIcons::RenameFence(int idx, const std::wstring& newName)
{
    if (idx < 0 || idx >= (int)m_fences.size() || newName.empty()) return;
    IconFence& fn = m_fences[idx];
    if (fn.name == newName) return;
    fn.name = newName;
    fn.title.Release();
    if (m_dev) fn.title.Build(m_dev, newName.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    SaveMap();
}

void DesktopIcons::DissolveFence(int idx)
{
    if (idx < 0 || idx >= (int)m_fences.size()) return;
    if (m_dragFence == idx) { m_dragFence = -1; m_dragMode = 0; }
    ClearPortalItems();                     // 门户映射项是只读显示项，跟着框一起消失
    for (auto& it : m_items) {
        if (it.group == idx) { it.group = -1; it.manual = false; it.selected = false; it.dragging = false; it.dragLift = false; }
        else if (it.group > idx) --it.group;
    }
    m_fences.erase(m_fences.begin() + idx);
    ScanPortals();                          // 其余门户挂在新的框下标上
    LayoutFences();
    if (m_style == 1) ArrangeMacAll();
    else if (m_autoLoose) ArrangeLoose();
    SaveMap();
}

void DesktopIcons::FenceMoveTo(float px, float py)
{
    if (m_dragFence < 0 || m_dragMode != 1) return;
    IconFence& fn = m_fences[m_dragFence];
    if (fn.locked) return;
    fn.custom = true;
    const float workL = (m_workW > 0.0f) ? (float)m_workL : 0.0f;
    const float workT = (m_workH > 0.0f) ? (float)m_workT : 0.0f;
    const float workW = (m_workW > 0.0f) ? (float)m_workW : (float)m_screenW;
    const float workH = (m_workH > 0.0f) ? (float)m_workH : (float)m_screenH;
    float nx = ClampF(px - m_grabDX, workL, std::max(workL, workL + workW - fn.w));
    float ny = ClampF(py - m_grabDY, workT, std::max(workT, workT + workH - fn.h));
    // 对齐吸附（8px）：贴屏幕/工作区边缘、对齐其它框的左右/上下边与中心线、或与其它框保持 8px 间距
    const float S = 8.0f;
    struct SnapLine { float cand; float pos; };
    std::vector<SnapLine> xs, ys;
    xs.push_back({ workL, workL });
    xs.push_back({ workL + workW - fn.w, workL + workW });
    ys.push_back({ workT, workT });
    ys.push_back({ workT + workH - fn.h, workT + workH });
    for (int i = 0; i < (int)m_fences.size(); ++i) {
        if (i == m_dragFence) continue;
        const IconFence& o = m_fences[i];
        if ((o.items.empty() && !o.custom) || o.w <= 0.0f) continue;
        const float oh = o.collapsed ? (float)m_titleH + 4.0f : o.h;
        xs.push_back({ o.x, o.x });
        xs.push_back({ o.x + o.w - fn.w, o.x + o.w });
        xs.push_back({ o.x + o.w + 8.0f, o.x + o.w + 8.0f });
        xs.push_back({ o.x - fn.w - 8.0f, o.x - 8.0f });
        xs.push_back({ o.x + o.w * 0.5f - fn.w * 0.5f, o.x + o.w * 0.5f });
        ys.push_back({ o.y, o.y });
        ys.push_back({ o.y + oh - fn.h, o.y + oh });
        ys.push_back({ o.y + oh + 8.0f, o.y + oh + 8.0f });
        ys.push_back({ o.y - fn.h - 8.0f, o.y - 8.0f });
        ys.push_back({ o.y + oh * 0.5f - fn.h * 0.5f, o.y + oh * 0.5f });
    }
    m_guideX = -1.0f;
    m_guideY = -1.0f;
    auto snapTo = [&](float v, const std::vector<SnapLine>& lines, float& guide) {
        float best = v, bd = S + 0.01f;
        guide = -1.0f;
        for (const auto& l : lines) {
            const float d = std::fabs(v - l.cand);
            if (d < bd) { bd = d; best = l.cand; guide = l.pos; }
        }
        return best;
    };
    nx = ClampF(snapTo(nx, xs, m_guideX), workL, std::max(workL, workL + workW - fn.w));
    ny = ClampF(snapTo(ny, ys, m_guideY), workT, std::max(workT, workT + workH - fn.h));
    fn.x = nx;
    fn.y = ny;
    // 真桌面已关闭 explorer 吸附，拖动时不再按格点整格跳（与自绘模式一致连续跟随，松手由 LayoutFences 落位）
    LayoutFences();
}

void DesktopIcons::FenceResizeTo(float px, float py)
{
    if (m_dragFence < 0 || m_dragMode != 2) return;
    IconFence& fn = m_fences[m_dragFence];
    if (fn.locked || fn.collapsed) return;
    fn.custom = true;
    const float workL = (m_workW > 0.0f) ? (float)m_workL : 0.0f;
    const float workT = (m_workH > 0.0f) ? (float)m_workT : 0.0f;
    const float workW = (m_workW > 0.0f) ? (float)m_workW : (float)m_screenW;
    const float workH = (m_workH > 0.0f) ? (float)m_workH : (float)m_screenH;
    const float minW = (float)(m_pad * 2 + m_cellW);
    const float minH = (float)m_titleH + CellTopGap() + (float)m_cellH + CellBotGap();
    float nw = ClampF(fn.w + (px - m_grabDX), minW, std::max(minW, workL + workW - fn.x));
    float nh = ClampF(fn.h + (py - m_grabDY), minH, std::max(minH, workT + workH - fn.y));
    // 右/下边对齐吸附（8px）：贴工作区边缘或对齐其它框的边/间距/中心线
    const float S = 8.0f;
    struct SnapEdge { float cand; float pos; };
    std::vector<SnapEdge> xs, ys;
    xs.push_back({ workL + workW, workL + workW });
    ys.push_back({ workT + workH, workT + workH });
    for (int i = 0; i < (int)m_fences.size(); ++i) {
        if (i == m_dragFence) continue;
        const IconFence& o = m_fences[i];
        if ((o.items.empty() && !o.custom) || o.w <= 0.0f) continue;
        const float oh = o.collapsed ? (float)m_titleH + 4.0f : o.h;
        xs.push_back({ o.x - 8.0f, o.x - 8.0f });
        xs.push_back({ o.x + o.w, o.x + o.w });
        xs.push_back({ o.x + o.w * 0.5f, o.x + o.w * 0.5f });
        ys.push_back({ o.y - 8.0f, o.y - 8.0f });
        ys.push_back({ o.y + oh, o.y + oh });
        ys.push_back({ o.y + oh * 0.5f, o.y + oh * 0.5f });
    }
    m_guideX = -1.0f;
    m_guideY = -1.0f;
    auto snapEdge = [&](float edge, const std::vector<SnapEdge>& lines, float& guide) {
        float best = edge, bd = S + 0.01f;
        guide = -1.0f;
        for (const auto& l : lines) {
            const float d = std::fabs(edge - l.cand);
            if (d < bd) { bd = d; best = l.cand; guide = l.pos; }
        }
        return best;
    };
    const float rx = snapEdge(fn.x + nw, xs, m_guideX);
    const float ry = snapEdge(fn.y + nh, ys, m_guideY);
    if (rx - fn.x >= minW) nw = std::min(rx - fn.x, std::max(minW, workL + workW - fn.x));
    if (ry - fn.y >= minH) nh = std::min(ry - fn.y, std::max(minH, workT + workH - fn.y));
    fn.w = nw;
    fn.h = nh;
    m_grabDX = px;
    m_grabDY = py;
    // 真桌面已关闭 explorer 吸附，缩放连续跟随（尺寸变化由 LayoutFences 按整列/整行重算）
    LayoutFences();
}

void DesktopIcons::EndFenceDrag()
{
    m_guideX = -1.0f;
    m_guideY = -1.0f;
    if (m_dragFence >= 0 && m_dragMode != 0) {
        m_dragFence = -1;
        m_dragMode  = 0;
        LayoutFences();                    // 松手后再吸附到整格
        SaveMap();
        return;
    }
    m_dragFence = -1;
    m_dragMode  = 0;
}

void DesktopIcons::Dbg(const char* msg) const { FenceDbg("%s\n", msg); }

void DesktopIcons::RaiseFence(int idx)
{
    for (size_t i = 0; i < m_order.size(); ++i) {
        if (m_order[i] == idx) { m_order.erase(m_order.begin() + (long)i); break; }
    }
    m_order.push_back(idx);
}

void DesktopIcons::ResetLayout()
{
    for (auto& fn : m_fences) fn.custom = false;
    LayoutFences();
    SaveMap();
}

void DesktopIcons::OnResize(int screenW, int screenH)
{
    if (screenW == m_screenW && screenH == m_screenH) return;
    m_screenW = screenW;
    m_screenH = screenH;
    if (m_style == 1) ArrangeMacAll();
    else              LayoutFences();
}

// ---------------------------------------------------------------- 交互

void DesktopIcons::FenceTitleRect(int idx, RECT& out) const
{
    if (idx < 0 || idx >= (int)m_fences.size()) { SetRectEmpty(&out); return; }
    const IconFence& fn = m_fences[idx];
    out.left   = (LONG)fn.x;
    out.top    = (LONG)fn.y;
    out.right  = (LONG)(fn.x + fn.w);
    out.bottom = (LONG)(fn.y + (float)m_titleH);
}

void DesktopIcons::FenceRect(int idx, RECT& out) const
{
    if (idx < 0 || idx >= (int)m_fences.size()) { SetRectEmpty(&out); return; }
    const IconFence& fn = m_fences[idx];
    out.left   = (LONG)fn.x;
    out.top    = (LONG)fn.y;
    out.right  = (LONG)(fn.x + fn.w);
    out.bottom = (LONG)(fn.y + (fn.collapsed ? (float)m_titleH : fn.h));
}

// 真桌面把图标拖进/拖出框之后，把归属同步过来（Fences 语义：只记归属，不动文件）
void DesktopIcons::SetItemFence(int idx, int fenceIdx, float px, float py)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    if (fenceIdx >= 0) {
        if (fenceIdx >= (int)m_fences.size()) return;
        if (m_items[idx].group == fenceIdx) return;
        MoveItemToGroup(idx, fenceIdx);
    } else {
        if (m_items[idx].group < 0) return;
        DetachIcon(idx, px, py);
    }
}

int DesktopIcons::HitTest(float px, float py, bool skipDragging) const
{
    // 桌面分层：真实桌面图标归 explorer；但文件夹抽屉里映射的文件不在桌面上，
    // 由本程序自绘，所以只命中门户项（portal），其余项目交给 explorer。
    if (m_hidden || !m_tidyOn) return -1;
    const float cw = (m_style == 1) ? kMacCellW : (float)m_cellW;
    const float ch = (m_style == 1) ? kMacCellH : (float)m_cellH;
    // 多个项位置重叠时（新文件追加、捣蛋偏移、整理框与散放图标交叠等），
    // 命中必须和绘制层次一致：后画的在上、捣蛋浮层最上。以前返回第一个命中项，
    // 会点到被压在下面的旧图标（新文件被「此电脑」等截胡 → 拖不动）。
    int best = -1, bestScore = -1;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (m_native && !it.portal) continue;
        if (skipDragging && it.dragging) continue;   // 找投放目标：正在拖的图标自己不算目标
        if (PrankItemMoved(it)) {
            // 被捣蛋的图标画在偏移后的位置：命中区跟着视觉位置走（不按旋转，给足整个格子的范围）
            float dx, dy, rot; PrankCur(i, dx, dy, rot);
            const float vx = it.x + dx, vy = it.y + dy;
            if (px >= vx - 4.0f && px <= vx + cw + 4.0f &&
                py >= vy - 4.0f && py <= vy + ch + 4.0f) {
                const int score = 4 + (it.group < 0 ? 2 : 0);
                if (score >= bestScore) { best = i; bestScore = score; }
            }
            continue;
        }
        bool hit = false, skipGeneric = false;
        if (m_style == 0 && it.group >= 0 && it.group < (int)m_fences.size()) {
            const IconFence& fn = m_fences[it.group];
            if (fn.collapsed && it.group != m_roll) continue;   // 折叠框里的图标不响应（悬停展开时除外）
            // 超出格子可视区域（滚动到外面）的图标不参与命中
            const float clipTop = fn.y + (float)m_titleH + 2.0f;
            const float clipBot = fn.y + fn.h - 2.0f;
            if (fn.viewMode == 1) {
                if (it.y + 28.0f <= clipTop || it.y >= clipBot) continue;
                if (px >= it.x - 2.0f && px <= fn.x + fn.w - m_pad + 2.0f &&
                    py >= it.y && py <= it.y + 28.0f) hit = true;
                skipGeneric = true;
            } else {
                if (it.y + (float)m_cellH <= clipTop || it.y >= clipBot) continue;
            }
        }
        if (!hit && !skipGeneric && px >= it.x && px <= it.x + cw - 4 &&
            py >= it.y && py <= it.y + ch - 4) hit = true;
        if (hit) {
            // 散放图标画在整理框之上；同一层内下标越大越后画（越在上）
            const int score = (it.group < 0 ? 2 : 0);
            if (score >= bestScore) { best = i; bestScore = score; }
        }
    }
    return best;
}

int DesktopIcons::HitVisualAt(float px, float py) const
{
    if (m_hidden || !m_tidyOn) return -1;
    const float cw = (m_style == 1) ? kMacCellW : (float)m_cellW;
    const float ch = (m_style == 1) ? kMacCellH : (float)m_cellH;
    // 与 HitTest 一样按绘制层次取最上层命中（右键也不能被压在下面的旧图标截胡）
    int best = -1, bestScore = -1;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (m_native && !it.portal) continue;   // 桌面分层：真图标归 explorer，仅抽屉映射项由本程序命中
        bool hit = false;
        if (PrankItemMoved(it)) {
            float dx, dy, rot; PrankCur(i, dx, dy, rot);
            const float vx = it.x + dx, vy = it.y + dy;
            if (px >= vx - 4.0f && px <= vx + cw + 4.0f &&
                py >= vy - 4.0f && py <= vy + ch + 4.0f) {
                const int score = 4 + (it.group < 0 ? 2 : 0);
                if (score >= bestScore) { best = i; bestScore = score; }
            }
            continue;
        }
        bool skipGeneric = false;
        if (m_style == 0 && it.group >= 0 && it.group < (int)m_fences.size()) {
            const IconFence& fn = m_fences[it.group];
            if (fn.collapsed && it.group != m_roll) continue;
            const float clipTop = fn.y + (float)m_titleH + 2.0f;
            const float clipBot = fn.y + fn.h - 2.0f;
            if (fn.viewMode == 1) {
                // 紧凑列表：整行（图标 + 文字）都可右键
                const float rowX = fn.x + (float)m_pad;
                const float rowW = fn.w - (float)(m_pad * 2);
                if (it.y + 28.0f <= clipTop || it.y >= clipBot) continue;
                if (px >= rowX && px <= rowX + rowW && py >= it.y && py <= it.y + 30.0f) hit = true;
                skipGeneric = true;
            } else {
                if (it.y + (float)m_cellH <= clipTop || it.y >= clipBot) continue;
            }
        }
        if (!hit && !skipGeneric) {
            // 命中区必须和真实绘制位置一致（原版桌面：整个图标图形 + 名称文字都能右键）：
            // Windows 风格图标画在 it.y+10（顶部 10px 留白），名称在 it.y+62；macOS 风格图标在 it.y+1、名称在 it.y+68。
            const float iconSz = (m_style == 1) ? 64.0f : 48.0f;
            const float ix0 = it.x + (cw - iconSz) * 0.5f;
            const float iy0 = (m_style == 1) ? (it.y + 1.0f) : (it.y + 4.0f);
            if (px >= ix0 - 6.0f && px <= ix0 + iconSz + 6.0f && py >= iy0 - 4.0f && py <= iy0 + iconSz + 4.0f)
                hit = true;
            if (!hit && it.label.srv) {
                const float lw = (float)it.label.w, lh = (float)it.label.h;
                const float lx0 = it.x + (cw - lw) * 0.5f;
                const float ly0 = iy0 + iconSz + 4.0f;
                if (px >= lx0 - 4.0f && px <= lx0 + lw + 4.0f && py >= ly0 - 3.0f && py <= ly0 + lh + 4.0f)
                    hit = true;
            }
        }
        if (hit) {
            const int score = (it.group < 0 ? 2 : 0);
            if (score >= bestScore) { best = i; bestScore = score; }
        }
    }
    return best;
}

void DesktopIcons::BeginDrag(int idx, float px, float py)
{
    if (m_native) return;
    if (idx < 0 || idx >= (int)m_items.size()) return;
    if (m_items[idx].portal) return;   // 文件夹门户里的项目只读映射，不支持拖进/拖出框
    for (auto& it : m_items) { it.dragging = false; it.dragLift = false; }
    // 多选状态下按住任一已选中的图标 → 整组一起拖（保持相互位置）；否则只拖按下的那个
    const bool batch = m_items[idx].selected && SelectedCount() > 1;
    // 被鲸鱼娘弄乱的图标：从它现在的视觉位置无缝接起拖拽，同时清掉这项的捣蛋偏移
    auto takePrankOffset = [&](int i) {
        DeskIcon& it = m_items[(size_t)i];
        float pdx = 0.0f, pdy = 0.0f, pr = 0.0f;
        if (PrankItemMoved(it)) {
            PrankCur(i, pdx, pdy, pr);
            it.prankDX = it.prankDY = it.prankRot = 0.0f;
            it.prankX0 = it.prankY0 = it.prankR0 = 0.0f;
            it.prankStart = 0; it.prankDurTicks = 0; it.prankAnimKind = 0; it.prankKicked = false;
        }
        return std::make_pair(pdx, pdy);
    };
    if (batch) {
        for (int i = 0; i < (int)m_items.size(); ++i) {
            DeskIcon& it = m_items[(size_t)i];
            if (!it.selected || it.portal) continue;
            const auto off = takePrankOffset(i);
            it.dragging = true;
            it.dragLift = false;
            it.dragOrigX = it.x;
            it.dragOrigY = it.y;
            it.dragDX = px - (it.x + off.first);
            it.dragDY = py - (it.y + off.second);
        }
    } else {
        DeskIcon& it = m_items[idx];
        const auto off = takePrankOffset(idx);
        it.dragging = true;
        it.dragLift = false;
        it.dragOrigX = it.x;
        it.dragOrigY = it.y;
        it.dragDX = px - (it.x + off.first);
        it.dragDY = py - (it.y + off.second);
    }
}

void DesktopIcons::DragTo(float px, float py)
{
    const float maxX = (float)m_screenW - m_cellW;
    const float maxY = (float)m_screenH - m_cellH;
    for (auto& it : m_items) {
        if (!it.dragging) continue;
        it.dragLift = true;            // 真的开始拖了：从这一刻起才用「提起」样式画
        it.x = ClampF(px - it.dragDX, 0.0f, maxX > 0.0f ? maxX : 0.0f);
        it.y = ClampF(py - it.dragDY, 0.0f, maxY > 0.0f ? maxY : 0.0f);
    }
}

int DesktopIcons::EndDrag(float px, float py)
{
    std::vector<int> dragged;
    for (int i = 0; i < (int)m_items.size(); ++i)
        if (m_items[i].dragging) dragged.push_back(i);
    if (dragged.empty()) return -1;
    const int idx = dragged[0];
    bool changedGroup = false;

    if (m_style == 1) {
        // macOS 方式：吸附到与 ArrangeMacAll 一致的疏朗格位（112×116），并把位置写回本桌面配置档
        float L = 0, T = 0, W = (float)m_screenW, H = (float)m_screenH;
        GetWorkArea(L, T, W, H);
        T += m_topInset;
        H -= m_topInset;
        if (m_dockOn) H -= 132.0f;
        const float right = L + W - m_marginX;
        for (int i : dragged) {
            DeskIcon& it = m_items[i];
            it.dragging = false;
            it.dragLift = false;
            const float gx = right - floorf((right - it.x) / kMacCellW + 0.5f) * kMacCellW;
            const float gy = T + m_marginY + floorf((it.y - (T + m_marginY)) / kMacCellH + 0.5f) * kMacCellH;
            it.x = ClampF(gx, L, L + W - kMacCellW);
            it.y = ClampF(gy, T, T + H - kMacCellH);
            it.hasPos = true;
        }
        LayoutFences();
        SaveMap();
        return idx;
    }

    // 松手位置落在哪个整理框：整组一起进/出该框（框外就是散放到桌面）
    const int f = FenceAt(px, py);
    for (int i : dragged) {
        DeskIcon& it = m_items[i];
        it.dragging = false;
        it.dragLift = false;
        if (f >= 0) {
            if (f != it.group) { it.group = f; it.manual = true; changedGroup = true; }
        } else {
            // 落在框外 → 直接摆在桌面上
            it.group  = -1;
            it.manual = true;
            it.hasPos = true;
            changedGroup = true;
        }
    }

    if (m_style == 0) {
        // 和原桌面一样：松手落到桌面空白处就吸附到离落点最近的图标格（落在别的图标上则交换位置），
        // 不留在鼠标松开时的任意像素位置，也不叠到别的图标上
        const bool single = (dragged.size() == 1);
        for (int i : dragged)
            if (m_items[i].group < 0) PlaceLooseAt(i, px, py, single);
    }
    m_dropLayout = true;
    LayoutFences();
    m_dropLayout = false;
    if (changedGroup) SaveMap();
    return idx;
}

void DesktopIcons::CancelDrag(bool relayout)
{
    bool any = false;
    for (auto& it : m_items) {
        if (!it.dragging) continue;
        it.dragging = false;
        it.dragLift = false;
        it.x = it.dragOrigX;
        it.y = it.dragOrigY;
        any = true;
    }
    if (any && relayout) LayoutFences();
}

std::vector<std::wstring> DesktopIcons::DraggedPaths() const
{
    std::vector<std::wstring> out;
    for (const auto& it : m_items) {
        if (!it.dragging || it.portal) continue;
        if (it.path.empty() || IsNamespacePath(it.path)) continue;
        out.push_back(it.path);
    }
    return out;
}

std::vector<std::wstring> DesktopIcons::SelectedPaths() const
{
    std::vector<std::wstring> out;
    for (const auto& it : m_items) {
        if (!it.selected || it.portal) continue;
        if (it.path.empty() || IsNamespacePath(it.path)) continue;
        out.push_back(it.path);
    }
    return out;
}

std::wstring DesktopIcons::ItemPath(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return std::wstring();
    return m_items[(size_t)idx].path;
}

// ---------------------------------------------------------------- 桌面图标重命名（F2）

bool DesktopIcons::ItemIsShortcut(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    const std::wstring& p = m_items[(size_t)idx].path;
    if (p.size() < 4) return false;
    std::wstring ext = p.substr(p.size() - 4);
    for (wchar_t& c : ext) c = (wchar_t)towlower(c);
    return ext == L".lnk";
}

bool DesktopIcons::CanRenameItem(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    const DeskIcon& it = m_items[(size_t)idx];
    // 系统命名空间项（此电脑 / 回收站 / 网络 / 控制面板 / 用户文件夹）和 ::{CLSID} 解析路径不是磁盘上的文件，不能改名
    if (it.nameGroup == 0) return false;
    if (it.path.empty() || it.path.rfind(L"::", 0) == 0) return false;
    return true;
}

bool DesktopIcons::RenameItem(int idx, const std::wstring& rawName, std::wstring& errOut)
{
    errOut.clear();
    if (idx < 0 || idx >= (int)m_items.size()) { errOut = L"找不到要重命名的桌面图标。"; return false; }
    if (!CanRenameItem(idx)) { errOut = L"这是 Windows 系统图标，不能在桌面上重命名。"; return false; }

    // ---- 名称清洗与校验（规则与资源管理器一致）
    std::wstring name = rawName;
    auto isBlank = [](wchar_t c) { return c == L' ' || c == L'\t' || c == L'\u3000'; };
    while (!name.empty() && isBlank(name.front())) name.erase(name.begin());
    while (!name.empty() && (isBlank(name.back()) || name.back() == L'.')) name.pop_back();   // Windows 不允许结尾是空格或点
    if (name.empty()) { errOut = L"名称不能为空。"; return false; }
    static const wchar_t* kBadChars = L"<>:\"/\\|?*";
    for (wchar_t c : name) {
        if (c < 32 || wcschr(kBadChars, c)) {
            errOut = L"名称不能包含下列字符：\\ / : * ? \" < > |";
            return false;
        }
    }
    {   // 保留设备名（CON / PRN / AUX / NUL / COM1-9 / LPT1-9）不能用
        std::wstring stem = name;
        const size_t dot = stem.find(L'.');
        if (dot != std::wstring::npos) stem = stem.substr(0, dot);
        std::wstring up = stem;
        for (wchar_t& c : up) c = (wchar_t)towupper(c);
        static const wchar_t* kReserved[] = {
            L"CON", L"PRN", L"AUX", L"NUL",
            L"COM1", L"COM2", L"COM3", L"COM4", L"COM5", L"COM6", L"COM7", L"COM8", L"COM9",
            L"LPT1", L"LPT2", L"LPT3", L"LPT4", L"LPT5", L"LPT6", L"LPT7", L"LPT8", L"LPT9"
        };
        for (const wchar_t* r : kReserved) {
            if (up == r) { errOut = L"该名称为系统保留名称，不能使用。"; return false; }
        }
    }

    DeskIcon& it = m_items[(size_t)idx];
    const std::wstring oldPath = it.path;
    const std::wstring oldName = it.name;
    const bool lnk = ItemIsShortcut(idx);

    // 实际文件名：快捷方式在桌面上显示的名字不带 .lnk，改名时把后缀补回去（用户自己输了 .lnk 就不重复补）
    std::wstring fileName = name;
    if (lnk) {
        std::wstring tail = (name.size() >= 4) ? name.substr(name.size() - 4) : std::wstring();
        for (wchar_t& c : tail) c = (wchar_t)towlower(c);
        if (tail != L".lnk") fileName += L".lnk";
    }
    std::wstring newDisplay = fileName;
    if (lnk) newDisplay = fileName.substr(0, fileName.size() - 4);

    const size_t slash = oldPath.find_last_of(L'\\');
    if (slash == std::wstring::npos) { errOut = L"无法解析该图标在磁盘上的位置。"; return false; }
    const std::wstring newPath = oldPath.substr(0, slash + 1) + fileName;

    if (newPath == oldPath) return true;               // 名字没变：直接当成功
    if (newDisplay == oldName && fileName == oldPath.substr(slash + 1)) return true;

    auto lower = [](std::wstring s) { for (wchar_t& c : s) c = (wchar_t)towlower(c); return s; };
    {
        const DWORD a = GetFileAttributesW(newPath.c_str());
        // 目标已存在 = 冲突；大小写不同不算冲突（同一目录里原地改大小写）
        if (a != INVALID_FILE_ATTRIBUTES && lower(newPath) != lower(oldPath)) {
            errOut = L"此位置已经包含名称为“" + fileName + L"”的文件或文件夹，请换一个名称。";
            return false;
        }
    }

    if (!MoveFileExW(oldPath.c_str(), newPath.c_str(), 0)) {
        const DWORD e = GetLastError();
        if (e == ERROR_SHARING_VIOLATION || e == ERROR_ACCESS_DENIED)
            errOut = L"无法重命名：文件正在被其他程序使用，或没有修改权限，请关闭后重试。";
        else if (e == ERROR_ALREADY_EXISTS || e == ERROR_FILE_EXISTS)
            errOut = L"此位置已经包含同名文件或文件夹，请换一个名称。";
        else if (e == ERROR_PATH_NOT_FOUND || e == ERROR_FILE_NOT_FOUND)
            errOut = L"无法重命名：找不到该文件，可能已被移动或删除。";
        else {
            wchar_t b[128] = {};
            swprintf(b, 128, L"无法重命名（系统错误 %lu）。", (unsigned long)e);
            errOut = b;
        }
        return false;
    }

    // 通知 Shell：图标缓存 / 快速访问 / 第三方程序里的路径同步更新
    SHChangeNotify(SHCNE_RENAMEITEM, 0, oldPath.c_str(), newPath.c_str());

    // 模型同步（图标位图与标签由调用方 RefreshBegin 重建）
    it.path = newPath;
    it.name = newDisplay;
    // Dock 收藏里如果保存的是这个路径，同步改掉
    for (auto& p : m_dockSaved) {
        if (_wcsicmp(p.c_str(), oldPath.c_str()) == 0) p = newPath;
    }
    // 把改名后的条目写回 icons.ini：新名字沿用原来的整理框 / 散放坐标
    SaveMap();
    return true;
}

void DesktopIcons::Launch(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    DeskIcon& it = m_items[idx];
    if (it.portal && it.isFolder && it.group >= 0 && it.group < (int)m_fences.size() &&
        !m_fences[it.group].portalPath.empty()) {
        // 文件夹门户里双击子文件夹：在门户内向下浏览（像资源管理器一样），不是弹出一个窗口
        m_fences[it.group].portalView = it.path;
        ScanPortals();
        LayoutFences();
        SaveMap();
        return;
    }
    EnqueueOpenAsync(it.path);
}

// ---------------------------------------------------------------- 多选 / 框选 / 删除 / 新建 / 滚动 / 同步

void DesktopIcons::ClearSelection()
{
    for (auto& it : m_items) it.selected = false;
}

void DesktopIcons::SelectOnly(int idx)
{
    for (int i = 0; i < (int)m_items.size(); ++i) m_items[i].selected = (i == idx);
}

void DesktopIcons::ToggleSelection(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    m_items[idx].selected = !m_items[idx].selected;
}

bool DesktopIcons::IsSelected(int idx) const
{
    return idx >= 0 && idx < (int)m_items.size() && m_items[idx].selected;
}

int DesktopIcons::SelectedCount() const
{
    int c = 0;
    for (const auto& it : m_items) if (it.selected) ++c;
    return c;
}

int DesktopIcons::FirstSelected() const
{
    for (int i = 0; i < (int)m_items.size(); ++i) if (m_items[i].selected) return i;
    return -1;
}

int DesktopIcons::SelectedOrFocused() const
{
    // 原版桌面：键盘焦点在选中组内时，F2 / Enter / 右键菜单都作用于焦点项；否则退回首个选中项
    if (m_keyFocus >= 0 && m_keyFocus < (int)m_items.size() && m_items[(size_t)m_keyFocus].selected)
        return m_keyFocus;
    return FirstSelected();
}

bool DesktopIcons::LabelHitAt(int idx, float px, float py) const
{
    if (idx < 0 || idx >= (int)m_items.size() || m_native) return false;
    const DeskIcon& it = m_items[(size_t)idx];
    const float cw = (m_style == 1) ? kMacCellW : (float)m_cellW;
    const float ch = (m_style == 1) ? kMacCellH : (float)m_cellH;
    if (px < it.x || px > it.x + cw) return false;
    if (it.group >= 0 && it.group < (int)m_fences.size() && m_fences[it.group].viewMode == 1) {
        // 紧凑列表：名称在 22px 小图标右侧
        return px >= it.x + 30.0f && px <= it.x + (float)m_cellW && py >= it.y && py <= it.y + 28.0f;
    }
    // 和绘制一致：Windows 风格 48px 图标画在 it.y+10，名称从 it.y+62 开始；macOS 风格 64px 图标在 it.y+1，名称在 it.y+68
    const float iconSz = (m_style == 1) ? 64.0f : 48.0f;
    const float iy0 = (m_style == 1) ? (it.y + 1.0f) : (it.y + 4.0f);
    float lx0 = it.x, lx1 = it.x + cw;
    if (it.label.srv) {
        lx0 = it.x + (cw - (float)it.label.w) * 0.5f;
        lx1 = lx0 + (float)it.label.w;
    }
    return px >= lx0 - 6.0f && px <= lx1 + 6.0f &&
           py >= iy0 + iconSz + 1.0f && py <= it.y + ch;
}

// 图标名称文字在图层坐标系中的矩形（和实际绘制一致；标签纹理含 2px 内边距）。
// 原桌面式重命名把 EDIT 框精确贴到这个矩形上，直接盖住图标文字原地编辑。
bool DesktopIcons::ItemLabelRect(int idx, RECT& out) const
{
    SetRectEmpty(&out);
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    const DeskIcon& it = m_items[idx];
    const float cw = (m_style == 1) ? kMacCellW : (float)m_cellW;
    const float lw = it.label.srv ? (float)it.label.w : cw;
    const float lh = it.label.srv ? (float)it.label.h : 18.0f;
    float lx, ly;
    if (m_style == 0 && it.group >= 0 && it.group < (int)m_fences.size() && m_fences[it.group].viewMode == 1) {
        // 紧凑列表：名称在 22px 小图标右侧，垂直居中于 30px 行
        lx = it.x + 36.0f;
        ly = it.y + (30.0f - lh) * 0.5f;
    } else {
        // Windows 风格：48px 图标画在 it.y+10，名称在 it.y+62；macOS 风格：64px 图标 it.y+1，名称 it.y+68
        const float iconSz = (m_style == 1) ? 64.0f : 48.0f;
        const float iy0 = (m_style == 1) ? (it.y + 1.0f) : (it.y + 4.0f);
        lx = it.x + (cw - lw) * 0.5f;
        ly = iy0 + iconSz + 4.0f;
    }
    out.left   = (LONG)floorf(lx);
    out.top    = (LONG)floorf(ly);
    out.right  = (LONG)ceilf(lx + lw);
    out.bottom = (LONG)ceilf(ly + lh);
    return (out.right > out.left && out.bottom > out.top);
}

// ---------------------------------------------------------------- 键盘导航（对齐原生 Windows 桌面）
// 拼音首字母边界表：按 GB2312 区位，覆盖国标一级汉字（3755 字，按拼音排序）。
// 每段的第一个字节序对应一个拼音首字母；用 WideChar→GB2312 的两字节码在区间内查表。
static const unsigned short kPyBoundary[] = {   // GB2312 一级汉字拼音首字边界（跳 I/U/V，共 23 段）
    0xB0A1,0xB0C5,0xB2C1,0xB4EE,0xB6EA,0xB7A2,0xB8C1,0xB9FE,0xBBF7,
    0xBFA6,0xC0AC,0xC2E8,0xC4C3,0xC5B6,0xC5BE,0xC6DA,0xC8BB,0xC8F6,
    0xCBFA,0xCDDA,0xCEF4,0xD1B9,0xD4D1
};
static const wchar_t kPyLetter[] = L"ABCDEFGHJKLMNOPQRSTWXYZ";  // 与边界一一对应（23 个：A-Z 去 I/U/V）

// 取一个显示名的"首字母"：拉丁字母直接大写；汉字转拼音首字母；其它字符取自身。
static wchar_t NavInitial(wchar_t c)
{
    if (c >= L'a' && c <= L'z') return (wchar_t)(c - L'a' + L'A');
    if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) return c;
    if (c >= 0x4E00 && c <= 0x9FA5) {   // CJK 统一汉字
        char mb[3] = {};
        if (WideCharToMultiByte(936, 0, &c, 1, mb, sizeof(mb), nullptr, nullptr) > 0) {
            const unsigned short code = ((unsigned char)mb[0] << 8) | (unsigned char)mb[1];
            const int n = (int)(sizeof(kPyBoundary) / sizeof(kPyBoundary[0]));
            for (int i = n - 1; i >= 0; --i) {
                if (code >= kPyBoundary[i]) return kPyLetter[i];
            }
        }
        return 0;
    }
    return c;
}

// 可见、可参与键盘导航的图标，按视觉顺序（行 band → 列 x）排列。
// 与绘制一致地排除：正在拖动的、门户内子项由门户单独处理仍可导航、系统项保留（原生桌面也能选中）。
std::vector<int> DesktopIcons::BuildNavOrder() const
{
    std::vector<int> order;
    order.reserve(m_items.size());
    const float bandH = (m_style == 1) ? kMacCellH : (float)m_cellH;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (it.dragging) continue;
        if (m_native) continue;                       // 真桌面模式图标交 explorer，本层不导航
        if (it.group >= 0 && it.group < (int)m_fences.size() && m_fences[it.group].collapsed) continue;
        order.push_back(i);
    }
    std::sort(order.begin(), order.end(), [this, bandH](int a, int b) {
        const DeskIcon& A = m_items[a];
        const DeskIcon& B = m_items[b];
        const int ba = (int)floorf(A.y / (bandH * 0.62f));
        const int bb = (int)floorf(B.y / (bandH * 0.62f));
        if (ba != bb) return ba < bb;
        return A.x < B.x;
    });
    return order;
}

void DesktopIcons::NavSelectAll()
{
    ClearSelection();
    if (m_native) return;
    int first = -1;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (it.dragging) continue;
        if (it.group >= 0 && it.group < (int)m_fences.size() && m_fences[it.group].collapsed) continue;
        m_items[i].selected = true;
        if (first < 0) first = i;
    }
    m_keyFocus = first;
    m_navAnchor = first;
}

int DesktopIcons::NavRangeTo(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size() || m_native) return -1;
    std::vector<int> order = BuildNavOrder();
    int from = m_navAnchor >= 0 ? m_navAnchor : (m_keyFocus >= 0 ? m_keyFocus : idx);
    // 在视觉顺序里找锚点与目标的位置
    int pa = -1, pb = -1;
    for (int k = 0; k < (int)order.size(); ++k) {
        if (order[k] == from) pa = k;
        if (order[k] == idx)  pb = k;
    }
    if (pb < 0) { SelectOnly(idx); m_keyFocus = idx; m_navAnchor = idx; return idx; }
    if (pa < 0) pa = pb;
    ClearSelection();
    const int lo = pa < pb ? pa : pb, hi = pa < pb ? pb : pa;
    for (int k = lo; k <= hi && k < (int)order.size(); ++k) m_items[order[k]].selected = true;
    m_keyFocus = idx;
    return idx;
}

int DesktopIcons::NavNext(int dir, bool shiftHeld)
{
    if (m_native) return -1;
    std::vector<int> order = BuildNavOrder();
    if (order.empty()) return -1;

    int cur = m_keyFocus >= 0 ? m_keyFocus : FirstSelected();
    if (cur < 0) {                       // 还没有焦点：从视觉顺序第一个开始
        cur = order[0];
        SelectOnly(cur);
        m_keyFocus = cur;
        m_navAnchor = cur;
        return cur;
    }
    const DeskIcon C = m_items[cur];
    const float cx = C.x + C.imgW * 0.5f, cy = C.y + C.imgH * 0.5f;

    // 目标打分：主轴方向的投影距离为主，垂直方向的偏移做惩罚（优先同一行/列）。
    int best = -1;
    double bestScore = 1e30;
    for (int idx : order) {
        if (idx == cur) continue;
        const DeskIcon& it = m_items[idx];
        const float x = it.x + it.imgW * 0.5f, y = it.y + it.imgH * 0.5f;
        const double dx = x - cx, dy = y - cy;
        double main = 0, cross = 0;
        if (dir == 0) { if (dx >= -2) continue; main = -dx; cross = fabs(dy); }         // 左
        else if (dir == 1) { if (dx <= 2) continue; main = dx; cross = fabs(dy); }       // 右
        else if (dir == 2) { if (dy >= -2) continue; main = -dy; cross = fabs(dx); }     // 上
        else { if (dy <= 2) continue; main = dy; cross = fabs(dx); }                     // 下
        const double score = main + cross * 3.0;
        if (score < bestScore) { bestScore = score; best = idx; }
    }
    if (best < 0) return -1;              // 该方向没有更远的图标：保持焦点不动

    if (shiftHeld) {
        NavRangeTo(best);                 // 扩展选区，锚点不变
    } else {
        SelectOnly(best);
        m_keyFocus = best;
        m_navAnchor = best;
    }
    return best;
}

int DesktopIcons::NavByInitial(wchar_t ch, bool shiftHeld)
{
    if (m_native) return -1;
    const wchar_t want = NavInitial(ch);
    if (!want) return -1;
    std::vector<int> order = BuildNavOrder();
    if (order.empty()) return -1;

    const int cur = m_keyFocus >= 0 ? m_keyFocus : FirstSelected();
    int start = 0;
    for (int k = 0; k < (int)order.size(); ++k) if (order[k] == cur) { start = k + 1; break; }

    // 从焦点之后循环查找首字母匹配的项；单个字母连续按可循环到下一个同名首字母。
    for (int step = 0; step < (int)order.size(); ++step) {
        const int k = (start + step) % (int)order.size();
        const int idx = order[k];
        const std::wstring& nm = m_items[idx].name;
        if (nm.empty()) continue;
        if (NavInitial(nm[0]) != want) continue;
        if (shiftHeld) NavRangeTo(idx);
        else { SelectOnly(idx); m_keyFocus = idx; m_navAnchor = idx; }
        return idx;
    }
    return -1;
}

int DesktopIcons::NavEdge(bool end, bool shiftHeld)
{
    if (m_native) return -1;
    std::vector<int> order = BuildNavOrder();
    if (order.empty()) return -1;
    const int idx = end ? order.back() : order.front();
    if (shiftHeld) {
        if (m_navAnchor < 0) m_navAnchor = m_keyFocus >= 0 ? m_keyFocus : idx;
        NavRangeTo(idx);
    } else {
        SelectOnly(idx);
        m_keyFocus = idx;
        m_navAnchor = idx;
    }
    return idx;
}

int DesktopIcons::NavOpenFocus()
{
    if (m_native) return -1;
    // 原版桌面：多选后按 Enter = 打开所有选中项；单选 / 无选区时打开焦点项
    std::vector<int> targets;
    if (SelectedCount() > 1) {
        for (int i = 0; i < (int)m_items.size(); ++i)
            if (m_items[i].selected) targets.push_back(i);
        // 按视觉顺序打开，和资源管理器一致
        std::vector<int> order = BuildNavOrder();
        std::vector<int> sorted;
        for (int i : order) if (m_items[i].selected) sorted.push_back(i);
        if (!sorted.empty()) targets = sorted;
    } else {
        const int idx = SelectedOrFocused();
        if (idx >= 0) targets.push_back(idx);
    }
    if (targets.empty()) return -1;
    for (int idx : targets) Launch(idx);
    return targets[0];
}

bool DesktopIcons::BeginMarquee(float px, float py)
{
    if (m_native) return false;   // 框选交还 explorer
    m_mqActive = true;
    m_mqAdd = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    m_mqX0 = m_mqX1 = px;
    m_mqY0 = m_mqY1 = py;
    // 桌面空白处拖拽只做框选：不会凭空新建整理框（要新建请用右键 / 托盘菜单的「新建格子」）
    return true;
}

void DesktopIcons::MarqueeTo(float px, float py)
{
    if (!m_mqActive) return;
    m_mqX1 = px;
    m_mqY1 = py;
}

bool DesktopIcons::EndMarquee(bool add)
{
    if (!m_mqActive) return false;
    m_mqActive = false;
    float x0 = std::min(m_mqX0, m_mqX1), x1 = std::max(m_mqX0, m_mqX1);
    float y0 = std::min(m_mqY0, m_mqY1), y1 = std::max(m_mqY0, m_mqY1);
    if (x1 - x0 < 3.0f && y1 - y0 < 3.0f) {        // 只是点了一下空白：清空选择
        if (!add) { ClearSelection(); m_keyFocus = -1; m_navAnchor = -1; }
        return false;
    }
    if (!add) { ClearSelection(); m_keyFocus = -1; m_navAnchor = -1; }
    bool any = false;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        DeskIcon& it = m_items[i];
        // 折叠/滚出视野的跳过
        if (m_style == 0 && it.group >= 0 && it.group < (int)m_fences.size()) {
            const IconFence& fn = m_fences[it.group];
            if (fn.collapsed && it.group != m_roll) continue;
            if (it.y + (float)m_cellH <= fn.y + (float)m_titleH + 2.0f || it.y >= fn.y + fn.h - 2.0f) continue;
        }
        const float ix0 = it.x, iy0 = it.y;
        const float iw = (float)m_cellW, ih = (float)m_cellH;
        if (ix0 < x1 && ix0 + iw > x0 && iy0 < y1 && iy0 + ih > y0) {
            it.selected = true;
            any = true;
        }
    }
    // 框选后：焦点 / 锚点落在视觉顺序的第一个选中项上，之后 Shift+方向键、F2、Enter 的行为与原版桌面一致
    if (any) {
        for (int i : BuildNavOrder()) {
            if (m_items[i].selected) { m_keyFocus = i; m_navAnchor = i; break; }
        }
    }
    // 不再「拖出矩形自动新建格子」：框选没碰到图标时松手就是普通空白框选，不创建任何框
    return any;
}

void DesktopIcons::MarqueeRect(float& x, float& y, float& w, float& h) const
{
    x = std::min(m_mqX0, m_mqX1);
    y = std::min(m_mqY0, m_mqY1);
    w = std::abs(m_mqX1 - m_mqX0);
    h = std::abs(m_mqY1 - m_mqY0);
}

void DesktopIcons::DrawMarqueeOverlay(Renderer& r)
{
    if (!m_mqActive) return;
    float x, y, w, h;
    MarqueeRect(x, y, w, h);
    r.DrawRect(x, y, w, h, 0.30f, 0.62f, 1.0f, 0.14f);
    r.DrawRect(x, y, w, 1.0f, 0.65f, 0.88f, 1.0f, 0.90f);
    r.DrawRect(x, y + h - 1.0f, w, 1.0f, 0.65f, 0.88f, 1.0f, 0.90f);
    r.DrawRect(x, y, 1.0f, h, 0.65f, 0.88f, 1.0f, 0.90f);
    r.DrawRect(x + w - 1.0f, y, 1.0f, h, 0.65f, 0.88f, 1.0f, 0.90f);
}

static bool DesktopIcons_IsRecycleName(const std::wstring& n)
{
    return n == L"回收站" || _wcsicmp(n.c_str(), L"Recycle Bin") == 0;
}

bool DesktopIcons::IsRecycleItem(int idx) const
{
    return idx >= 0 && idx < (int)m_items.size() && DesktopIcons_IsRecycleName(m_items[idx].name);
}

bool DesktopIcons::ItemIsNamespace(int idx) const
{
    return idx >= 0 && idx < (int)m_items.size() && IsNamespacePath(m_items[idx].path);
}

bool DesktopIcons::IsRecycleAt(float px, float py)
{
    if (m_dockOn && DockSlotHit(px, py) == -4) return true;
    if (m_dockOn) {
        const int d = DockHitTest(px, py);
        if (d >= 0 && d < (int)m_items.size() && DesktopIcons_IsRecycleName(m_items[d].name)) return true;
    }
    if (m_style == 0) {
        // 拖拽过程中被拖的图标本身正跟着光标走；命中回收站时必须跳过 dragging 项，
        // 否则落点被自己盖住，HitTest 返回被拖的图标而不是底下的回收站图标。
        const int hit = HitTest(px, py, true);
        if (hit >= 0 && DesktopIcons_IsRecycleName(m_items[hit].name)) return true;
        // 回收站可能被归类在某个格子里但当前不可见（滚动）——不处理
    }
    return false;
}

// permanent=true：Shift+Delete 永久删除 —— 不带 FOF_ALLOWUNDO，带 FOF_WANTNUKEWARNING 让系统弹「永久删除」确认框（原版桌面一致）
static bool DesktopIcons_RecyclePaths(const std::vector<std::wstring>& paths, bool permanent = false)
{
    std::vector<wchar_t> from;
    int count = 0;
    for (const std::wstring& p : paths) {
        if (p.empty() || IsNamespacePath(p)) continue;
        from.insert(from.end(), p.begin(), p.end());
        from.push_back(L'\0');
        ++count;
    }
    if (count == 0) return false;
    from.push_back(L'\0');
    SHFILEOPSTRUCTW op = {};
    op.hwnd   = nullptr;
    op.wFunc  = FO_DELETE;
    op.pFrom  = from.data();
    op.fFlags = permanent ? (FOF_WANTNUKEWARNING | FOF_NOERRORUI)
                          : (FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT);
    const int r = SHFileOperationW(&op);
    if (r != 0) return false;
    if (op.fAnyOperationsAborted) return false;   // 永久删除确认框里点了「否」
    return true;
}

int DesktopIcons::DeleteSelected(bool permanent)
{
    std::vector<std::wstring> paths;
    for (const auto& it : m_items) {
        if (!it.selected || it.portal) continue;   // 门户项目不属于桌面，不跟着删除键进回收站
        if (IsNamespacePath(it.path)) continue;
        paths.push_back(it.path);
    }
    if (paths.empty()) return 0;
    if (!DesktopIcons_RecyclePaths(paths, permanent)) return 0;
    // 增量：只重新枚举+布局（毫秒级），图标纹理由主循环每帧 TextureStep 补，
    // 不再同步重建所有图标（原来在这里卡住主线程，按 Delete 明显卡一下）
    if (m_dev) RefreshBegin(m_dev, m_screenW, m_screenH);
    return (int)paths.size();
}

bool DesktopIcons::DeleteAt(int idx, bool permanent)
{
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    if (m_items[idx].portal) return false;
    if (IsNamespacePath(m_items[idx].path)) return false;
    std::vector<std::wstring> paths{ m_items[idx].path };
    if (!DesktopIcons_RecyclePaths(paths, permanent)) return false;
    if (m_dev) RefreshBegin(m_dev, m_screenW, m_screenH);
    return true;
}

// 从资源管理器等外部拖入桌面「回收站」图标的文件：移入回收站（可还原，无确认框，和原桌面一致）
int SendFilesToRecycleBin(const std::vector<std::wstring>& paths)
{
    std::vector<std::wstring> real;
    for (const auto& p : paths) if (!p.empty() && !IsNamespacePath(p)) real.push_back(p);
    if (real.empty()) return 0;
    if (!DesktopIcons_RecyclePaths(real, false)) return 0;
    return (int)real.size();
}

static std::wstring DesktopIcons_UserDesktop()
{
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) && p) {
        out = p;
        CoTaskMemFree(p);
    }
    return out;
}

bool DesktopIcons::NewDesktopItem(int kind)
{
    const std::wstring dir = DesktopIcons_UserDesktop();
    if (dir.empty()) return false;
    std::wstring path;
    if (kind == 0) {
        const wchar_t* base = L"新建文件夹";
        for (int n = 1; n < 500; ++n) {
            wchar_t nm[64] = {};
            if (n == 1) swprintf(nm, 64, L"%ls", base);
            else        swprintf(nm, 64, L"%ls (%d)", base, n);
            path = dir + L"\\" + nm;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                if (CreateDirectoryW(path.c_str(), nullptr)) break;
                path.clear();
            } else path.clear();
        }
    } else {
        const wchar_t* base = L"新建文本文档";
        for (int n = 1; n < 500; ++n) {
            wchar_t nm[80] = {};
            if (n == 1) swprintf(nm, 80, L"%ls.txt", base);
            else        swprintf(nm, 80, L"%ls (%d).txt", base, n);
            path = dir + L"\\" + nm;
            if (GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
                HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                       FILE_ATTRIBUTE_NORMAL, nullptr);
                if (h != INVALID_HANDLE_VALUE) { CloseHandle(h); break; }
                path.clear();
            } else path.clear();
        }
    }
    if (path.empty()) return false;
    // 新建走轻量刷新：新建文件夹/文本文档只重新枚举+布局，纹理交给主循环增量补。
    // 原来同步全量重建所有图标纹理，导致「新建很慢」（卡住主线程几十~上百 ms）。
    if (m_dev) RefreshBegin(m_dev, m_screenW, m_screenH);
    return true;
}

bool DesktopIcons::AddFenceAt(float px, float py)
{
    std::wstring nm = L"新格子";
    for (int n = 2; GroupByName(nm) >= 0 && n < 500; ++n) {
        wchar_t b[64] = {};
        swprintf(b, 64, L"新格子 %d", n);
        nm = b;
    }
    IconFence fn;
    fn.name = nm;
    fn.custom = true;
    fn.w = (float)(m_pad * 2 + 3 * m_cellW);
    fn.h = (float)m_titleH + CellTopGap() + 2 * m_cellH + CellBotGap();
    fn.x = ClampF(px - fn.w * 0.5f, (float)m_marginX, std::max((float)m_marginX, (float)m_screenW - fn.w - (float)m_marginX));
    fn.y = ClampF(py - fn.h * 0.5f, (float)(m_marginY + m_titleH), std::max((float)m_marginY, (float)m_screenH - fn.h - (float)m_marginY));
    if (m_dev)
        fn.title.Build(m_dev, fn.name.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    m_fences.push_back(fn);
    LayoutFences();
    SaveMap();
    return true;
}

bool DesktopIcons::AddFenceRect(float x, float y, float w, float h)
{
    float workL = 0, workT = 0, workW = (float)m_screenW, workH = (float)m_screenH;
    GetWorkArea(workL, workT, workW, workH);
    const float minW = (float)(m_pad * 2 + m_cellW);
    const float minH = (float)m_titleH + CellTopGap() + (float)m_cellH + CellBotGap();
    w = ClampF(w, minW, workW - m_marginX * 2);
    h = ClampF(h, minH, workH - m_marginY * 2);
    x = ClampF(x, workL + m_marginX, workL + workW - w - m_marginX);
    y = ClampF(y, workT + m_marginY, workT + workH - h - m_marginY);
    std::wstring nm = L"新格子";
    for (int n = 2; GroupByName(nm) >= 0 && n < 500; ++n) {
        wchar_t b[64] = {};
        swprintf(b, 64, L"新格子 %d", n);
        nm = b;
    }
    IconFence fn;
    fn.name = nm;
    fn.custom = true;
    fn.x = x; fn.y = y; fn.w = w; fn.h = h;
    if (m_dev) fn.title.Build(m_dev, nm.c_str(), 14, 240, 0, 0.92f, 0.98f, 1.0f, true, false);
    m_fences.push_back(fn);
    LayoutFences();
    SaveMap();
    return true;
}

bool DesktopIcons::WheelAt(float px, float py, int delta)
{
    if (m_style != 0 || delta == 0) return false;
    const int fi = FenceAt(px, py);
    if (fi < 0) return false;
    IconFence& fn = m_fences[fi];
    if (fn.collapsed) return false;
    const int n = (int)fn.items.size();
    const bool listView = (fn.viewMode == 1);
    const int rowH = listView ? 30 : m_cellH;
    const int cols = listView ? 1 : std::max(1, (int)((fn.w - (float)(m_pad * 2)) / (float)m_cellW));
    const int rows = listView ? n : (n + cols - 1) / cols;
    const int visRows = std::max(1, (int)((fn.h - (float)m_titleH - CellTopGap() - CellBotGap()) / (float)rowH));
    const int maxScroll = std::max(0, (rows - visRows) * rowH);
    if (maxScroll <= 0) return false;
    int step = (delta / 120) * rowH;
    if (step == 0) step = delta > 0 ? rowH : -rowH;
    fn.scroll = std::max(0, std::min(fn.scroll - step, maxScroll));
    LayoutFences();
    return true;
}

// 回收站空/满状态缓存（CalcDeskSig 用）：清空回收站后由 DesktopIcons_InvalidateRecycleBinCache 立即作废，
// 下一次 SyncCheck 就能看到「空」并重建回收站图标（否则最多要等 1.5s 缓存过期）
static DWORD g_rbCacheTick = 0;
static bool  g_rbCacheFull = false;

void DesktopIcons_InvalidateRecycleBinCache()
{
    g_rbCacheTick = 0;
    g_rbCacheFull = false;
}

unsigned long long DesktopIcons::CalcDeskSig()
{
    unsigned long long h = 1469598103934665603ULL;
    auto mix = [&](unsigned long long v) { h ^= v; h *= 1099511628211ULL; };
    auto scan = [&](const std::wstring& dir, bool liveMeta) -> int {
        if (dir.empty()) return 0;
        WIN32_FIND_DATAW fd = {};
        HANDLE f = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (f == INVALID_HANDLE_VALUE) return 0;
        int c = 0;
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            ++c;
            for (const wchar_t* p = fd.cFileName; *p; ++p) mix((unsigned long long)*p);
            // 目录枚举缓存对正在写入的大文件可能返回旧大小/时间；直接查一次属性才能感知内容仍在变化，
            // 配合稳定签名等待，复制过程中就不会反复重建桌面
            WIN32_FILE_ATTRIBUTE_DATA fa = {};
            if (liveMeta &&
                GetFileAttributesExW((dir + L"\\" + fd.cFileName).c_str(), GetFileExInfoStandard, &fa)) {
                mix(((unsigned long long)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime);
                mix(((unsigned long long)fa.nFileSizeHigh << 32) | fa.nFileSizeLow);
                mix((unsigned long long)fa.dwFileAttributes);
            } else {
                mix(((unsigned long long)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime);
                mix(((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
                mix((unsigned long long)fd.dwFileAttributes);
            }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
        return c;
    };
    PWSTR p = nullptr;
    std::wstring user, pub;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) && p) { user = p; CoTaskMemFree(p); }
    p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_PublicDesktop, 0, nullptr, &p)) && p) { pub = p; CoTaskMemFree(p); }
    mix((unsigned long long)scan(user, true));
    mix((unsigned long long)scan(pub, true));
    // 回收站空/满变化：清空回收站或往里删东西后，桌面回收站图标要从「满」切到「空」（对齐原生）。
    // 回收站内容不在桌面目录里，签名必须显式混入它的状态，否则 SyncCheck 不会触发重建图标。
    {
        // 回收站查询是 Shell 调用，低频缓存即可，避免每次轮询都拖慢桌面交互
        const DWORD now = GetTickCount();
        if (now - g_rbCacheTick > 1500) {
            g_rbCacheTick = now;
            SHQUERYRBINFO rbi = {};
            rbi.cbSize = sizeof(rbi);
            g_rbCacheFull = SUCCEEDED(SHQueryRecycleBinW(nullptr, &rbi)) && rbi.i64NumItems > 0;
        }
        mix((unsigned long long)g_rbCacheFull);
    }
    // 文件夹门户：源目录内容变化也要触发重新同步（新增/删除/改名实时反映到桌面格子里）
    for (const auto& fn : m_fences) {
        if (fn.portalPath.empty()) continue;
        std::wstring dir = fn.portalView.empty() ? fn.portalPath : fn.portalView;
        mix((unsigned long long)scan(dir, false));
    }
    return h;
}

void DesktopIcons::SyncCheck()
{
    if (m_style == 0) {
        for (const auto& it : m_items) if (it.dragging) return;
    }
    if (m_mqActive) return;
    // 鼠标按住（选择 / 框选 / 拖动 / 右键菜单）期间不做桌面重建，优先保证 Explorer 选择流畅
    if ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) || (GetAsyncKeyState(VK_RBUTTON) & 0x8000)) return;
    const unsigned long long sig = CalcDeskSig();
    if (sig == m_deskSig) {
        m_pendingSig = 0;
        return;
    }
    const DWORD now = GetTickCount();
    // 稳定签名确认：复制大文件期间大小/修改时间会持续变化，只有签名连续稳定 280ms 才真正刷新，
    // 尽快把新文件收进自绘层（减少 explorer 原生图标抢鼠标的空窗），又避免大文件写入时刷新风暴
    if (sig != m_pendingSig) {
        m_pendingSig = sig;
        m_pendingSigTick = now;
        return;
    }
    if (now - m_pendingSigTick < 280) return;
    m_pendingSig = 0;
    m_deskSig = sig;
    // 轻量增量重建：枚举+布局同步完成，图标纹理交给主循环逐帧补，避免按 Delete/新建时卡一拍
    if (m_dev) RefreshBegin(m_dev, m_screenW, m_screenH);
}

void DesktopIcons::ShowItemMenu(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, Tr(L"打开", L"Open"));

    HMENU sub = CreatePopupMenu();
    for (int i = 0; i < (int)m_fences.size(); ++i) {
        const UINT flags = MF_STRING | ((i == m_items[idx].group) ? MF_CHECKED : 0);
        AppendMenuW(sub, flags, 100 + i, m_fences[i].name.c_str());
    }
    AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)sub, Tr(L"移动到分类", L"Move to Category"));

    POINT pt = {};
    GetCursorPos(&pt);
    const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0,
                                        GetForegroundWindow(), nullptr);
    if (cmd == 1) {
        Launch(idx);
    } else if (cmd >= 100) {
        MoveItemToGroup(idx, cmd - 100);
        SaveMap();
    }
    DestroyMenu(m);
}

// 把一组文件路径写入剪贴板，格式与资源管理器「复制 / 剪切」对齐：
//   · CF_HDROP（路径列表）：Ctrl+V / 其它程序读文件列表
//   · Preferred DropEffect：1=复制 2=剪切
//   · Shell IDList Array（CIDA：cidl=项数 + 偏移表 cidl+1 项 + 父文件夹 PIDL + 各项 child PIDL）：explorer 的粘贴命令
//     （桌面空白右键「粘贴」、资源管理器「粘贴」）只认这个格式——只写 CF_HDROP 时
//     菜单里的「粘贴」能显示，点了却没反应（实测 Win11 25H2 自绘桌面覆盖层下）
// 数据全部是 GMEM_MOVEABLE 交给系统（SetClipboardData 成功后归系统所有），
// 所以写剪贴板的短命子进程退出后内容依然有效。
bool DesktopClipboardWritePaths(const std::vector<std::wstring>& paths, bool cut)
{
    if (paths.empty()) return false;
    if (!OpenClipboard(nullptr)) return false;
    EmptyClipboard();

    // 1) CF_HDROP
    size_t bytes = sizeof(DROPFILES);
    for (const auto& p : paths) bytes += (p.size() + 1) * sizeof(wchar_t);
    bytes += sizeof(wchar_t);   // 列表结尾额外的 \0
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        DROPFILES* df = (DROPFILES*)GlobalLock(hg);
        if (df) {
            ZeroMemory(df, sizeof(DROPFILES));
            df->pFiles = sizeof(DROPFILES);
            df->fWide = TRUE;
            wchar_t* dst = (wchar_t*)((BYTE*)df + df->pFiles);
            for (const auto& p : paths) {
                memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
                dst += p.size() + 1;
            }
            *dst = 0;
            GlobalUnlock(hg);
            if (!SetClipboardData(CF_HDROP, hg)) GlobalFree(hg);
        } else {
            GlobalFree(hg);
        }
    }

    // 1b) CF_UNICODETEXT：文件名文字（每行一个）。在文本框 / 聊天框里粘贴时能贴出被复制图标的名称文字
    {
        std::wstring names;
        for (size_t i = 0; i < paths.size(); ++i) {
            const size_t slash = paths[i].find_last_of(L"\\/");
            const std::wstring nm = (slash == std::wstring::npos) ? paths[i] : paths[i].substr(slash + 1);
            if (!names.empty()) names += L"\r\n";
            names += nm;
        }
        const size_t tbytes = (names.size() + 1) * sizeof(wchar_t);
        HGLOBAL ht = GlobalAlloc(GMEM_MOVEABLE, tbytes);
        if (ht) {
            void* p = GlobalLock(ht);
            if (p) {
                memcpy(p, names.c_str(), tbytes);
                GlobalUnlock(ht);
                if (!SetClipboardData(CF_UNICODETEXT, ht)) GlobalFree(ht);
            } else {
                GlobalFree(ht);
            }
        }
    }

    // 2) Preferred DropEffect
    const UINT cfEffect = RegisterClipboardFormatW(L"Preferred DropEffect");
    HGLOBAL he = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (he) {
        DWORD* e = (DWORD*)GlobalLock(he);
        if (e) {
            *e = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
            GlobalUnlock(he);
            if (!SetClipboardData(cfEffect, he)) GlobalFree(he);
        } else {
            GlobalFree(he);
        }
    }

    // 3) Shell IDList Array（CIDA）：explorer 粘贴命令靠它解析「从哪个文件夹、复制了哪些项」。
    //    CIDA 规范：cidl = 项数（不含父文件夹）；aoffset 共 cidl+1 个：
    //      aoffset[0]       → 父文件夹完整 PIDL（空 PIDL={0,0} 表示桌面根，此时各项给完整绝对 PIDL）
    //      aoffset[1..cidl] → 各项相对父文件夹的 child PIDL（以 2 字节 0 结尾）
    //    以前写的是「每项最后一级 child PIDL」、没有父文件夹那一项，cidl 却填了项数：
    //    explorer 会把 aoffset[0] 当父文件夹、再按 aoffset[1..cidl] 读满 cidl 项 → 读表越界拿到垃圾
    //    PIDL 去 ILCombine/ILIsChild 解引用 → windows.storage.dll 0xc0000005（ILCombine+0x57 /
    //    ILIsChild+0x7），explorer.exe 崩溃、桌面重启（用户看到的「桌面崩了」）。
    std::vector<std::vector<std::vector<BYTE>>> segsAll;   // 每项：绝对 PIDL 拆成 ItemID 段
    for (const auto& p : paths) {
        PIDLIST_ABSOLUTE pidl = PidlOfPath(p);
        if (!pidl) continue;
        const BYTE* b = (const BYTE*)pidl;
        std::vector<std::vector<BYTE>> segs;
        size_t off = 0;
        for (int g = 0; g < 8192; ++g) {
            const USHORT cb = *(const USHORT*)(b + off);
            if (cb == 0) break;
            segs.emplace_back(b + off, b + off + cb);
            off += cb;
        }
        CoTaskMemFree(pidl);
        if (!segs.empty()) segsAll.push_back(std::move(segs));
    }
    if (!segsAll.empty()) {
        // 所有项的公共前缀段 = 父文件夹 PIDL（至少给每项留最后 1 段）；没有公共前缀 → 桌面根（空 PIDL）
        size_t common = segsAll[0].size() - 1;
        for (const auto& s : segsAll) {
            size_t c = 0;
            while (c < common && c + 1 < s.size() && s[c] == segsAll[0][c]) ++c;
            common = c;
        }
        auto join = [](const std::vector<std::vector<BYTE>>& segs, size_t from, size_t to) {
            std::vector<BYTE> out;
            for (size_t i = from; i < to; ++i) out.insert(out.end(), segs[i].begin(), segs[i].end());
            out.push_back(0);
            out.push_back(0);   // PIDL 结尾的 2 字节 0 终止符
            return out;
        };
        std::vector<std::vector<BYTE>> entries;   // [0]=父文件夹，[1..]=各项
        if (common == 0) {
            entries.push_back(std::vector<BYTE>{0, 0});
            for (const auto& s : segsAll) entries.push_back(join(s, 0, s.size()));
        } else {
            entries.push_back(join(segsAll[0], 0, common));
            for (const auto& s : segsAll) entries.push_back(join(s, common, s.size()));
        }
        const DWORD cidl = (DWORD)(entries.size() - 1);   // 项数，不含父文件夹
        const size_t nent = entries.size();               // aoffset 数量 = cidl + 1
        size_t total = 4 + 4 * nent;
        for (const auto& e : entries) total += e.size();
        HGLOBAL hc = GlobalAlloc(GMEM_MOVEABLE, total);
        if (hc) {
            BYTE* d = (BYTE*)GlobalLock(hc);
            if (d) {
                memcpy(d, &cidl, 4);
                size_t cur = 4 + 4 * nent;
                for (size_t i = 0; i < nent; ++i) {
                    const DWORD o = (DWORD)cur;      // 相对 CIDA 起点的偏移
                    memcpy(d + 4 + 4 * i, &o, 4);
                    memcpy(d + cur, entries[i].data(), entries[i].size());
                    cur += entries[i].size();
                }
                GlobalUnlock(hc);
                if (!SetClipboardData(RegisterClipboardFormatW(L"Shell IDList Array"), hc)) GlobalFree(hc);
            } else {
                GlobalFree(hc);
            }
        }
    }

    CloseClipboard();
    return true;
}

// 右键系统菜单跑在「短命子进程」里（--icon-menu，由 ShowShellMenu 拉起）：
// Win10 上一些老式 shell 扩展会在 IContextMenu 的 QueryContextMenu / TrackPopupMenu / InvokeCommand 里直接崩，
// 以前菜单跑在主进程的后台线程里，一崩就连带整个桌面一起没了（图标回落成 explorer 原样，用户看到的就是“桌面崩了”）。
// 放到子进程后：即使某个扩展崩了也只带走这个一次性菜单进程，桌面本体/整理框/小组件不受影响，下次右键照常可用；
// 崩溃码 + 出错模块记进 wallpaper_log.txt。
namespace {
struct IconPopupState { bool prevDown; DWORD startTick; };
struct IconPopupHitCtx { DWORD pid; POINT pt; bool inside; };

// 菜单宿主窗口的数据：定时关闭状态 + shell 扩展（IContextMenu2/3）回调指针。
// 许多 shell 扩展（尤其 Win10 上的旧扩展）在构建子菜单/画自绘项时依赖宿主窗口把
// WM_INITMENUPOPUP / WM_DRAWITEM / WM_MEASUREITEM / WM_MENUSELECT 转发给 IContextMenu2/3::HandleMenuMsg，
// 不转发轻则子菜单空白，重则扩展内部状态错乱崩溃。
struct IconMenuHostData {
    IconPopupState popup;
    IContextMenu2* cm2;
    IContextMenu3* cm3;
};

// 追加一行诊断日志到 exe 同目录 wallpaper_log.txt（子进程也写同一个文件）
static void MenuDbg(const char* fmt, ...)
{
    wchar_t path[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    for (int i = (int)wcslen(path) - 1; i > 0; --i) if (path[i] == L'\\') { path[i + 1] = 0; break; }
    wcscat_s(path, L"wallpaper_log.txt");
    FILE* f = nullptr;
    for (int t = 0; t < 4 && !f; ++t) {
        f = _wfopen(path, L"ab");
        if (!f) Sleep(10);
    }
    if (!f) return;
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

BOOL CALLBACK IconPopupHitProc(HWND w, LPARAM lp)
{
    IconPopupHitCtx* c = (IconPopupHitCtx*)lp;
    wchar_t cls[32] = {};
    GetClassNameW(w, cls, 32);
    if (wcscmp(cls, L"#32768") != 0) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != c->pid) return TRUE;
    RECT r;
    if (IsWindowVisible(w) && GetWindowRect(w, &r) && PtInRect(&r, c->pt)) {
        c->inside = true;
        return FALSE;
    }
    return TRUE;
}

LRESULT CALLBACK IconPopupHostProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    IconMenuHostData* d = (IconMenuHostData*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_TIMER) {
        if (d) {
            const bool down = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) ||
                              ((GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0);
            if (down && !d->popup.prevDown && GetTickCount() - d->popup.startTick > 300) {
                POINT cur = {};
                GetCursorPos(&cur);
                IconPopupHitCtx c = { GetCurrentProcessId(), cur, false };
                EnumWindows(IconPopupHitProc, (LPARAM)&c);
                if (!c.inside) EndMenu();
            }
            d->popup.prevDown = down;
        }
        return 0;
    }
    // 把 shell 扩展关心的菜单消息转给它自己的 IContextMenu3 / IContextMenu2 实现
    if (d && (msg == WM_INITMENUPOPUP || msg == WM_DRAWITEM || msg == WM_MEASUREITEM ||
              msg == WM_MENUSELECT)) {
        LRESULT res = 0;
        if (d->cm3) {
            if (SUCCEEDED(d->cm3->HandleMenuMsg2(msg, wp, lp, &res))) return res;
        } else if (d->cm2 && msg != WM_MENUSELECT) {
            if (SUCCEEDED(d->cm2->HandleMenuMsg(msg, wp, lp))) return 0;
        }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

HWND CreateIconPopupHost()
{
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc = {};
        wc.cbSize        = sizeof(wc);
        wc.lpfnWndProc   = IconPopupHostProc;
        wc.hInstance     = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"WallMotionIconMenuHost";
        RegisterClassExW(&wc);
    });
    // 透明（alpha=0）+ 可见：隐藏窗口无法真正拿到前台焦点，键盘（Esc / 方向键 / Enter）会收不到；
    // 全透明分层窗口点击可穿透，不会挡住桌面
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"WallMotionIconMenuHost", L"", WS_POPUP,
                             0, 0, 2, 2, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (h) {
        SetLayeredWindowAttributes(h, 0, 0, LWA_ALPHA);
        ShowWindow(h, SW_SHOWNOACTIVATE);
    }
    return h;
}

// 把要「剪切 / 复制」的文件路径写进剪贴板（CF_HDROP + Preferred DropEffect + Shell IDList Array），
// 与 Windows 资源管理器互通（桌面 / 文件夹窗口里粘贴都能直接粘贴，剪切 = 移动）。
// 不依赖 shell 内置剪切/复制命令的状态（有些机器上这两项会被 shell 置灰）。
static void MenuWritePathsToClipboard(const std::vector<std::wstring>& paths, bool cut)
{
    DesktopClipboardWritePaths(paths, cut);
}

// 在 shell 原生菜单里找到「剪切」「复制」两项并强制启用：
// 优先用 GetCommandString(GCS_VERBW) 取规范动词（cut / copy，跨语言最稳），
// 拿不到动词时退回按菜单文字判断（排除「复制文件地址」「复制路径」这类同名项）。
// shell 内置的这两项在部分环境下会显示成灰色不可点，所以这里统一清掉禁用状态，
// 点击后由我们自己的剪贴板逻辑执行（见 RunIconMenu）。
// 返回找到的菜单文字（用于需要自行插入时的定位），找不到则对应 id 为 0。
static void PrepareCutCopyItems(IContextMenu* cm, HMENU m, UINT& cutCmd, UINT& copyCmd, bool& hasCut, bool& hasCopy)
{
    cutCmd = 0;
    copyCmd = 0;
    hasCut = hasCopy = false;
    const int n = GetMenuItemCount(m);
    for (int i = 0; i < n; ++i) {
        MENUITEMINFOW mi = {};
        mi.cbSize = sizeof(mi);
        wchar_t txt[128] = {};
        mi.fMask = MIIM_STRING | MIIM_ID | MIIM_FTYPE | MIIM_SUBMENU;
        mi.dwTypeData = txt;
        mi.cch = 127;
        if (!GetMenuItemInfoW(m, i, TRUE, &mi)) continue;
        if (mi.fType & (MFT_SEPARATOR | MFT_OWNERDRAW)) continue;
        // 子菜单（发送到 / 打开方式 / 共享…）不是可执行命令，别拿它的 id 去问 shell 要动词：
        // 部分 Win10 旧版 shell 扩展的 GetCommandString 对子菜单 id 会越界读取直接崩
        if (mi.hSubMenu) continue;
        const UINT id = mi.wID;
        if (id == 0 || id >= 0x5E00) continue;   // 0x5E00+ 是我们自己插入的项
        wchar_t verb[256] = {};
        std::wstring v;
        if (SUCCEEDED(cm->GetCommandString((UINT_PTR)(id - 1), GCS_VERBW, nullptr, (LPSTR)verb, 255)) && verb[0])
            v = verb;
        bool isCut = false, isCopy = false;
        if (!v.empty()) {
            isCut  = _wcsicmp(v.c_str(), L"cut") == 0;
            isCopy = _wcsicmp(v.c_str(), L"copy") == 0;
        } else {
            isCut  = wcsstr(txt, L"剪切") || wcsstr(txt, L"Cu&t") || _wcsicmp(txt, L"Cut") == 0;
            isCopy = ((wcsstr(txt, L"复制") && !wcsstr(txt, L"地址") && !wcsstr(txt, L"路径")) ||
                      wcsstr(txt, L"&Copy") || wcsstr(txt, L"Co&py") || _wcsicmp(txt, L"Copy") == 0);
        }
        if (isCut && !hasCut)  { hasCut = true;  cutCmd = id; }
        if (isCopy && !hasCopy) { hasCopy = true; copyCmd = id; }
    }
    if (hasCut)  EnableMenuItem(m, cutCmd,  MF_ENABLED | MF_BYCOMMAND);
    if (hasCopy) EnableMenuItem(m, copyCmd, MF_ENABLED | MF_BYCOMMAND);
}

// 菜单项标题归一化：去掉助记符 &、空白（含全角空格）转小写，并去掉末尾快捷键括注（如「复制(c)」）
static std::wstring CleanMenuTitle(const wchar_t* raw)
{
    std::wstring s;
    for (const wchar_t* q = raw; q && *q; ++q) {
        const wchar_t c = *q;
        if (c == L'&' || c == L' ' || c == L'\t' || c == 0x3000) continue;
        s.push_back((wchar_t)towlower(c));
    }
    const size_t n = s.size();
    if (n >= 3 && (s[n - 1] == L')' || s[n - 1] == L'）')) {
        size_t p = n - 1;
        while (p > 0 && s[p] != L'(' && s[p] != L'（') --p;
        if ((s[p] == L'(' || s[p] == L'（') && n - p <= 8) s.resize(p);
    }
    return s;
}

static bool MenuTitleIsCut(const std::wstring& t)
{
    return t == L"剪切" || t == L"剪下" || t == L"cut" || t.find(L"剪切") == 0;
}

static bool MenuTitleIsCopy(const std::wstring& t)
{
    if (t.empty()) return false;
    if (t.find(L"地址") != std::wstring::npos || t.find(L"路径") != std::wstring::npos ||
        t.find(L"位置") != std::wstring::npos || t.find(L"链接") != std::wstring::npos ||
        t.find(L"快捷方式") != std::wstring::npos || t.find(L"link") != std::wstring::npos)
        return false;
    return t == L"复制" || t == L"copy" || t.find(L"复制") == 0 || t.find(L"拷贝") == 0 ||
           t == L"copi" || t.find(L"copy") == 0;
}

// 在 shell 菜单里按规范动词（跨语言最稳）或菜单文字找一项命令 id；找不到返回 0
static UINT FindShellCommandId(IContextMenu* cm, HMENU m, const wchar_t* verbW, const wchar_t* zh, const wchar_t* en)
{
    if (!cm || !m) return 0;
    const int n = GetMenuItemCount(m);
    for (int i = 0; i < n; ++i) {
        MENUITEMINFOW mi = {};
        mi.cbSize = sizeof(mi);
        wchar_t txt[128] = {};
        mi.fMask = MIIM_STRING | MIIM_ID | MIIM_FTYPE | MIIM_SUBMENU;
        mi.dwTypeData = txt;
        mi.cch = 127;
        if (!GetMenuItemInfoW(m, i, TRUE, &mi)) continue;
        if (mi.fType & (MFT_SEPARATOR | MFT_OWNERDRAW)) continue;
        if (mi.hSubMenu) continue;               // 子菜单项不调 GetCommandString（见 PrepareCutCopyItems 注释）
        const UINT id = mi.wID;
        if (id == 0 || id >= 0x5E00) continue;   // 0x5E00+ 是我们自己插入的项
        wchar_t verb[256] = {};
        if (SUCCEEDED(cm->GetCommandString((UINT_PTR)(id - 1), GCS_VERBW, nullptr, (LPSTR)verb, 255)) && verb[0]) {
            std::wstring v(verb);
            const size_t semi = v.find(L';');      // 复合动词如 "rename;linkname" 取第一段
            if (semi != std::wstring::npos) v.resize(semi);
            if (verbW && _wcsicmp(v.c_str(), verbW) == 0) return id;
            continue;   // 有规范动词但不是目标：别被同名中文文本误判（如「复制文件地址」「打开文件位置」）
        }
        if ((zh && wcsstr(txt, zh)) || (en && wcsstr(txt, en))) return id;
    }
    return 0;
}

// 子进程里的菜单崩溃兜底：把异常码、出错地址和所属模块 + 偏移写进日志，然后让这个一次性进程正常结束
static void AppendCrashInfo(const char* what, EXCEPTION_POINTERS* ep)
{
    char buf[640];
    const DWORD code = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionCode : 0;
    const void* addr = (ep && ep->ExceptionRecord) ? ep->ExceptionRecord->ExceptionAddress : nullptr;
    wchar_t mod[MAX_PATH] = L"?";
    ULONGLONG off = 0;
    HMODULE hm = nullptr;
    if (addr && GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                   GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   (LPCWSTR)addr, &hm) && hm) {
        GetModuleFileNameW(hm, mod, MAX_PATH);
        off = (ULONGLONG)((const BYTE*)addr - (const BYTE*)hm);
    }
    char modA[MAX_PATH * 2] = "";
    WideCharToMultiByte(CP_UTF8, 0, mod, -1, modA, (int)sizeof(modA) - 1, nullptr, nullptr);
    sprintf_s(buf, sizeof(buf), "%s code=0x%08lX at %p module=%s+0x%llX",
              what, (unsigned long)code, addr, modA, off);
    MenuDbg("%s", buf);
}

static LONG WINAPI IconMenuCrashFilter(EXCEPTION_POINTERS* ep)
{
    AppendCrashInfo("icon menu child crashed:", ep);
    return EXCEPTION_EXECUTE_HANDLER;      // 结束这个菜单子进程，桌面本体不受影响
}

// 构建菜单 → 挂好回调 → TrackPopupMenu → 执行命令。host 窗口先建好再传给 GetUIObjectOf / InvokeCommand：
// shell 扩展（Win10 上尤其多）拿到 nullptr 宿主窗口时没有兜底，某些扩展会直接解引用崩溃。
static bool RunIconMenu(const std::vector<std::wstring>& paths, int itemIdx, HWND notify,
                        POINT pt, bool extended)
{
    if (paths.empty()) return false;
    // 必须先把本线程初始化成 STA + OLE：shell 的 IContextMenu 内部（标准命令 / 发送到 / 共享 / 扩展）靠 COM 对象干活，
    // 没初始化 COM 时 QueryContextMenu 只会给出残缺的几项（实测 31 项掉成 10 项），子菜单也弹不出来
    const HRESULT hOle = OleInitialize(nullptr);
    bool coOk = SUCCEEDED(hOle);
    if (!coOk) coOk = SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE));
    HWND host = CreateIconPopupHost();
    if (!host) { MenuDbg("icon menu: CreateIconPopupHost failed"); return false; }

    // 收集 PIDL。只有同一父文件夹下的多项才能合成一个「多选菜单」——原版桌面右键多选时，
    // 「打开 / 删除 / 剪切 / 复制 / 属性」对整个选区生效；这里对齐同样的语义。
    std::vector<PIDLIST_ABSOLUTE> pidls;
    for (const auto& p : paths) {
        if (PIDLIST_ABSOLUTE d = PidlOfPath(p)) pidls.push_back(d);
    }
    IShellFolder* parent = nullptr;
    std::vector<PCUITEMID_CHILD> children;
    if (!pidls.empty()) {
        PIDLIST_ABSOLUTE parentPidl = ILClone(pidls[0]);
        bool sameParent = parentPidl != nullptr;
        if (parentPidl) {
            ILRemoveLastID(parentPidl);
            for (size_t k = 1; k < pidls.size() && sameParent; ++k) {
                PIDLIST_ABSOLUTE pk = ILClone(pidls[k]);
                bool eq = false;
                if (pk) {
                    ILRemoveLastID(pk);
                    eq = ILIsEqual(parentPidl, pk) != FALSE;
                    CoTaskMemFree(pk);
                }
                if (!eq) sameParent = false;
            }
            CoTaskMemFree(parentPidl);
        }
        PCUITEMID_CHILD c0 = nullptr;
        if (SUCCEEDED(SHBindToParent(pidls[0], IID_IShellFolder, (void**)&parent, &c0)) && parent && c0) {
            children.push_back(c0);
            if (sameParent) {
                for (size_t k = 1; k < pidls.size(); ++k) children.push_back(ILFindLastID(pidls[k]));
            }
        } else if (parent) {
            parent->Release();
            parent = nullptr;
            children.clear();
        }
    }
    // 桌面图标可能同时来自「当前用户桌面」和「公共桌面」两个物理目录：物理 PIDL 的父目录不同，
    // 直接按第一个路径的父目录建菜单只会带上第一个文件（压缩 / 删除只作用于一个）。
    // 改用虚拟桌面根文件夹，按桌面显示名解析每个文件，让整组选中项挂在同一个父目录下。
    std::vector<PIDLIST_RELATIVE> deskParsed;
    if (parent && paths.size() > 1 && children.size() < pidls.size()) {
        IShellFolder* desk = nullptr;
        if (SUCCEEDED(SHGetDesktopFolder(&desk)) && desk) {
            std::vector<PCUITEMID_CHILD> deskChildren;
            bool allOk = true;
            for (const auto& p : paths) {
                if (IsNamespacePath(p)) { allOk = false; break; }
                const wchar_t* fn = PathFindFileNameW(p.c_str());
                if (!fn || !*fn) { allOk = false; break; }
                PIDLIST_RELATIVE ch = nullptr;
                DWORD eaten = 0, attr = 0;
                std::wstring name(fn);
                if (FAILED(desk->ParseDisplayName(nullptr, nullptr, &name[0], &eaten, &ch, &attr)) || !ch) {
                    allOk = false; break;
                }
                deskParsed.push_back(ch);
                deskChildren.push_back(ch);
            }
            if (allOk && deskChildren.size() == paths.size()) {
                parent->Release();
                parent = desk;
                desk = nullptr;      // 所有权转给 parent
                children = deskChildren;
            } else {
                for (auto* ch : deskParsed) if (ch) CoTaskMemFree(ch);
                deskParsed.clear();
            }
            if (desk) desk->Release();
        }
    }
    IContextMenu* cm = nullptr;
    if (parent && !children.empty()) {
        if (FAILED(parent->GetUIObjectOf(host, (UINT)children.size(), children.data(),
                                         IID_IContextMenu, nullptr, (void**)&cm)))
            cm = nullptr;
    }
    if (!cm) MenuDbg("icon menu: GetUIObjectOf failed (paths=%d children=%d)", (int)paths.size(), (int)children.size());

    IconMenuHostData hd = {};
    if (cm) {
        if (FAILED(cm->QueryInterface(IID_IContextMenu3, (void**)&hd.cm3))) hd.cm3 = nullptr;
        if (!hd.cm3 && FAILED(cm->QueryInterface(IID_IContextMenu2, (void**)&hd.cm2))) hd.cm2 = nullptr;
    }

    HMENU m = CreatePopupMenu();
    if (cm && m && SUCCEEDED(cm->QueryContextMenu(m, 0, 1, 0x7FFF, CMF_NORMAL | (extended ? CMF_EXTENDEDVERBS : 0)))) {
        std::vector<std::wstring> fsPaths;
        for (const auto& p : paths) if (!IsNamespacePath(p)) fsPaths.push_back(p);

        // 剪切 / 复制：强制启用并走我们自己的剪贴板写入（鼠标右键那两项被 shell 置灰时也能用），对整组选区生效
        UINT cutCmd = 0, copyCmd = 0;
        bool hasCut = false, hasCopy = false;
        if (!fsPaths.empty()) PrepareCutCopyItems(cm, m, cutCmd, copyCmd, hasCut, hasCopy);
        MenuDbg("icon menu cutcopy: cutCmd=%u copyCmd=%u hasCut=%d hasCopy=%d fs=%d",
                cutCmd, copyCmd, hasCut ? 1 : 0, hasCopy ? 1 : 0, (int)fsPaths.size());
        // 极少数环境里 shell 菜单根本没有这两项：给真实文件系统项补上，位置放在「创建快捷方式 / 属性」前
        if (!fsPaths.empty() && (!hasCut || !hasCopy)) {
            const UINT kMyCut = 0x5E10, kMyCopy = 0x5E11;
            int insertAt = GetMenuItemCount(m);
            for (int i = 0; i < GetMenuItemCount(m); ++i) {
                MENUITEMINFOW mi = {}; mi.cbSize = sizeof(mi);
                wchar_t t[128] = {};
                mi.fMask = MIIM_STRING | MIIM_FTYPE; mi.dwTypeData = t; mi.cch = 127;
                if (!GetMenuItemInfoW(m, i, TRUE, &mi)) continue;
                if (mi.fType & (MFT_SEPARATOR | MFT_OWNERDRAW)) continue;
                if (wcsstr(t, L"创建快捷方式") || wcsstr(t, L"Create &shortcut") || wcsstr(t, L"属性") || wcsstr(t, L"Propert")) {
                    insertAt = i;
                    break;
                }
            }
            auto ins = [&](UINT id, const wchar_t* text) {
                MENUITEMINFOW mii = {};
                mii.cbSize = sizeof(mii);
                mii.fMask = MIIM_ID | MIIM_STRING | MIIM_FTYPE | MIIM_STATE;
                mii.fType = MFT_STRING;
                mii.fState = MFS_ENABLED;
                mii.wID = id;
                mii.dwTypeData = (LPWSTR)text;
                InsertMenuItemW(m, insertAt++, TRUE, &mii);
            };
            if (!hasCut)  { ins(kMyCut,  L"剪切(&T)"); cutCmd = kMyCut; }
            if (!hasCopy) { ins(kMyCopy, L"复制(&C)"); copyCmd = kMyCopy; }
        }

        // 「属性」：单个文件系统项走 SHObjectProperties（快捷方式稳定弹框），其余交给 shell 自己调
        const UINT propCmd = FindShellCommandId(cm, m, L"properties", L"属性", L"Propert");
        // 「重命名」：只对单选的文件系统项有效
        const bool singleItem = paths.size() == 1 && children.size() == 1;
        const UINT renameCmd = singleItem ? FindShellCommandId(cm, m, L"rename", L"重命名", L"Rena") : 0;

        hd.popup.prevDown = false;
        hd.popup.startTick = GetTickCount();
        {
            char lb[128];
            sprintf_s(lb, sizeof(lb), "icon menu: paths=%d items=%d cm3=%d", (int)paths.size(), GetMenuItemCount(m), hd.cm3 ? 1 : 0);
            MenuDbg("%s", lb);
        }
        SetWindowLongPtrW(host, GWLP_USERDATA, (LONG_PTR)&hd);
        SetForegroundWindow(host);
        SetFocus(host);
        SetTimer(host, 1, 40, nullptr);
        const UINT cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, host, nullptr);
        KillTimer(host, 1);
        PostMessageW(host, WM_NULL, 0, 0);
        if (cmd > 0) {
            bool handled = false;
            wchar_t cmdTxt[128] = {};
            GetMenuStringW(m, cmd, cmdTxt, 128, MF_BYCOMMAND);
            // 菜单项标题兜底判定「剪切 / 复制」：有些环境里 shell 的规范动词取不到或不规范，
            // PrepareCutCopyItems 认不出这两项，之前会落到 shell 自己的 InvokeCommand —— 那是延迟渲染的
            // OLE 剪贴板，菜单子进程一退出数据就没了（表现：点了「复制」，粘贴什么都没出来）。
            const std::wstring pickTitle = CleanMenuTitle(cmdTxt);
            const bool pickIsCut  = MenuTitleIsCut(pickTitle);
            const bool pickIsCopy = !pickIsCut && MenuTitleIsCopy(pickTitle);
            // 回收站右键「清空回收站」：交给主进程自己确认 + SHEmptyRecycleBinW + 立刻同步回收站图标。
            // 子进程里 cm->InvokeCommand 走 shell 自己的清空命令在本环境里弹不出确认/执行完就随宿主一起退出 → 点了没反应。
            {
                // shell 返回的菜单文案夹着不可见字符（实测是「清空 + 两个 U+200B + 回收站」），
                // 先滤掉空白 / 零宽 / 控制字符再比较，否则 wcsstr(L"清空回收站") 永远匹配不上
                std::wstring clean;
                for (const wchar_t* q = cmdTxt; *q; ++q) {
                    const wchar_t c = *q;
                    if (c == L'&' || c <= 0x20 || (c >= 0x200B && c <= 0x200F) || c == 0xFEFF || c == 0x00AD || c == 0x2060) continue;
                    clean.push_back((wchar_t)towlower(c));
                }
                bool isRecycle = false;
                for (const auto& p : paths) if (IsRecycleBinPath(p)) isRecycle = true;
                const bool emptyMatch = isRecycle &&
                    (clean.find(L"清空回收站") != std::wstring::npos || clean.find(L"emptyrecyclebin") != std::wstring::npos);
                {
                    char db[640];
                    char hex[128] = {};
                    int hn = 0;
                    for (int hi = 0; cmdTxt[hi] && hi < 10 && hn < 100; ++hi)
                        hn += sprintf_s(hex + hn, sizeof(hex) - hn, "%04X ", (unsigned)cmdTxt[hi]);
                    sprintf_s(db, sizeof(db), "icon menu pick: cmd=%u text(hex)=%s isRecycle=%d match=%d notify=%p dry=%d cutCmd=%u copyCmd=%u pickCut=%d pickCopy=%d",
                              cmd, hex, isRecycle ? 1 : 0, emptyMatch ? 1 : 0, (void*)notify,
                              GetEnvironmentVariableW(L"WALL_MENU_DRYRUN", nullptr, 0) > 0 ? 1 : 0,
                              cutCmd, copyCmd, pickIsCut ? 1 : 0, pickIsCopy ? 1 : 0);
                    MenuDbg("%s", db);
                }
                const bool testMode = GetEnvironmentVariableW(L"WALL_MENU_DRYRUN", nullptr, 0) > 0;
                if (emptyMatch) {
                    handled = true;
                    if (notify && IsWindow(notify)) {
                        // testMode：只跑到主进程弹确认框这一步（wParam=1 → 确认后不真清空），排查用
                        const BOOL posted = PostMessageW(notify, WM_APP + 85, testMode ? 1 : 0, 0);
                        char pb[128];
                        sprintf_s(pb, sizeof(pb), "icon menu pick: post WM_APP+85(test=%d) -> %d err=%lu",
                                  testMode ? 1 : 0, posted ? 1 : 0, posted ? 0UL : (unsigned long)GetLastError());
                        MenuDbg("%s", pb);
                    } else {
                        MenuDbg("icon menu pick: notify hwnd %p invalid", (void*)notify);
                    }
                } else if (testMode) {
                    handled = true;   // 只观察不执行（排查用）
                }
            }
            if (!fsPaths.empty() && ((cutCmd && cmd == cutCmd) || pickIsCut)) {
                const bool ok = DesktopClipboardWritePaths(fsPaths, true);
                MenuDbg("icon menu cut: wrote=%d items=%d", ok ? 1 : 0, (int)fsPaths.size());
                handled = true;
            } else if (!fsPaths.empty() && ((copyCmd && cmd == copyCmd) || pickIsCopy)) {
                const bool ok = DesktopClipboardWritePaths(fsPaths, false);
                MenuDbg("icon menu copy: wrote=%d items=%d", ok ? 1 : 0, (int)fsPaths.size());
                handled = true;
            } else if (renameCmd && cmd == renameCmd) {
                // 自绘桌面模式下 explorer 的图标列表被隐藏，shell 的「重命名」弹不出输入框：
                // 通知主进程弹它自己的内联重命名框（Enter 确定 / Esc 取消，体验同原版桌面）
                handled = true;
                if (itemIdx >= 0 && notify && IsWindow(notify))
                    PostMessageW(notify, WM_APP + 84, (WPARAM)itemIdx, 0);
            } else if (propCmd && cmd == propCmd) {
                handled = true;
                if (children.size() == 1 && !IsNamespacePath(paths[0])) {
                    SHObjectProperties(nullptr, SHOP_FILEPATH, paths[0].c_str(), nullptr);
                } else {
                    CMINVOKECOMMANDINFOEX ci = {};
                    ci.cbSize = sizeof(ci);
                    ci.hwnd   = host;
                    ci.lpVerb = MAKEINTRESOURCEA(cmd - 1);
                    ci.nShow  = SW_SHOWNORMAL;
                    ci.fMask  = CMIC_MASK_UNICODE;
                    ci.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
                    cm->InvokeCommand((LPCMINVOKECOMMANDINFO)&ci);
                }
            }
            if (!handled) {
                CMINVOKECOMMANDINFOEX ci = {};
                ci.cbSize = sizeof(ci);
                ci.hwnd   = host;
                ci.lpVerb = MAKEINTRESOURCEA(cmd - 1);
                ci.nShow  = SW_SHOWNORMAL;
                ci.fMask  = CMIC_MASK_UNICODE;
                ci.lpVerbW = MAKEINTRESOURCEW(cmd - 1);
                cm->InvokeCommand((LPCMINVOKECOMMANDINFO)&ci);
            }
        }
        // 宿主窗口要活到 InvokeCommand 返回之后：属性框 / 确认框 / 打开方式等对话框常以它为 owner
        SetWindowLongPtrW(host, GWLP_USERDATA, 0);
    }
    if (m) DestroyMenu(m);
    if (hd.cm3) hd.cm3->Release();
    if (hd.cm2) hd.cm2->Release();
    if (cm) cm->Release();
    if (parent) parent->Release();
    for (PIDLIST_RELATIVE ch : deskParsed) if (ch) CoTaskMemFree(ch);
    for (PIDLIST_ABSOLUTE d : pidls) if (d) CoTaskMemFree(d);
    DestroyWindow(host);
    if (coOk) { if (SUCCEEDED(hOle)) OleUninitialize(); else CoUninitialize(); }
    return true;
}

// 命令行参数引用（CommandLineToArgvW 规则）
static std::wstring QuoteArg(const std::wstring& s)
{
    std::wstring out = L"\"";
    size_t bs = 0;
    for (const wchar_t c : s) {
        if (c == L'\\') { ++bs; continue; }
        if (c == L'"') out.append(bs * 2 + 1, L'\\');
        else out.append(bs, L'\\');
        bs = 0;
        out.push_back(c);
    }
    out.append(bs * 2, L'\\');
    out.push_back(L'"');
    return out;
}

// 拉起 --icon-menu 子进程去弹菜单。父进程立即返回，不阻塞主循环。
static void LaunchIconMenu(const std::vector<std::wstring>& paths, int idx, HWND owner, POINT screenPt)
{
    if (paths.empty()) return;
    wchar_t exe[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, exe, MAX_PATH * 2);
    const bool extended = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    wchar_t head[512] = {};
    swprintf(head, 512, L"\"%ls\" --icon-menu %lu %llu %d %ld %ld %d --",
             exe, (unsigned long)GetCurrentProcessId(), (unsigned long long)(ULONG_PTR)owner,
             idx, (long)screenPt.x, (long)screenPt.y, extended ? 1 : 0);
    std::wstring cmd = head;
    for (const auto& p : paths) {
        std::wstring a = L" " + QuoteArg(p);
        if (cmd.size() + a.size() > 30000) break;     // 命令行上限 32767
        cmd += a;
    }
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    std::wstring cmdbuf = cmd;
    if (!CreateProcessW(exe, &cmdbuf[0], nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        char b[160];
        sprintf_s(b, sizeof(b), "icon menu: CreateProcess failed err=%lu", (unsigned long)GetLastError());
        MenuDbg("%s", b);
        return;
    }
    CloseHandle(pi.hThread);
    AllowSetForegroundWindow(pi.dwProcessId);   // 允许菜单子进程把宿主窗口设为前台（Esc / 方向键 / 回车才收得到）
    // 后台等子进程结束：崩溃退出把退出码记进日志（桌面本体不受影响）
    HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        HANDLE h = (HANDLE)p;
        WaitForSingleObject(h, 60000);
        DWORD code = 0;
        if (GetExitCodeProcess(h, &code) && code != 0 && code != STILL_ACTIVE) {
            char b[128];
            sprintf_s(b, sizeof(b), "icon menu child exited abnormally: exit=0x%08lX", (unsigned long)code);
            MenuDbg("%s", b);
        }
        CloseHandle(h);
        return 0;
    }, pi.hProcess, 0, nullptr);
    if (th) CloseHandle(th); else CloseHandle(pi.hProcess);
}
} // namespace

void DesktopIcons::ShowShellMenu(int idx, HWND owner)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    if (m_items[(size_t)idx].path.empty()) return;
    // 右键点在多选中的某一项上：整个菜单对整组选中项生效（打开 / 删除 / 剪切 / 复制 / 属性，与原版桌面一致）
    std::vector<std::wstring> paths;
    const DeskIcon& hit = m_items[(size_t)idx];
    if (hit.selected && SelectedCount() > 1) paths = SelectedPaths();
    if (paths.empty()) paths.push_back(hit.path);
    POINT pt = {};
    GetCursorPos(&pt);
    LaunchIconMenu(paths, idx, owner, pt);
}

void DesktopIcons::ShowShellMenuAt(int idx, HWND owner, POINT screenPt)
{
    if (idx < 0 || idx >= (int)m_items.size()) return;
    if (m_items[(size_t)idx].path.empty()) return;
    std::vector<std::wstring> paths;
    const DeskIcon& hit = m_items[(size_t)idx];
    if (hit.selected && SelectedCount() > 1) paths = SelectedPaths();
    if (paths.empty()) paths.push_back(hit.path);
    LaunchIconMenu(paths, idx, owner, screenPt);
}

// --icon-menu 子进程入口（主进程 wWinMain 在初始化任何桌面状态之前直接转入）
int DesktopIcons_RunMenuChild(const wchar_t*)
{
    SetUnhandledExceptionFilter(IconMenuCrashFilter);
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (!argv) return 2;
    int dash = -1;
    for (int i = 1; i < argc; ++i) if (!wcscmp(argv[i], L"--")) { dash = i; break; }
    // argv: [1]=--icon-menu [2]=parentPid [3]=owner [4]=idx [5]=x [6]=y [7]=flags [8]=-- paths...
    if (dash < 0 || dash < 8 || argc <= dash + 1) { LocalFree(argv); return 2; }
    HWND notify = (HWND)(ULONG_PTR)_wcstoui64(argv[3], nullptr, 10);
    const int itemIdx = _wtoi(argv[4]);
    POINT pt = {};
    pt.x = _wtoi(argv[5]);
    pt.y = _wtoi(argv[6]);
    const bool extended = (_wtoi(argv[7]) & 1) != 0;
    std::vector<std::wstring> paths;
    for (int i = dash + 1; i < argc; ++i) if (argv[i][0]) paths.push_back(argv[i]);
    LocalFree(argv);
    const bool ok = RunIconMenu(paths, itemIdx, notify, pt, extended);
    return ok ? 0 : 1;
}

// Alt+Enter：打开当前选中项的「属性」。
// 单个文件系统项走 SHObjectProperties（和原版桌面一致）；命名空间项（此电脑 / 回收站）没有文件路径，
// 退回弹它的 shell 右键菜单由用户选「属性」。
void DesktopIcons::ShowPropertiesSelected()
{
    const int idx = SelectedOrFocused();
    if (idx < 0 || idx >= (int)m_items.size()) return;
    const std::wstring path = m_items[(size_t)idx].path;
    if (path.empty()) return;
    if (IsNamespacePath(path)) {
        ShowShellMenu(idx, nullptr);
        return;
    }
    struct PropJob { std::wstring path; };
    PropJob* job = new PropJob{ path };
    HANDLE th = CreateThread(nullptr, 0, [](LPVOID p) -> DWORD {
        PropJob* j = (PropJob*)p;
        const std::wstring path = j->path;
        delete j;
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        SHObjectProperties(nullptr, SHOP_FILEPATH, path.c_str(), nullptr);
        CoUninitialize();
        return 0;
    }, job, 0, nullptr);
    if (th) CloseHandle(th); else delete job;
}

// ---------------------------------------------------------------- 鲸鱼娘·捣蛋（打乱 / 踢歪 / 复原）
// 只改每项图标的临时「视觉偏移 + 旋转」，模型坐标与 icons.ini 不动；复原后自然回到原位置。
static long long PrankNowQpc() {
    LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart;
}
static double PrankQpcFreq() {
    static double f = 0.0;
    if (f <= 0.0) { LARGE_INTEGER q; QueryPerformanceFrequency(&q); f = q.QuadPart > 0 ? (double)q.QuadPart : 1.0; }
    return f;
}
static float PrankEaseOutCubic(float p) {
    p = ClampF(p, 0.0f, 1.0f);
    const float u = 1.0f - p;
    return 1.0f - u * u * u;
}
static float PrankEaseOutBack(float p, float s) {
    p = ClampF(p, 0.0f, 1.0f);
    const float q = p - 1.0f;
    return 1.0f + q * q * ((s + 1.0f) * q + s);
}
static bool PrankItemMoved(const DeskIcon& it) {
    // 复原动画进行中（目标已归零、但还有 0.62s 回位过程）也算「捣蛋态」，
    // 这样 DrawPrankOverlay 会继续按 PrankCur 的当前位置画它，不会瞬间跳回原位。
    return it.prankDX != 0.0f || it.prankDY != 0.0f || it.prankRot != 0.0f || it.prankKicked ||
           (it.prankAnimKind == 3 && it.prankDurTicks > 0);
}

void DesktopIcons::PrankCur(int idx, float& dx, float& dy, float& rot) const
{
    const DeskIcon& it = m_items[(size_t)idx];
    dx = it.prankDX; dy = it.prankDY; rot = it.prankRot;
    if (it.prankDurTicks <= 0 || it.prankStart <= 0) return;
    const long long now = PrankNowQpc();
    const long long end = it.prankStart + it.prankDurTicks;
    if (now >= end) return;
    if (now <= it.prankStart) { dx = it.prankX0; dy = it.prankY0; rot = it.prankR0; return; }
    const float p = (float)((double)(now - it.prankStart) / (double)it.prankDurTicks);
    if (it.prankAnimKind == 4) {
        // 被飞踢：水平匀飞出去，垂直走抛物线先腾空再落下，同时空中翻滚
        dx  = it.prankX0 + (it.prankDX - it.prankX0) * p;
        dy  = it.prankY0 + (it.prankDY - it.prankY0) * p - it.prankLift * 4.0f * p * (1.0f - p);
        rot = it.prankR0 + (it.prankRot - it.prankR0) * p + it.prankSpinDeg * p;
        return;
    }
    float e;
    if (it.prankAnimKind == 1)      e = PrankEaseOutBack(p, 1.15f);
    else                            e = PrankEaseOutCubic(p);
    dx  = it.prankX0 + (it.prankDX  - it.prankX0) * e;
    dy  = it.prankY0 + (it.prankDY  - it.prankY0) * e;
    rot = it.prankR0 + (it.prankRot - it.prankR0) * e;
}

float DesktopIcons::PrankOffX(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return 0.0f;
    float dx, dy, rot; PrankCur(idx, dx, dy, rot); return dx;
}
float DesktopIcons::PrankOffY(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return 0.0f;
    float dx, dy, rot; PrankCur(idx, dx, dy, rot); return dy;
}
float DesktopIcons::PrankRotDeg(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return 0.0f;
    float dx, dy, rot; PrankCur(idx, dx, dy, rot); return rot;
}
float DesktopIcons::PrankTargetX(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].prankDX : 0.0f; }
float DesktopIcons::PrankTargetY(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].prankDY : 0.0f; }

bool DesktopIcons::PrankHasAny() const
{
    if (m_prankRestoring) return true;
    for (const auto& it : m_items) if (PrankItemMoved(it)) return true;
    return false;
}

void DesktopIcons::PrankClear()
{
    for (auto& it : m_items) {
        it.prankDX = it.prankDY = it.prankRot = 0.0f;
        it.prankX0 = it.prankY0 = it.prankR0 = 0.0f;
        it.prankLift = 0.0f; it.prankSpinDeg = 0.0f;
        it.prankStart = 0; it.prankDurTicks = 0; it.prankAnimKind = 0; it.prankKicked = false;
    }
    m_prankRestoring = false;
    m_prankRestoreEnd = 0;
}

bool DesktopIcons::PrankIconKickable(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    const DeskIcon& it = m_items[(size_t)idx];
    if (it.portal || it.dragging) return false;
    if (m_style == 1) return it.group < 0 && it.srv != nullptr;   // macOS 风格：只踢真画出来的大图标
    if (m_native) {
        // 真桌面模式：图标由 explorer 画；折叠框里看不见的不踢
        if (it.group < 0) return true;
        if (it.group >= (int)m_fences.size()) return false;
        const IconFence& fn = m_fences[(size_t)it.group];
        return !(fn.collapsed && it.group != m_roll);
    }
    // 自绘模式：必须真的画出来（有纹理，且在整理框当前可见区域内），否则踢了也看不见
    if (!it.srv) return false;
    if (it.group < 0) return true;
    if (it.group >= (int)m_fences.size()) return false;
    const IconFence& fn = m_fences[(size_t)it.group];
    if (fn.w <= 0.0f) return false;
    if (fn.collapsed && it.group != m_roll) return false;
    const float clipTop = fn.y + (float)m_titleH + 2.0f;
    const float clipBot = fn.y + fn.h - 2.0f;
    if (fn.viewMode == 1) return !(it.y + 28.0f <= clipTop || it.y >= clipBot);
    return !(it.y + (float)m_cellH <= clipTop || it.y >= clipBot);
}

float DesktopIcons::PrankIconCenterX(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return 0.0f;
    float dx, dy, rot; PrankCur(idx, dx, dy, rot);
    return m_items[(size_t)idx].x + ((m_style == 1) ? kMacCellW : (float)m_cellW) * 0.5f + dx;
}

float DesktopIcons::PrankIconCenterY(int idx) const
{
    if (idx < 0 || idx >= (int)m_items.size()) return 0.0f;
    float dx, dy, rot; PrankCur(idx, dx, dy, rot);
    return m_items[(size_t)idx].y + ((m_style == 1) ? 33.0f : 34.0f) + dy;
}

bool DesktopIcons::PrankItemKicked(int idx) const
{
    return (idx >= 0 && idx < (int)m_items.size()) ? m_items[(size_t)idx].prankKicked : false;
}

// 只踢飞指定的这一个图标：沿 dir（鲸鱼娘脚边 → 图标）腾空翻滚飞出去，歪着落在新位置；其它图标纹丝不动
bool DesktopIcons::PrankKickAt(int idx, float dirX, float dirY)
{
    if (!PrankIconKickable(idx)) return false;
    const long long now = PrankNowQpc();
    const double freq = PrankQpcFreq();
    float L = 0, T = 0, W = 0, H = 0; GetWorkArea(L, T, W, H);
    DeskIcon& it = m_items[(size_t)idx];
    float cdx, cdy, crot; PrankCur(idx, cdx, cdy, crot);
    crot = std::fmod(crot, 360.0f);
    if (crot > 180.0f) crot -= 360.0f; else if (crot < -180.0f) crot += 360.0f;
    float dl = std::sqrt(dirX * dirX + dirY * dirY);
    if (dl < 0.001f) { dirX = 1.0f; dirY = 0.0f; dl = 1.0f; }
    dirX /= dl; dirY /= dl;
    auto rnd01 = []() { return (float)(rand() % 1000) / 1000.0f; };
    const float dist = 240.0f + rnd01() * 190.0f;            // 踢飞 240~430px
    const float side = (rnd01() - 0.5f) * 120.0f;            // 一点随机偏斜
    const float perpX = -dirY, perpY = dirX;
    const float cw = (m_style == 1) ? kMacCellW : (float)m_cellW;
    const float ch = (m_style == 1) ? kMacCellH : (float)m_cellH;
    float landX = it.x + cdx + dirX * dist + perpX * side;
    float landY = it.y + cdy + dirY * dist + perpY * side;
    // 落点夹在工作区内，别飞出屏幕看不见
    if (landX < L + 6.0f) landX = L + 6.0f;
    else if (landX > L + W - cw - 6.0f) landX = L + W - cw - 6.0f;
    if (landY < T + 6.0f) landY = T + 6.0f;
    else if (landY > T + H - ch - 6.0f) landY = T + H - ch - 6.0f;
    const float ndx = landX - it.x, ndy = landY - it.y;
    const float tiltSign = ((rand() & 1) ? 1.0f : -1.0f);
    const float landRot = tiltSign * (32.0f + rnd01() * 30.0f);   // 落地歪 32~62°
    const int turns = 1 + (rand() % 2);                            // 空中翻滚 1~2 圈
    it.prankX0 = cdx; it.prankY0 = cdy; it.prankR0 = crot;
    it.prankDX = ndx; it.prankDY = ndy; it.prankRot = landRot;
    it.prankLift = 80.0f + rnd01() * 80.0f;
    it.prankSpinDeg = tiltSign * 360.0f * (float)turns;
    it.prankAnimKind = 4;
    it.prankKicked = true;
    const float dur = 0.62f + dist / 1500.0f;               // 约 0.78 ~ 0.91 秒
    it.prankStart = now;
    it.prankDurTicks = (long long)((double)dur * freq);
    m_prankRestoring = false;
    m_prankRestoreEnd = 0;
    return true;
}

bool DesktopIcons::PrankRestore()
{
    const long long now = PrankNowQpc();
    const double freq = PrankQpcFreq();
    bool any = false;
    long long maxEnd = now;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        DeskIcon& it = m_items[(size_t)i];
        if (!PrankItemMoved(it)) { it.prankDurTicks = 0; continue; }
        float cdx, cdy, crot; PrankCur(i, cdx, cdy, crot);
        crot = std::fmod(crot, 360.0f);
        if (crot > 180.0f) crot -= 360.0f; else if (crot < -180.0f) crot += 360.0f;
        it.prankX0 = cdx; it.prankY0 = cdy; it.prankR0 = crot;
        it.prankDX = 0.0f; it.prankDY = 0.0f; it.prankRot = 0.0f;
        it.prankLift = 0.0f; it.prankSpinDeg = 0.0f;
        it.prankAnimKind = 3;
        it.prankKicked = false;
        const float delay = (float)(rand() % 1000) / 1000.0f * 0.22f;
        it.prankStart = now + (long long)((double)delay * freq);
        it.prankDurTicks = (long long)(0.62 * freq);
        if (it.prankStart + it.prankDurTicks > maxEnd) maxEnd = it.prankStart + it.prankDurTicks;
        any = true;
    }
    if (any) { m_prankRestoring = true; m_prankRestoreEnd = maxEnd; }
    return any;
}

// 只把指定的一个图标动画摆回原位置（鲸鱼变身后逐个整理图标用；不影响其它还被踢乱的图标）
bool DesktopIcons::PrankRestoreAt(int idx)
{
    if (idx < 0 || idx >= (int)m_items.size()) return false;
    DeskIcon& it = m_items[(size_t)idx];
    if (!PrankItemMoved(it)) return false;
    const long long now = PrankNowQpc();
    const double freq = PrankQpcFreq();
    float cdx, cdy, crot; PrankCur(idx, cdx, cdy, crot);
    crot = std::fmod(crot, 360.0f);
    if (crot > 180.0f) crot -= 360.0f; else if (crot < -180.0f) crot += 360.0f;
    it.prankX0 = cdx; it.prankY0 = cdy; it.prankR0 = crot;
    it.prankDX = 0.0f; it.prankDY = 0.0f; it.prankRot = 0.0f;
    it.prankLift = 0.0f; it.prankSpinDeg = 0.0f;
    it.prankAnimKind = 3;
    it.prankKicked = false;
    it.prankStart = now;
    it.prankDurTicks = (long long)(0.62 * freq);
    return true;
}

bool DesktopIcons::PrankAnimating()
{
    const long long now = PrankNowQpc();
    if (m_prankRestoring) {
        if (now >= m_prankRestoreEnd + (long long)(0.04 * PrankQpcFreq())) { PrankClear(); return false; }
        return true;
    }
    for (auto& it : m_items) {
        if (it.prankDurTicks > 0) {
            if (now < it.prankStart + it.prankDurTicks) return true;
            it.prankDurTicks = 0;     // 动画结束：保留目标偏移，不再需要持续重绘
        }
    }
    return false;
}

void DesktopIcons::DrawPrankOverlay(Renderer& r)
{
    if (m_native) return;
    const float kDeg = 3.14159265f / 180.0f;
    const float box = (m_style == 1) ? 64.0f : 48.0f;
    const float boxOffY = (m_style == 1) ? 1.0f : 10.0f;
    for (int i = 0; i < (int)m_items.size(); ++i) {
        const DeskIcon& it = m_items[i];
        if (!it.srv || !PrankItemMoved(it)) continue;
        if (it.dragging && it.dragLift) continue;
        float dx, dy, deg; PrankCur(i, dx, dy, deg);
        const float rad = deg * kDeg;
        const float cs = std::cos(rad), sn = std::sin(rad);
        const float cellCx = it.x + ((m_style == 1) ? kMacCellW : (float)m_cellW) * 0.5f + dx;
        const float iconCy = it.y + boxOffY + box * 0.5f + dy;
        float dw = box, dh = box;
        if (it.imgW > 0 && it.imgH > 0) {
            const float s = std::min(box / (float)it.imgW, box / (float)it.imgH);
            dw = (float)it.imgW * s; dh = (float)it.imgH * s;
        }
        r.DrawShadow(cellCx - box * 0.5f - 2.0f, iconCy - box * 0.5f + 5.0f, box + 4.0f, box + 4.0f, 10.0f, 12.0f, 0.26f);
        r.DrawTextureRot(it.srv, cellCx - dw * 0.5f, iconCy - dh * 0.5f, dw, dh, 1.0f, rad);
        if (it.label.srv && i != m_renamingIdx) {
            // 名称跟图标刚体一起转：先按图标中心求旋转后的文字中心，再绕文字自身中心转同样的角度
            const float labelCyOrig = it.y + boxOffY + box + 4.0f + it.label.h * 0.5f;
            const float oy = labelCyOrig - (it.y + boxOffY + box * 0.5f);
            const float lx = cellCx - oy * sn;
            const float ly = iconCy + oy * cs;
            if (m_style == 1 && it.labelShadow.srv) {
                r.DrawTextRot(it.labelShadow, lx - it.label.w * 0.5f + 1.0f, ly - it.label.h * 0.5f + 1.0f, 0.80f, rad);
            }
            r.DrawTextRot(it.label, lx - it.label.w * 0.5f, ly - it.label.h * 0.5f, (m_style == 1) ? 0.98f : 0.95f, rad);
        }
    }
}

// ---------------------------------------------------------------- 绘制

void DesktopIcons::Draw(Renderer& r, int screenW, int screenH)
{
    if (m_items.empty()) return;
    OnResize(screenW, screenH);

    if (m_hidden) { m_roll = -1; return; }   // 隐藏桌面图标：框和自绘图标全部不画（真图标由 main 隐藏 explorer 列表）
    if (!m_tidyOn) { m_roll = -1; return; }  // 桌面整理功能已关闭：不画任何整理框 / Dock / 搜索框
    if (m_style == 1) { DrawMacIcons(r); DrawPrankOverlay(r); DrawMarqueeOverlay(r); return; }

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;

    // 悬停卷起展开：鼠标移到折叠后的标题条（或展开区域）上就临时按完整高度画出来，移开自动收回
    m_roll = -1;
    for (int i = (int)m_fences.size() - 1; i >= 0; --i) {
        const IconFence& f = m_fences[i];
        if (!f.collapsed || f.w <= 0.0f || (f.items.empty() && !f.custom)) continue;
        if (mx >= f.x - 2.0f && mx <= f.x + f.w + 2.0f && my >= f.y - 2.0f && my <= f.y + f.h + 2.0f) {
            m_roll = i;
            break;
        }
    }

    if ((int)m_order.size() != (int)m_fences.size()) {
        m_order.clear();
        for (int i = 0; i < (int)m_fences.size(); ++i) m_order.push_back(i);
    }

    // 毛玻璃卡片：此刻画面上只有壁纸（还没画任何图标/卡片），先拷出模糊背景备用
    {
        bool anyCard = false;
        for (const auto& f : m_fences) {
            if ((!f.items.empty() || f.custom) && f.w > 0.0f) { anyCard = true; break; }
        }
        if (anyCard) r.CaptureBlurBackdrop(2.2f);
    }

    for (int oi = 0; oi < (int)m_order.size(); ++oi) {
        const int fi = m_order[oi];
        if (fi < 0 || fi >= (int)m_fences.size()) continue;
        const IconFence& fn = m_fences[fi];
        if ((fn.items.empty() && !fn.custom) || fn.w <= 0.0f) continue;

        const bool listView = (fn.viewMode == 1);
        const bool rolled = fn.collapsed && fi == m_roll;
        const float fh = (fn.collapsed && !rolled) ? (float)m_titleH + 4.0f : fn.h;
        const bool locked = fn.locked;

        // ---- 腾讯桌面整理(DeskGo) 风格卡片 ----
        // 1px 细白描边圆角矩形、内部透明（直接透出壁纸）；标题居中，无圆点、无标题底色、无分隔线；
        // 缩小/锁定按钮平时隐藏，鼠标移到标题条上才浮现。
        const float cardR = 8.0f;
        const bool titleHot = (mx >= fn.x - 2.0f && mx <= fn.x + fn.w + 2.0f &&
                               my >= fn.y - 2.0f && my <= fn.y + (float)m_titleH + 4.0f);
        if (locked) {
            // 锁定状态：同样毛玻璃底 + 暖琥珀色细边提示
            r.DrawShadow(fn.x, fn.y + 1.5f, fn.w, fh, cardR, 14.0f, 0.10f);
            if (r.BlurBackdropReady()) {
                r.DrawGlassRoundRect(fn.x, fn.y, fn.w, fh, cardR,
                                     1.0f, 1.0f, 1.0f, 0.16f,
                                     0.94f, 0.97f, 1.0f, 0.08f,
                                     1.0f, 1.0f, 0.80f, 0.44f, 0.46f);
            } else {
                r.DrawRoundRect(fn.x, fn.y, fn.w, fh, cardR,
                                1.0f, 0.80f, 0.42f, 0.04f, 1.0f, 0.80f, 0.42f, 0.04f,
                                1.0f, 1.0f, 0.80f, 0.42f, 0.42f);
            }
        } else if (fi == m_dropHi) {
            // 拖动悬停在此格上：亮边走一圈 + 淡蓝底，提示「松手就归进这个格子」
            r.DrawRoundRect(fn.x, fn.y, fn.w, fh, cardR,
                            0.50f, 0.80f, 1.0f, 0.12f, 0.50f, 0.80f, 1.0f, 0.12f,
                            2.0f, 0.62f, 0.90f, 1.0f, 0.95f);
        } else {
            // 毛玻璃卡片：柔和投影 + 真实模糊背景 + 白色染色渐变 + 细亮边；悬停/卷起展开时更实一些
            r.DrawShadow(fn.x, fn.y + 1.5f, fn.w, fh, cardR, 14.0f, rolled ? 0.20f : 0.11f);
            if (r.BlurBackdropReady()) {
                r.DrawGlassRoundRect(fn.x, fn.y, fn.w, fh, cardR,
                                     1.0f, 1.0f, 1.0f, rolled ? 0.26f : 0.16f,
                                     0.94f, 0.97f, 1.0f, rolled ? 0.16f : 0.08f,
                                     1.0f, 0.90f, 0.97f, 1.0f, (rolled || titleHot) ? 0.55f : 0.32f);
            } else {
                // 模糊背景不可用时退回普通半透明卡片
                r.DrawRoundRect(fn.x, fn.y, fn.w, fh, cardR,
                                1.0f, 1.0f, 1.0f, rolled ? 0.15f : 0.055f,
                                1.0f, 1.0f, 1.0f, rolled ? 0.11f : 0.035f,
                                1.0f, 0.86f, 0.94f, 1.0f, (rolled || titleHot) ? 0.42f : 0.20f);
            }
        }

        // 标题居中（DeskGo：白字居中于框顶，无彩色圆点）
        if (fn.title.srv)
            r.DrawText(fn.title, fn.x + (fn.w - (float)fn.title.w) * 0.5f,
                       fn.y + ((float)m_titleH - (float)fn.title.h) * 0.5f, 0.96f);
        // 文件夹抽屉标记：标题条右侧小文件夹图标（提示这是绑定真实文件夹的抽屉）
        if (!fn.portalPath.empty()) {
            const float bx = fn.x + fn.w - 23.0f;
            const float by = fn.y + ((float)m_titleH - 15.0f) * 0.5f;
            r.DrawRoundRect(bx + 1.0f, by + 2.0f, 7.0f, 3.5f, 1.5f, 1.0f, 0.88f, 0.56f, 0.90f);
            r.DrawRoundRect(bx, by + 4.0f, 16.0f, 10.0f, 2.5f, 1.0f, 0.86f, 0.52f, 0.86f);
        }

        // 标题条按钮：仅悬停标题条时浮现（左「缩小/展开」−/+，右「锁定」锁形）
        const float btnCy = fn.y + (float)m_titleH * 0.5f;
        const bool colHot = titleHot && mx >= fn.x + 8.0f && mx <= fn.x + 26.0f &&
                            my >= fn.y + 4.0f && my <= fn.y + (float)m_titleH - 2.0f;
        const bool lockHot = titleHot && mx >= fn.x + 28.0f && mx <= fn.x + 48.0f &&
                             my >= fn.y + 4.0f && my <= fn.y + (float)m_titleH - 2.0f;

        if (colHot)
            r.DrawRoundRect(fn.x + 8.0f, fn.y + 5.0f, 18.0f, 22.0f, 6.0f,
                            1.0f, 1.0f, 1.0f, 0.16f);
        if (titleHot) {
            const float cx = fn.x + 17.0f;
            const float cr = fn.collapsed ? 0.62f : 0.80f;
            const float cg = fn.collapsed ? 0.90f : 0.84f;
            const float cb = fn.collapsed ? 1.00f : 0.90f;
            const float ca = colHot ? 1.0f : 0.72f;
            r.DrawRect(cx - 4.5f, btnCy - 1.0f, 9.0f, 2.0f, cr, cg, cb, ca);
            if (fn.collapsed)
                r.DrawRect(cx - 1.0f, btnCy - 4.5f, 2.0f, 9.0f, cr, cg, cb, ca);
        }

        if (lockHot)
            r.DrawRoundRect(fn.x + 28.0f, fn.y + 5.0f, 20.0f, 22.0f, 6.0f,
                            1.0f, 1.0f, 1.0f, 0.16f);
        if (titleHot) {
            const float cx = fn.x + 38.0f;
            const float lr = locked ? 1.00f : (lockHot ? 0.95f : 0.74f);
            const float lg = locked ? 0.78f : (lockHot ? 0.95f : 0.80f);
            const float lb = locked ? 0.42f : (lockHot ? 0.95f : 0.88f);
            const float la = locked ? 0.96f : (lockHot ? 0.88f : 0.46f);
            // 锁梁（∩）
            r.DrawRect(cx - 3.6f, btnCy - 5.4f, 7.2f, 1.6f, lr, lg, lb, la);
            r.DrawRect(cx - 3.6f, btnCy - 5.4f, 1.6f, 4.6f, lr, lg, lb, la);
            r.DrawRect(cx + 2.0f, btnCy - 5.4f, 1.6f, 4.6f, lr, lg, lb, la);
            // 锁体
            r.DrawRoundRect(cx - 4.6f, btnCy - 1.2f, 9.2f, 7.2f, 1.8f, lr, lg, lb, la);
            if (locked) {   // 锁孔
                r.DrawRoundRect(cx - 0.9f, btnCy + 1.4f, 1.8f, 2.8f, 0.9f, 0.16f, 0.12f, 0.05f, 0.85f);
            }
        }

        // 折叠（缩小）后只保留标题条（悬停展开时继续画内容）
        if (fn.collapsed && !rolled) continue;

        // 右下角抓手（可拖拽改大小；锁定时不显示；平时隐藏，鼠标靠近右下角才浮现）
        const bool gripHot = !locked && mx >= fn.x + fn.w - 28.0f && mx <= fn.x + fn.w + 2.0f &&
                             my >= fn.y + fn.h - 28.0f && my <= fn.y + fn.h + 2.0f;
        if (gripHot) {
            for (int k = 0; k < 3; ++k) {
                const float s = 2.0f + k * 3.0f;
                r.DrawRect(fn.x + fn.w - 6.0f - k * 4.0f, fn.y + fn.h - 6.0f, s, 2.0f, 0.75f, 0.92f, 1.0f, 0.42f);
                r.DrawRect(fn.x + fn.w - 6.0f, fn.y + fn.h - 6.0f - k * 4.0f, 2.0f, s, 0.75f, 0.92f, 1.0f, 0.42f);
            }
        }

        // 滚动信息（用户调小格子后内容过多 → 内部滚动 + 右侧滚动条）
        const int nItems = (int)fn.items.size();
        const int rowH = listView ? 30 : m_cellH;
        const int gCols = listView ? 1 : std::max(1, (int)((fn.w - (float)(m_pad * 2)) / (float)m_cellW));
        const int totalRows = listView ? nItems : (nItems + gCols - 1) / gCols;
        const int visRows = std::max(1, (int)((fn.h - (float)m_titleH - CellTopGap() - CellBotGap()) / (float)rowH));
        const int maxScroll = std::max(0, (totalRows - visRows) * rowH);
        const float clipTop = fn.y + (float)m_titleH + 2.0f;
        const float clipBot = fn.y + fh - 2.0f;
        r.SetClip(fn.x + 1.0f, clipTop, fn.w - 2.0f, clipBot - clipTop);

        if (listView) {
            // 紧凑列表：每行 30px，小图标 + 名称，悬停整行浅色高亮
            for (int idx = 0; idx < nItems; ++idx) {
                const DeskIcon& it = m_items[fn.items[idx]];
                if (m_native && !it.portal) continue;   // 桌面分层：真图标由 explorer 画，抽屉映射项由本程序画
                if (PrankItemMoved(it)) continue;       // 被鲸鱼娘捣蛋的图标脱离格子裁剪，统一画在最上层
                const float rowX = fn.x + (float)m_pad;
                const float rowY = fn.y + (float)m_titleH + 4.0f + idx * 30.0f - (float)fn.scroll;
                const float rowW = fn.w - (float)(m_pad * 2);
                // 只有真的拖起来了（dragLift）才从原位挪去 Draw 末尾；按下/点击瞬间图标留在原地不跳
                const bool lifted = it.dragging && it.dragLift;
                if (!lifted && (rowY + 30.0f <= clipTop || rowY >= clipBot)) continue;
                if (it.selected && !lifted)
                    DrawDesktopItemSelection(r, rowX, rowY + 1.0f, rowW, 28.0f);
                if (lifted) continue;   // 拖拽中的图标留到 Draw 末尾统一画在最上层
                if (!it.srv) continue;
                const bool rowHot = mx >= fn.x && mx <= fn.x + fn.w &&
                                    my >= rowY && my < rowY + 30.0f;
                if (rowHot)
                    r.DrawRoundRect(rowX, rowY + 1.0f, rowW, 28.0f, 6.0f,
                                    0.45f, 0.78f, 1.0f, 0.15f);
                r.DrawTexture(it.srv, rowX + 6.0f, rowY + 4.0f, 22.0f, 22.0f, 1.0f);
                if (it.label.srv && idx != m_renamingIdx)
                    r.DrawText(it.label, rowX + 36.0f, rowY + (30.0f - (float)it.label.h) * 0.5f, 0.94f);
            }
        } else {
            for (int i : fn.items) {
                const DeskIcon& it = m_items[i];
                if (m_native && !it.portal) continue;   // 桌面分层：真图标由 explorer 画
                if (!it.srv) continue;
                if (PrankItemMoved(it)) continue;       // 被鲸鱼娘捣蛋的图标脱离格子裁剪，统一画在最上层
                const bool lifted = it.dragging && it.dragLift;
                if (!lifted && (it.y + (float)m_cellH <= clipTop || it.y >= clipBot)) continue;
                const float iconW = 48.0f;
                const float ix = it.x + (m_cellW - iconW) * 0.5f;
                const float iy = it.y + 4.0f;

                if (lifted) continue;   // 拖拽中的图标留到 Draw 末尾统一画在最上层
                if (it.selected)
                    DrawDesktopItemSelection(r, it.x - 1.0f, it.y - 1.0f,
                                             (float)m_cellW - 2.0f, (float)m_cellH - 2.0f);

                DrawDeskIconFit(r, it, ix, iy, iconW);
                if (it.label.srv && i != m_renamingIdx)
                    r.DrawText(it.label, it.x + (m_cellW - it.label.w) * 0.5f,
                               it.y + 4.0f + iconW + 4.0f, 0.94f);
            }
        }

        r.ClearClip();

        // 右侧滚动条（内容超出一屏才显示）
        if (maxScroll > 0) {
            const float trackX = fn.x + fn.w - 7.0f;
            const float trackY = fn.y + (float)m_titleH + 4.0f;
            const float trackH = std::max(20.0f, fn.h - (float)m_titleH - 10.0f);
            r.DrawRoundRect(trackX, trackY, 4.0f, trackH, 2.0f, 1.0f, 1.0f, 1.0f, 0.10f);
            const float totalH = (float)(totalRows * rowH);
            float thumbH = trackH * (float)(visRows * rowH) / totalH;
            if (thumbH < 24.0f) thumbH = 24.0f;
            if (thumbH > trackH) thumbH = trackH;
            const float t = (float)fn.scroll / (float)maxScroll;
            const float thumbY = trackY + (trackH - thumbH) * t;
            r.DrawRoundRect(trackX, thumbY, 4.0f, thumbH, 2.0f, 0.72f, 0.88f, 1.0f, 0.55f);
        }
        continue;
    }

    // 散放在桌面上的图标（不属于任何框）
    for (int mi = 0; mi < (int)m_items.size(); ++mi) {
        const DeskIcon& it = m_items[(size_t)mi];
        if (it.group >= 0 || !it.srv) continue;
        if (m_native) break;   // 桌面分层：散放图标也是 explorer 的真图标，不再自绘
        if (PrankItemMoved(it)) continue;           // 被鲸鱼娘捣蛋的图标统一画在最上层
        if (it.dragging && it.dragLift) continue;   // 真拖起来的图标留到 Draw 末尾统一画在最上层；单纯按住不挪走
        const float iconW = 48.0f;
        const float ix = it.x + (m_cellW - iconW) * 0.5f;
        const float iy = it.y + 4.0f;
        if (it.selected)
            DrawDesktopItemSelection(r, it.x - 1.0f, it.y - 1.0f,
                                     (float)m_cellW - 2.0f, (float)m_cellH - 2.0f);
        DrawDeskIconFit(r, it, ix, iy, iconW);
        if (it.label.srv && mi != m_renamingIdx)
            r.DrawText(it.label, it.x + (m_cellW - it.label.w) * 0.5f,
                       it.y + 4.0f + iconW + 4.0f, 0.94f);
    }

    // 移动/缩放整理框时的对齐参考线（吸附到其它框边/中心或工作区边缘时显示）
    if (m_guideX >= 0.0f) {
        const float gy0 = (m_workH > 0.0f) ? (float)m_workT : 0.0f;
        const float gh  = (m_workH > 0.0f) ? (float)m_workH : (float)m_screenH;
        r.DrawRect(m_guideX - 0.75f, gy0, 1.5f, gh, 0.45f, 0.88f, 1.0f, 0.80f);
    }
    if (m_guideY >= 0.0f) {
        const float gx0 = (m_workW > 0.0f) ? (float)m_workL : 0.0f;
        const float gw  = (m_workW > 0.0f) ? (float)m_workW : (float)m_screenW;
        r.DrawRect(gx0, m_guideY - 0.75f, gw, 1.5f, 0.45f, 0.88f, 1.0f, 0.80f);
    }

    // 被鲸鱼娘打乱 / 踢歪的图标：不裁剪、带旋转、悬浮在最上层（在拖拽图标之下）
    DrawPrankOverlay(r);

    // 拖拽中的图标最后画：盖在所有毛玻璃卡片和其他图标之上（对齐原生桌面“拖起的图标在最上层”）。
    // 带提起阴影 + 轻微放大，让“抓起来”的层次感明确。
    for (const DeskIcon& it : m_items) {
        if (!it.dragging || !it.dragLift || !it.srv) continue;
        const float iconW = 62.0f, iconH = 62.0f;
        const float ix = it.x + (m_cellW - iconW) * 0.5f;
        const float iy = it.y - 4.0f;
        r.DrawShadow(ix, iy + 2.0f, iconW, iconH, 8.0f, 20.0f, 0.30f);
        r.DrawRoundRect(ix - 5.0f, iy - 5.0f, iconW + 10.0f, iconH + 10.0f, 10.0f,
                        0.55f, 0.78f, 1.0f, 0.16f, 0.55f, 0.78f, 1.0f, 0.16f,
                        1.0f, 1.0f, 1.0f, 0.42f);
        r.DrawTexture(it.srv, ix, iy, iconW, iconH, 1.0f);
        if (it.label.srv)
            r.DrawText(it.label, ix + (iconW - it.label.w) * 0.5f, iy + iconH + 3.0f, 0.98f);
    }
    DrawMarqueeOverlay(r);
}

// 现代 macOS 风格图标：无整理框，大图标居中，白色标签带柔和暗影；悬停有浅色圆角高亮。
void DesktopIcons::DrawMacIcons(Renderer& r)
{
    if (m_native) return;
    const float iconS = 64.0f;
    const float cw = kMacCellW, ch = kMacCellH;

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;

    for (int mi = 0; mi < (int)m_items.size(); ++mi) {
        const DeskIcon& it = m_items[(size_t)mi];
        if (!it.srv) continue;
        if (PrankItemMoved(it)) continue;   // 被鲸鱼娘捣蛋的图标由 DrawPrankOverlay 统一画

        const float ix = it.x + (cw - iconS) * 0.5f;
        const float iy = it.y + 1.0f;

        const bool hot = mx >= it.x && mx <= it.x + cw &&
                         my >= it.y && my <= it.y + ch;
        if (it.selected)
            r.DrawRoundRect(it.x + 2.0f, it.y, cw - 4.0f, iconS + it.label.h + 14.0f,
                            9.0f, 0.30f, 0.62f, 1.0f, 0.38f);
        if (hot || it.dragging)
            r.DrawRoundRect(it.x + 2.0f, it.y, cw - 4.0f, iconS + it.label.h + 14.0f,
                            9.0f, 1.0f, 1.0f, 1.0f, it.dragging ? 0.20f : 0.12f);

        r.DrawTexture(it.srv, ix, iy, iconS, iconS, 1.0f);

        if (it.label.srv && mi != m_renamingIdx) {
            const float lx = it.x + (cw - it.label.w) * 0.5f;
            const float ly = it.y + iconS + 4.0f;
            // 柔和暗影：1px 下偏移 + 轻微扩散
            if (it.labelShadow.srv) {
                r.DrawText(it.labelShadow, lx + 1.0f, ly + 1.0f, 0.85f);
                r.DrawText(it.labelShadow, lx, ly + 1.0f, 0.55f);
            }
            r.DrawText(it.label, lx, ly, 0.98f);
        }
    }
}

// ---------------------------------------------------------------- 桌面搜索框
// macOS Spotlight 风格悬浮胶囊：顶部居中（有菜单栏时让开菜单栏），点击打开本地搜索窗。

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
    if (m_style == 1) return ((float)screenW - w) * 0.5f;
    return std::max(4.0f, (float)screenW - w - 12.0f);   // 对标腾讯桌面整理：默认放右下角
}

float DesktopIcons::SearchBoxY(int screenH) const
{
    const float h = SearchBoxH();
    if (m_sbPosSet) {
        const float minY = (m_style == 1 ? m_topInset : 0.0f) + 4.0f;
        const float maxY = std::max(minY, (float)screenH - h - 4.0f);
        return ClampF(m_sbY, minY, maxY);
    }
    if (m_style == 1)   // macOS：菜单栏下方顶部居中（Spotlight 位置）
        return (m_topInset > 0.0f) ? (m_topInset + 14.0f) : 18.0f;
    // Windows：底部居中，浮在任务栏上方，避开从左上角铺开的整理框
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
    const float minY = (m_style == 1 ? m_topInset : 0.0f) + 4.0f;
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
    const float minY0 = (m_style == 1 ? m_topInset : 0.0f) + 4.0f;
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
        const float minY = (m_style == 1 ? m_topInset : 0.0f) + 4.0f;
        const float maxY = std::max(minY, (float)m_screenH - m_sbH - 4.0f);
        m_sbX = ClampF(m_sbX, 4.0f, maxX);
        m_sbY = ClampF(m_sbY, minY, maxY);
    }
    SaveMap();
}

void DesktopIcons::SetSearchBoxFocus(bool on)
{
    if (on) {
        if (!m_sbFocused) m_sbQueryDirty = true;
        m_sbFocused = true;
    } else {
        if (m_sbFocused || !m_sbQuery.empty()) {
            m_sbQuery.clear();
            m_sbQueryDirty = true;
        }
        m_sbFocused = false;
    }
}

void DesktopIcons::SearchBoxType(wchar_t ch)
{
    if (!m_searchBox || ch < 0x20 || ch == 0x7F) return;
    if (m_sbQuery.size() >= 80) return;
    m_sbFocused = true;
    m_sbQuery.push_back(ch);
    m_sbQueryDirty = true;
}

void DesktopIcons::SearchBoxBackspace()
{
    if (m_sbQuery.empty()) return;
    m_sbQuery.pop_back();
    if (m_sbQuery.size() >= 2 && m_sbQuery[m_sbQuery.size() - 2] >= 0xD800 &&
        m_sbQuery[m_sbQuery.size() - 2] <= 0xDBFF)
        m_sbQuery.pop_back();                       // emoji 代理对一起删
    m_sbQueryDirty = true;
}

void DesktopIcons::SearchBoxPaste(const wchar_t* txt)
{
    if (!txt) return;
    for (const wchar_t* p = txt; *p && *p != L'\r' && *p != L'\n'; ++p)
        if (*p >= 0x20 && *p != 0x7F) SearchBoxType(*p);
}

std::wstring DesktopIcons::SearchBoxTakeQuery()
{
    std::wstring q = m_sbQuery;
    m_sbQuery.clear();
    m_sbQueryDirty = true;
    m_sbFocused = false;
    return q;
}

void DesktopIcons::DrawSearchBox(Renderer& r, int screenW, int screenH)
{
    const float x = SearchBoxX(screenW), y = SearchBoxY(screenH);
    const float w = SearchBoxW(screenW), h = SearchBoxH();

    POINT mp = {};
    GetCursorPos(&mp);
    const float mx = (float)mp.x, my = (float)mp.y;
    const bool hot = m_sbDrag || m_sbResize || m_sbFocused ||
                     (mx >= x && mx <= x + w && my >= y && my <= y + h);

    // 腾讯桌面整理(DeskGo) 风格：1px 细边圆角矩形、内部透明（无胶囊填充、无投影、无顶部高光）；
    // 放大镜 + 占位文字作为一组水平居中；进入编辑后改为左对齐显示输入内容与光标。
    const float rad = std::max(6.0f, std::min(10.0f, h * 0.28f));
    const float fill = m_sbFocused ? 0.10f : (hot ? 0.05f : 0.0f);
    r.DrawRoundRect(x, y, w, h, rad,
                    1.0f, 1.0f, 1.0f, fill,
                    1.0f, 1.0f, 1.0f, fill,
                    1.0f, 0.82f, 0.88f, 0.98f, m_sbFocused ? 0.72f : (hot ? 0.36f : 0.20f));

    // 放大镜图标（16px 视觉尺寸）+ 文字布局
    const float iconW = 20.0f, gap = 8.0f;
    const bool editing = m_sbFocused || !m_sbQuery.empty();
    float iconX = 0.0f;
    if (editing) {
        iconX = x + 16.0f;
    } else {
        const float tw = m_sbText.srv ? (float)m_sbText.w : 0.0f;
        const float total = iconW + (tw > 0.0f ? gap + tw : 0.0f);
        iconX = x + (w - total) * 0.5f;
    }
    const float textX = iconX + iconW + gap;
    const float cy = y + h * 0.5f;
    const float gx = iconX + 2.0f, gy = cy - 2.0f;      // 镜片圆心
    r.DrawRoundRect(gx - 6.0f, gy - 6.5f, 12.0f, 12.0f, 6.0f,
                    0.86f, 0.92f, 1.0f, 0.0f,
                    0.86f, 0.92f, 1.0f, 0.0f,
                    1.6f, 0.86f, 0.92f, 1.0f, hot ? 0.98f : 0.86f);
    for (int k = 0; k < 4; ++k) {
        const float s = 2.2f - k * 0.28f;
        r.DrawRoundRect(gx + 3.4f + k * 1.15f, gy + 3.4f + k * 1.15f, s, s, s * 0.5f,
                        0.86f, 0.92f, 1.0f, hot ? 0.98f : 0.86f);
    }

    if (editing) {
        float tx = textX;
        if (m_sbQuery.empty()) {
            if (m_sbText.srv) {
                const float ty = y + (h - (float)m_sbText.h) * 0.5f;
                r.DrawText(m_sbText, tx, ty, 0.48f);
            }
        } else {
            if (m_sbQueryDirty && r.Ready()) {
                m_sbQueryText.Release();
                const int maxW = std::max(40, (int)(w - (textX - x) - 14.0f));
                m_sbQueryText.Build(r.Device(), m_sbQuery.c_str(), 15, maxW, 0,
                                    1.0f, 1.0f, 1.0f, false, false);
                m_sbQueryDirty = false;
            }
            if (m_sbQueryText.srv) {
                const float ty = y + (h - (float)m_sbQueryText.h) * 0.5f;
                r.DrawText(m_sbQueryText, tx, ty, 0.98f);
                tx += (float)m_sbQueryText.w + 2.0f;
            }
        }
        if (m_sbFocused && (GetTickCount() / 500) % 2 == 0)        // 闪烁输入光标
            r.DrawRect(tx, y + 9.0f, 1.5f, h - 18.0f, 1.0f, 1.0f, 1.0f, 0.95f);
    } else if (m_sbText.srv) {
        const float ty = y + (h - (float)m_sbText.h) * 0.5f;
        r.DrawText(m_sbText, textX, ty, hot ? 0.95f : 0.90f);
    }

    // 右下角缩放角标（悬停或缩放时显示三条小斜点，提示可拖拽改大小）
    const bool hover = (mx >= x && mx <= x + w && my >= y && my <= y + h);
    if (hover || m_sbResize) {
        for (int k = 0; k < 3; ++k) {
            const float s = 2.0f;
            r.DrawRoundRect(x + w - 13.0f + k * 3.2f, y + h - 6.0f - k * 3.2f, s, s, 1.0f,
                            0.86f, 0.92f, 1.0f, 0.50f);
        }
    }
}
