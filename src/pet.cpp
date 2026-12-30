// pet.cpp —— 内置桌面宠物 · 电脑桌前的小橘猫（和你的操作同步）
// 作为 3A Wall Motion.exe 的一部分编译，由主程序通过 pet.h 在进程内启动 / 退出，不再是单独程序。
//
// 同步行为：
//   你敲键盘   -> 它也抬起爪子噼里啪啦敲键盘，显示器上滚代码
//   你移动鼠标 -> 它的爪子也跟着推鼠标，屏幕里的小光标跟着动
//   你看视频   -> 全屏窗口 / 播放器 / 浏览器有声音播放时，它靠在椅子里看电视（爆米花 + 屏幕反光）
//
// 交互：左键点它 = 摸摸头（爱心眼）；按住拖动 = 换位置；右键 = 菜单（喂食/睡觉/同步开关/置顶/关于/退出）；托盘图标。
// 窗口：WS_EX_LAYERED 分层窗口 + UpdateLayeredWindow 逐像素透明；WM_NCHITTEST 透明区穿透。

#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include "config.h"
#include <objbase.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
// MinGW 的 endpointvolume.h 只有 IAudioMeterInformation 前置声明，这里补上接口定义（vtable 顺序与 Windows SDK 一致）
struct IAudioMeterInformation : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetPeakValue(float* pfPeak) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetMeteringChannelCount(UINT* pnChannelCount) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetChannelsPeakValues(UINT32 u32ChannelCount, float* afPeakValues) = 0;
    virtual HRESULT STDMETHODCALLTYPE QueryHardwareSupport(DWORD* pdwHardwareSupportMask) = 0;
};
#include <gdiplus.h>
#include <shellapi.h>
#include <commdlg.h>
#include <atomic>
#include <mutex>
#include <string>
#include <vector>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <algorithm>
#include "pet.h"
#include "whale_art.h"     // 鲸鱼娘：纯代码绘制的矢量角色（340x310 逻辑画布）

using namespace Gdiplus;
using std::min;
using std::max;

static const int kW = 340, kH = 310;              // 逻辑画布（所有绘制坐标都按这套）
// 三档桌面显示尺寸：小 / 中 / 大（默认是原来的 1/3，保持老用户习惯）
enum PetSize { PET_SIZE_SMALL = 0, PET_SIZE_MEDIUM = 1, PET_SIZE_LARGE = 2 };
static const float kSizeScales[3] = { 0.24f, 1.0f / 3.0f, 0.50f };
static const wchar_t* kSizeNames[3] = { L"小", L"中", L"大" };
static int g_sizeIdx = PET_SIZE_MEDIUM;
static float g_petScale = kSizeScales[PET_SIZE_MEDIUM];
static int g_outW = (int)(kW * g_petScale + 0.5f);
static int g_outH = (int)(kH * g_petScale + 0.5f);
static bool g_petSizeWindowSync = false;   // 切档后下一帧校正窗口位置/尺寸
static const wchar_t* kClass = L"DesktopPetCat";
static const float kPi = 3.14159265f;
static const float kTapDur = 0.115f;              // 单次敲键抬落时长：短促有力，打字快时也不拖沓
static const float kTypeLift = 21.0f;             // 敲键时爪子抬起高度（逻辑像素，输出约 7px）

// 布局锚点
static const float CAT_CX = 112.0f;
static const float HEAD_CY = 92.0f;
// 小橘猫：整只猫 + 键盘鼠标整体下移，让猫身和桌面外设一起贴住画布底部（上方留给状态气泡）
static const float kCatDrop = (float)kH - 243.0f;

// ---------------------------------------------------------------- 颜色 / 几何小工具
static inline Color Col(int a, int r, int g, int b) {
    return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b);
}
static inline float ClampF(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

static void AddRoundRect(GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (r <= 0.0f) { p.AddRectangle(RectF(x, y, w, h)); return; }
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180.0f, 90.0f);
    p.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    p.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    p.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}
static void FillRound(Graphics& g, Brush* b, float x, float y, float w, float h, float r) {
    GraphicsPath p;
    AddRoundRect(p, x, y, w, h, r);
    g.FillPath(b, &p);
}
static void DrawRound(Graphics& g, Pen* pen, float x, float y, float w, float h, float r) {
    GraphicsPath p;
    AddRoundRect(p, x, y, w, h, r);
    g.DrawPath(pen, &p);
}
static void FillEllipseC(Graphics& g, Brush* b, float cx, float cy, float rx, float ry) {
    g.FillEllipse(b, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
}
static void DrawEllipseC(Graphics& g, Pen* pen, float cx, float cy, float rx, float ry) {
    g.DrawEllipse(pen, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
}
static void DrawHeart(Graphics& g, Brush* b, float cx, float cy, float s) {
    GraphicsPath p;
    p.AddBezier(PointF(cx, cy + s * 0.95f), PointF(cx - s * 1.45f, cy - s * 0.05f),
                PointF(cx - s * 0.85f, cy - s * 1.05f), PointF(cx, cy - s * 0.32f));
    p.AddBezier(PointF(cx, cy - s * 0.32f), PointF(cx + s * 0.85f, cy - s * 1.05f),
                PointF(cx + s * 1.45f, cy - s * 0.05f), PointF(cx, cy + s * 0.95f));
    p.CloseFigure();
    g.FillPath(b, &p);
}
static void DrawTextRect(Graphics& g, const wchar_t* text, const Font& font, Brush* brush,
                         float x, float y, float w, float h,
                         StringAlignment align = StringAlignmentCenter) {
    StringFormat sf;
    sf.SetAlignment(align);
    sf.SetLineAlignment(StringAlignmentCenter);
    sf.SetFormatFlags(StringFormatFlagsNoWrap);
    g.DrawString(text, -1, &font, RectF(x, y, w, h), &sf, brush);
}

// ---------------------------------------------------------------- 全局状态
struct HeartFx { float x, y, vy, life, maxLife, size, seed; };
struct SparkFx { float x, y, vx, vy, life, maxLife; };
struct CharFx  { wchar_t ch; float x, y, vy, life, maxLife, size; int r, g, b; };

enum PetCmd {
    CMD_FEED = 1,
    CMD_PET,
    CMD_SLEEP,
    CMD_SYNC,
    CMD_TOPMOST,
    CMD_SET_LOGO,
    CMD_CLEAR_LOGO,
    CMD_SIZE_SMALL,
    CMD_SIZE_MEDIUM,
    CMD_SIZE_LARGE,
    CMD_SKIN_CAT,
    CMD_SKIN_WHALE,
    CMD_ABOUT,
    CMD_EXIT,
    // 动画调节（右键菜单；与主程序面板共用 pet.ini 里的 anim_* 配置）
    CMD_ANIM_PAUSE = 200,
    CMD_ANIM_AUTOACT,
    CMD_ANIM_SPD0, CMD_ANIM_SPD1, CMD_ANIM_SPD2, CMD_ANIM_SPD3,
    CMD_ANIM_AMP0, CMD_ANIM_AMP1, CMD_ANIM_AMP2,
    CMD_ANIM_HAIR, CMD_ANIM_TAIL, CMD_ANIM_BLINK, CMD_ANIM_FIN, CMD_ANIM_STEAM,
    CMD_ANIM_PRANK,
    CMD_ANIM_ROAM,
    CMD_WHALE_SWIM
};

// 鲸鱼娘的动画参数（pet.ini 的 anim_* 键；主程序面板与宠物右键菜单都可调整，实时生效）
struct WhaleAnimCfg {
    float speed = 1.0f;       // 动画速度 0.3 ～ 2.5
    float amp = 1.0f;         // 动作幅度 0.3 ～ 2.0
    bool paused = false;      // 暂停动画（定格）
    bool autoAct = true;      // 待机自动表演（转圈跳 / 摇摆舞）
    bool hair = true;         // 头发飘动
    bool tail = true;         // 尾巴摆动
    bool blink = true;        // 自动眨眼
    bool fin = true;          // 鱼鳍扇动
    bool steam = true;        // 海洋气泡（角色周围漂浮的气泡粒子）
    bool prank = true;        // 没人陪她玩时会走到图标面前把图标踢飞，哄好后去摆回原位
    bool roam = true;         // 平时在桌面上全屏自由溜达
};

static const float kWhaleCleanupInterval = 300.0f; // 每 5 分钟自动变身为小鲸鱼，把被踢乱的图标逐个摆回去

struct AppState {
    HWND hwnd = nullptr;
    int winX = 0, winY = 0;
    bool hasSavedPos = false;
    bool topmost = true;
    bool syncOn = true;
    bool manualSleep = false;
    bool autoSleep = false;
    bool sleeping = false;
    float sleepW = 0.0f;
    float mood = 80.0f;
    float moodTimer = 0.0f;
    int skin = 0;                // 0 = 小橘猫（默认），1 = 鲸鱼娘

    // 鲸鱼娘动作：跳跃/转圈表演 + 待机自动动作 + 拖动惯性
    float whaleJumpT = 9.0f;     // <1 表示正在表演（0..1），>=1 空闲
    int   whaleJumpKind = 0;     // 0 转圈跳 1 摇摆舞 2 生气跺脚 3 旋风打乱 4 飞踢 5 魔法复原 6 伸懒腰
    float whaleNextAct = 2.8f;   // 待机自动表演倒计时
    float whaleDragVel = 0.0f;   // 拖动时横向速度，给立绘摆动惯性
    WhaleAnimCfg anim;           // 矢量动画参数（可调）
    float whaleAnimT = 0.0f;     // 已乘速度的动画时间（暂停时冻结）

    // 鲸鱼娘：全屏溜达 + 没人陪时走到图标前飞踢
float playIdle = 0.0f;       // 距上次陪玩 / 奖励的秒数
    int   prankStage = 0;        // 0 乖巧 1 闹别扭 2 去踢图标 3 等你哄 4 复原中 5 摆好得意
    float prankTimer = 0.0f;     // 阶段计时 / 得意收尾计时
    int   prankCount = 0;        // 本轮已踢飞图标数
    float prankAngryW = 0.0f;    // 生气鼓脸权重（平滑过渡）
    float prankRestoreT = 0.0f;  // 复原动画剩余时长
    // 溜达（窗口浮点位置 + 路径）；roamMode：0 歇脚 1 随机溜达 2 走向图标 3 站定飞踢中 4 踢完停顿
    float roamX = 0.0f, roamY = 0.0f;        // 窗口左上角浮点坐标（与 s.winX/winY 同步）
    float roamTX = 0.0f, roamTY = 0.0f;      // 当前去处（窗口左上角目标）
    float roamWait = 0.0f;                   // 歇脚 / 踢完停顿剩余时间
    float roamWalkW = 0.0f;                  // 走路权重 0..1（驱动小碎步、身体前倾）
    float roamFace = 0.0f;                   // 水平行进朝向 -1..1（平滑）
    float roamPauseT = 0.0f;                 // 交互 / 拖动后暂时不溜达的剩余时间
    int   roamMode = 0;
    int   roamTargetIdx = -1;                // 正在走向 / 刚踢完的图标（DesktopIcons 下标）
    bool  roamKickSent = false;              // 本次飞踢是否已发出动作（对齐踢腿最高点）
    float roamKickDX = 1.0f, roamKickDY = 0.0f; // 踢飞方向（脚边 → 图标）
    bool  roamInited = false;
    // 鲸鱼变身：变成小鲸鱼在桌面上游动一段时间后变回鲸鱼娘
    bool  whaleForm = false;          // true = 当前是鲸鱼形态
    float whaleFormT = 0.0f;          // 已游动时间
    float whaleFormDur = 9.0f;        // 本次游动总时长（秒）
    float whaleSwimX0 = 0.0f, whaleSwimX1 = 0.0f;   // 起点 / 终点窗口 x
    float whaleSwimBaseY = 0.0f;      // 游动中线 y
    float whaleSwimAmp = 22.0f;       // 上下起伏幅度
    float whaleSwimPhase = 0.0f;      // 起伏相位
    int   whaleSwimDir = 1;           // 1 向右，-1 向左
    float whaleNextSwim = kWhaleCleanupInterval;      // 下次自动变身倒计时（每 5 分钟一轮：变身小鲸鱼逐个整理图标）
    bool  whaleCleanup = false;       // 本次小鲸鱼形态是「逐个摆回图标」整理模式
    bool  whaleCleanupEnding = false; // 整理完成，收尾倒计时准备变回鲸鱼娘
    int   whaleCleanupIdx = -1;       // 当前正在前往/复原的图标下标
    float whaleCleanupWait = 0.0f;    // 整理模式停顿计时
    std::vector<int> whaleRestoreQueue; // 待逐个摆回的图标下标队列
    bool  menuOpen = false;                  // 右键菜单开着时先别溜达

    // 拖动
    bool dragging = false;
    bool dragMoved = false;
    POINT dragStartCursor = {};
    int dragStartWinX = 0, dragStartWinY = 0;

    // 动画
    float time = 0.0f;
    float wt = 0.0f, wm = 0.0f, wv = 0.0f;   // 打字 / 鼠标 / 看电视 权重
    // 音乐律动：系统输出有声音时鲸鱼娘跟着节拍跳舞（声音停了平滑收住）
    float musicW = 0.0f;          // 跳舞权重 0..1
    float musicHold = 0.0f;       // 短暂静音保持（切歌/停顿不立刻停舞）
    float audioLevel = 0.0f;      // 平滑后的音量 0..1
    float audioAvg = 0.0f;        // 慢速音量基线（用来识别重音）
    float musicBeat = 0.0f;       // 节拍脉冲 0..1（衰减）
    float musicBeatCd = 0.0f;     // 节拍触发冷却
    float musicDanceT = 0.0f;     // 律动相位时间
    float musicSway = 0.0f;       // 左右摇摆 -1..1（踩拍交替）
    int   musicSide = 1;          // 下一拍摆向
    int mode = -1;
    float petTimer = 0.0f, petW = 0.0f;
    float feedTimer = 0.0f, feedW = 0.0f;
    float bubbleT = 0.0f, bubbleA = 0.0f;
    std::wstring bubbleText;
    float blinkTimer = 2.0f, blinkT = 0.0f;

    // 打字：每只爪子各自跑一次抬落相位（0..1，>=1 表示不在敲击），敲得越快 typeEnergy 越高
    int lastKeyCount = 0;
    float tapPhaseL = 9.0f, tapPhaseR = 9.0f;
    int tapPaw = 0;
    float typeEnergy = 0.0f;
    float codeScroll = 0.0f, codeScrollTarget = 0.0f;

    // 鼠标
    float mouseVecX = 0.0f, mouseVecY = 0.0f;
    float petMouseX = 0.0f, petMouseY = 0.0f;
    float lookX = 0.0f, lookY = 0.0f;

    // 特效
    std::vector<HeartFx> hearts;
    std::vector<SparkFx> sparks;
    std::vector<CharFx> chars;
    float heartSpawn = 0.0f, noteSpawn = 0.0f, zzzSpawn = 0.0f;

    // 托盘
    HICON icon = nullptr;
    UINT taskbarCreatedMsg = 0;
    LARGE_INTEGER qpf = {}, prevQ = {};
};
static AppState s;
static inline float PetCenterX() { return s.skin == 1 ? 170.0f : CAT_CX; }
static inline float PetHeadY() { return s.skin == 1 ? 92.0f : (HEAD_CY + kCatDrop); }

// ---------------------------------------------------------------- 后台活动探测
static std::atomic<int>   g_keyCount{ 0 };
static std::atomic<DWORD> g_lastKeyTick{ 0 };
static std::atomic<DWORD> g_lastMouseTick{ 0 };
static std::atomic<int>   g_mouseDx{ 0 };
static std::atomic<int>   g_mouseDy{ 0 };
static std::atomic<int>   g_hookX{ 0 };
static std::atomic<int>   g_hookY{ 0 };
static std::atomic<int>   g_audioPeak{ 0 };   // 0..10000
static std::atomic<int>   g_watching{ 0 };
static std::atomic<bool>  g_quit{ false };
static std::atomic<bool>  g_exitRequested{ false };   // 桌宠右键菜单点了「退出」→ 通知主程序关闭「桌面宠物」总开关

// 鲸鱼娘溜达/踢图标：宠物线程 → 主循环的单槽动作队列（主循环每帧 PrankPoll 取走）
static std::atomic<int>    g_prankAction{ 0 };        // pet::PrankAction，0 = 无
static std::atomic<int>    g_prankKickIdx{ -1 };      // 要踢飞的图标下标
static std::atomic<int>    g_prankRestoreIdx{ -1 };   // 要单独复原的图标下标
static std::atomic<float>  g_prankKickDirX{ 1.0f };   // 踢飞方向（鲸鱼娘脚边 → 图标）
static std::atomic<float>  g_prankKickDirY{ 0.0f };
static std::atomic<bool>   g_prankIconsDirty{ false }; // 发出过踢飞且尚未复原（宠物意外退出时主循环据此兜底复原）
// 主循环定期刷新的「可踢图标」快照（宠物线程读取）
static std::mutex g_iconTargetsMutex;
static std::vector<pet::PrankIconInfo> g_iconTargets;
static std::vector<pet::PrankIconInfo> SnapshotIconTargets() {
    std::lock_guard<std::mutex> lk(g_iconTargetsMutex);
    return g_iconTargets;
}
using pet::PRANK_NONE;
using pet::PRANK_KICK_AT;
using pet::PRANK_RESTORE;
using pet::PRANK_RESTORE_ONE;

// WASAPI 接口 GUID（手写，避免 MinGW 下 __uuidof 兼容问题）
static const CLSID kClsidMMDeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const IID   kIIDIMMDeviceEnumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const IID   kIIDIAudioMeterInfo     = { 0xc02216f6, 0x8c67, 0x4b5b, { 0x9d, 0x00, 0xd0, 0x08, 0xe7, 0x3e, 0x00, 0x64 } };

static bool IsShellClass(const wchar_t* cls) {
    static const wchar_t* kShell[] = {
        L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
        L"Windows.UI.Core.CoreWindow", L"MultitaskingViewFrame", L"ForegroundStaging",
        L"XamlExplorerHostIslandWindow", L"ApplicationManager_ImmersiveShellWindow",
        L"DesktopWindowXamlSource", L"#32768"
    };
    for (const wchar_t* c : kShell) {
        if (wcscmp(cls, c) == 0) return true;
    }
    return false;
}

static bool IsFullscreenWindow(HWND fg) {
    if (IsIconic(fg)) return false;
    RECT r = {};
    if (!GetWindowRect(fg, &r)) return false;
    if (r.right - r.left < 200 || r.bottom - r.top < 150) return false;
    HMONITOR hm = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi = { sizeof(mi) };
    if (!GetMonitorInfoW(hm, &mi)) return false;
    const RECT& m = mi.rcMonitor;
    const int tol = 2;
    return r.left <= m.left + tol && r.top <= m.top + tol &&
           r.right >= m.right - tol && r.bottom >= m.bottom - tol;
}

static bool IsMediaClass(const wchar_t* cls) {
    static const wchar_t* kMedia[] = {
        L"PotPlayerMini64", L"PotPlayerMini", L"PotPlayer64", L"PotPlayer",
        L"VLC", L"mpv", L"MPC-BH", L"MPC-HC", L"QQLive", L"QQLiveMainWnd",
        L"Bilibili", L"bilibili", L"Youku", L"iqiyi", L"Qt5QWindowIcon",
        L"Qt6QWindowIcon", L"Chrome_WidgetWin_1", L"MozillaWindowClass",
        L"ApplicationFrameWindow", L"CloudMusic"
    };
    for (const wchar_t* c : kMedia) {
        if (wcsstr(cls, c) != nullptr) return true;
    }
    return false;
}

static bool TitleLooksLikeVideo(const wchar_t* title) {
    static const wchar_t* kKw[] = {
        L"youtube", L"bilibili", L"哔哩哔哩", L"netflix", L"腾讯视频", L"爱奇艺",
        L"优酷", L"播放", L"直播", L"twitch", L"视频", L"vlc", L"potplayer",
        L"mpv", L"电影", L"电视剧", L"番剧", L"动画", L"云音乐", L"音乐"
    };
    std::wstring low;
    for (const wchar_t* p = title; *p; ++p) low.push_back((wchar_t)towlower(*p));
    for (const wchar_t* k : kKw) {
        std::wstring kw;
        for (const wchar_t* p = k; *p; ++p) kw.push_back((wchar_t)towlower(*p));
        if (low.find(kw) != std::wstring::npos) return true;
    }
    return false;
}

static bool IsWatchingVideo(int audioPeak) {
    HWND fg = GetForegroundWindow();
    if (!fg || !IsWindowVisible(fg)) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    if (pid == GetCurrentProcessId()) return false;
    wchar_t cls[128] = {};
    GetClassNameW(fg, cls, 128);
    if (IsShellClass(cls)) return false;
    if (IsFullscreenWindow(fg)) return true;      // 全屏窗口：电影 / 全屏视频 / 游戏，都算在「看电视」
    if (audioPeak > 60) {                          // 有声音在放
        if (IsMediaClass(cls)) return true;
        wchar_t title[256] = {};
        GetWindowTextW(fg, title, 256);
        if (TitleLooksLikeVideo(title)) return true;
    }
    return false;
}

// 桌面是否正被全屏窗口盖住（即使前台暂时是我们自己的桌面/小组件窗口也检查，
// 避免全屏视频/游戏盖住桌面时鲸鱼娘还在背后偷偷踢图标）。
static bool HasFullscreenCover() {
    HWND fg = GetForegroundWindow();
    if (fg && IsWindowVisible(fg)) {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        if (pid != GetCurrentProcessId()) {
            wchar_t cls[128] = {};
            GetClassNameW(fg, cls, 127);
            if (!IsShellClass(cls) && IsFullscreenWindow(fg)) return true;
        }
    }
    // 从 z 序最上层往下找第一个普通外部窗口：它铺满显示器才算「全屏覆盖」。
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!IsWindowVisible(w) || IsIconic(w)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (pid == GetCurrentProcessId()) continue;
        wchar_t cls[128] = {};
        if (!GetClassNameW(w, cls, 127)) continue;
        if (IsShellClass(cls)) continue;
        const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) continue;
        if (IsFullscreenWindow(w)) return true;
        break;
    }
    return false;
}

static LRESULT CALLBACK KeyboardHookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN)) {
        g_keyCount.fetch_add(1);
        g_lastKeyTick.store(GetTickCount());
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static LRESULT CALLBACK MouseHookProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        MSLLHOOKSTRUCT* ms = (MSLLHOOKSTRUCT*)lp;
        if (wp == WM_MOUSEMOVE) {
            const int x = (int)ms->pt.x, y = (int)ms->pt.y;
            const int dx = x - g_hookX.exchange(x);
            const int dy = y - g_hookY.exchange(y);
            if (dx != 0 || dy != 0) {
                g_mouseDx.fetch_add(dx);
                g_mouseDy.fetch_add(dy);
                g_lastMouseTick.store(GetTickCount());
            }
        } else if (wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN) {
            g_lastMouseTick.store(GetTickCount());
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

static DWORD WINAPI HookThread(LPVOID) {
    POINT p = {};
    if (GetCursorPos(&p)) { g_hookX.store((int)p.x); g_hookY.store((int)p.y); }
    HHOOK hk = SetWindowsHookExW(WH_KEYBOARD_LL, KeyboardHookProc, nullptr, 0);
    HHOOK hm = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, nullptr, 0);
    MSG msg;
    // 进程内启动/退出：g_quit 置位后主动结束线程并卸载钩子，避免重启宠物时重复挂钩
    while (!g_quit.load()) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, 20, QS_ALLINPUT);
    }
    if (hk) UnhookWindowsHookEx(hk);
    if (hm) UnhookWindowsHookEx(hm);
    return 0;
}

static DWORD WINAPI MonitorThread(LPVOID) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* en = nullptr;
    CoCreateInstance(kClsidMMDeviceEnumerator, nullptr, CLSCTX_ALL, kIIDIMMDeviceEnumerator, (void**)&en);
    IMMDevice* dev = nullptr;
    IAudioMeterInformation* meter = nullptr;
    DWORD lastProbe = 0;
    while (!g_quit.load()) {
        const DWORD now = GetTickCount();
        if (en) {
            if (!meter && (now - lastProbe > 1200)) {
                lastProbe = now;
                if (dev) { dev->Release(); dev = nullptr; }
                if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) && dev) {
                    if (FAILED(dev->Activate(kIIDIAudioMeterInfo, CLSCTX_ALL, nullptr, (void**)&meter)))
                        meter = nullptr;
                }
            }
            if (meter) {
                float peak = 0.0f;
                if (SUCCEEDED(meter->GetPeakValue(&peak))) {
                    int v = (int)(peak * 10000.0f);
                    if (v < 0) v = 0;
                    if (v > 10000) v = 10000;
                    g_audioPeak.store(v);
                } else {
                    meter->Release();
                    meter = nullptr;
                    if (dev) { dev->Release(); dev = nullptr; }
                    g_audioPeak.store(0);
                }
            }
        }
        g_watching.store((IsWatchingVideo(g_audioPeak.load()) || HasFullscreenCover()) ? 1 : 0);
        Sleep(70);
    }
    if (meter) meter->Release();
    if (dev) dev->Release();
    if (en) en->Release();
    CoUninitialize();
    return 0;
}

// ---------------------------------------------------------------- 字体
static FontFamily* g_ff = nullptr;
static Font* g_fBubble = nullptr;
static Font* g_fClock = nullptr;
static Font* g_fSmall = nullptr;
static Font* g_fZ = nullptr;
static Font* g_fNote = nullptr;
static Font* g_fTiny = nullptr;
static Font* g_fTinySizes[3] = { nullptr, nullptr, nullptr };  // 小/中/大三档气泡字体
static Bitmap* g_deskLogo = nullptr;   // 用户上传到办公桌前挡板上的 Logo（GDI+ 位图）

static void InitFonts() {
    if (g_ff) return;      // 进程内可能多次启停宠物，字体只创建一次
    g_ff = new FontFamily(L"Microsoft YaHei");
    if (g_ff->GetLastStatus() != Ok) {
        delete g_ff;
        g_ff = new FontFamily(L"Segoe UI");
        if (g_ff->GetLastStatus() != Ok) { delete g_ff; g_ff = new FontFamily(L"Arial"); }
    }
    g_fBubble = new Font(g_ff, 13.0f, FontStyleRegular, UnitPixel);
    g_fClock = new Font(g_ff, 22.0f, FontStyleBold, UnitPixel);
    g_fSmall = new Font(g_ff, 9.0f, FontStyleRegular, UnitPixel);
    g_fZ = new Font(g_ff, 16.0f, FontStyleBold, UnitPixel);
    g_fNote = new Font(g_ff, 15.0f, FontStyleBold, UnitPixel);
    const float tinySizes[3] = { 8.0f, 10.0f, 14.0f };
    for (int i = 0; i < 3; ++i)
        g_fTinySizes[i] = new Font(g_ff, tinySizes[i], FontStyleRegular, UnitPixel);
    g_fTiny = g_fTinySizes[PET_SIZE_MEDIUM];
}

// ---------------------------------------------------------------- 显示器画面
static void DrawScreen(Graphics& g, float x, float y, float w, float h) {
    const float t = s.time;
    GraphicsState st = g.Save();
    g.SetClip(RectF(x, y, w, h));

    // 基础层：待机桌面 + 时钟
    {
        LinearGradientBrush lg(PointF(x, y), PointF(x + w, y + h), Col(255, 24, 36, 72), Col(255, 58, 42, 108));
        g.FillRectangle(&lg, x, y, w, h);
        SolidBrush glow(Col(46, 120, 180, 255));
        FillEllipseC(g, &glow, x + w * 0.78f, y + h * 0.20f, 32.0f, 22.0f);
        SolidBrush glow2(Col(34, 255, 170, 120));
        FillEllipseC(g, &glow2, x + w * 0.18f, y + h * 0.82f, 34.0f, 24.0f);

        SYSTEMTIME stt;
        GetLocalTime(&stt);
        wchar_t tb[16];
        std::swprintf(tb, 16, L"%02d:%02d", stt.wHour, stt.wMinute);
        SolidBrush wb(Col(255, 255, 255, 255));
        DrawTextRect(g, tb, *g_fClock, &wb, x, y + h * 0.20f, w, 28.0f);
        wchar_t db[32];
        std::swprintf(db, 32, L"%d月%d日", (int)stt.wMonth, (int)stt.wDay);
        SolidBrush db2(Col(205, 212, 226, 255));
        DrawTextRect(g, db, *g_fSmall, &db2, x, y + h * 0.53f, w, 14.0f);

        // 任务栏
        SolidBrush bar(Col(170, 14, 18, 36));
        g.FillRectangle(&bar, x, y + h - 9.0f, w, 9.0f);
        SolidBrush dot(Col(230, 150, 200, 255));
        FillRound(g, &dot, x + 5.0f, y + h - 6.5f, 4.0f, 4.0f, 1.0f);
        FillRound(g, &dot, x + 12.0f, y + h - 6.5f, 4.0f, 4.0f, 1.0f);
        SolidBrush tm(Col(220, 200, 210, 230));
        wchar_t tmb[16];
        std::swprintf(tmb, 16, L"%02d:%02d", (int)stt.wHour, (int)stt.wMinute);
        DrawTextRect(g, tmb, *g_fSmall, &tm, x + w - 46.0f, y + h - 9.0f, 42.0f, 9.0f, StringAlignmentFar);
    }

    // 打字：代码编辑器（行随敲击滚动）
    if (s.wt > 0.01f) {
        const int a = (int)(255 * s.wt);
        SolidBrush bg(Col(a, 24, 28, 44));
        g.FillRectangle(&bg, x, y, w, h);
        SolidBrush title(Col(a, 38, 44, 66));
        g.FillRectangle(&title, x, y, w, 12.0f);
        SolidBrush tdot(Col(a, 255, 96, 96));
        FillEllipseC(g, &tdot, x + 6.0f, y + 6.0f, 2.2f, 2.2f);
        SolidBrush tdot2(Col(a, 255, 196, 84));
        FillEllipseC(g, &tdot2, x + 12.0f, y + 6.0f, 2.2f, 2.2f);
        SolidBrush tdot3(Col(a, 96, 210, 130));
        FillEllipseC(g, &tdot3, x + 18.0f, y + 6.0f, 2.2f, 2.2f);
        const float rowH = 8.5f;
        const float scroll = std::fmod(s.codeScroll, rowH);
        const int baseRow = (int)(s.codeScroll / rowH);
        const Color pal[4] = { Col(a, 110, 170, 255), Col(a, 126, 220, 150), Col(a, 240, 190, 110), Col(a, 220, 130, 220) };
        for (int i = -1; i < 8; ++i) {
            const int row = baseRow + i;
            const float ry = y + 15.0f + i * rowH - scroll;
            if (ry < y + 11.0f || ry > y + h - 2.0f) continue;
            const int seg = ((row * 37) % 4 + 4) % 4;
            const float indent = 4.0f + (float)(((row * 17) % 3) * 6);
            const float len = 26.0f + (float)((row * 53) % 60);
            SolidBrush line(pal[seg]);
            FillRound(g, &line, x + indent, ry, len, 4.2f, 2.0f);
            if (((row * 29) % 3) == 0) {
                SolidBrush l2(pal[(seg + 1) % 4]);
                FillRound(g, &l2, x + indent + len + 4.0f, ry, 16.0f + (float)((row * 11) % 18), 4.2f, 2.0f);
            }
        }
        if (std::fmod(t, 1.0f) < 0.55f) {
            SolidBrush cur(Col(a, 235, 240, 255));
            g.FillRectangle(&cur, x + 10.0f, y + h - 15.0f, 2.0f, 8.0f);
        }
    }

    // 鼠标：浅色桌面 + 窗口 + 跟着动的光标
    if (s.wm > 0.01f) {
        const int a = (int)(255 * s.wm);
        LinearGradientBrush lg(PointF(x, y), PointF(x, y + h), Col(a, 226, 236, 248), Col(a, 190, 208, 232));
        g.FillRectangle(&lg, x, y, w, h);
        SolidBrush ic(Col(a, 120, 150, 200));
        for (int i = 0; i < 3; ++i)
            FillRound(g, &ic, x + 6.0f + i * 16.0f, y + 7.0f, 11.0f, 11.0f, 2.5f);
        SolidBrush win(Col(a, 252, 253, 255));
        FillRound(g, &win, x + 22.0f, y + 24.0f, 70.0f, 44.0f, 4.0f);
        SolidBrush wbar(Col(a, 88, 140, 240));
        FillRound(g, &wbar, x + 22.0f, y + 24.0f, 70.0f, 10.0f, 4.0f);
        SolidBrush ln(Col(a, 176, 190, 214));
        for (int i = 0; i < 3; ++i)
            FillRound(g, &ln, x + 28.0f, y + 40.0f + i * 8.0f, 48.0f - i * 9.0f, 4.0f, 2.0f);
        const float cx = x + w * 0.62f + s.petMouseX * 2.6f;
        const float cy = y + h * 0.66f + s.petMouseY * 2.2f;
        GraphicsPath arrow;
        arrow.AddLine(PointF(cx, cy), PointF(cx, cy + 13.0f));
        arrow.AddLine(PointF(cx, cy + 13.0f), PointF(cx + 3.4f, cy + 9.6f));
        arrow.AddLine(PointF(cx + 3.4f, cy + 9.6f), PointF(cx + 8.6f, cy + 10.2f));
        arrow.CloseFigure();
        SolidBrush ab(Col(a, 30, 36, 52));
        g.FillPath(&ab, &arrow);
        Pen aw(Col(a, 255, 255, 255), 1.2f);
        aw.SetLineJoin(LineJoinRound);
        g.DrawPath(&aw, &arrow);
    }

    // 看电视：彩色动画 + 屏幕闪烁
    if (s.wv > 0.01f) {
        const int a = (int)(255 * s.wv);
        LinearGradientBrush sky(PointF(x, y), PointF(x, y + h), Col(a, 255, 186, 110), Col(a, 255, 104, 150));
        g.FillRectangle(&sky, x, y, w, h);
        SolidBrush sun(Col(a, 255, 240, 150));
        FillEllipseC(g, &sun, x + w * 0.78f, y + h * 0.24f, 10.0f, 10.0f);
        SolidBrush cloud(Col((int)(a * 0.85f), 255, 255, 255));
        for (int i = 0; i < 2; ++i) {
            const float dir = i ? -1.0f : 1.0f;
            const float cx = x + std::fmod(i * 62.0f + t * 8.0f * dir + 400.0f, w + 44.0f) - 22.0f;
            const float cy = y + 13.0f + i * 12.0f;
            FillEllipseC(g, &cloud, cx, cy, 11.0f, 5.0f);
            FillEllipseC(g, &cloud, cx + 8.0f, cy - 2.0f, 8.0f, 5.0f);
        }
        SolidBrush hill(Col(a, 110, 200, 120));
        FillEllipseC(g, &hill, x + w * 0.28f, y + h + 12.0f, 58.0f, 32.0f);
        SolidBrush hill2(Col(a, 80, 178, 110));
        FillEllipseC(g, &hill2, x + w * 0.82f, y + h + 16.0f, 54.0f, 32.0f);
        const float bx = x + w * 0.5f + std::sin(t * 2.6f) * 32.0f;
        const float by = y + h - 16.0f - std::fabs(std::sin(t * 5.2f)) * 24.0f;
        SolidBrush ball(Col(a, 255, 255, 255));
        FillEllipseC(g, &ball, bx, by, 7.2f, 7.2f);
        SolidBrush ballS(Col(a, 240, 80, 100));
        FillEllipseC(g, &ballS, bx, by, 7.2f, 2.3f);
        FillEllipseC(g, &ballS, bx, by, 2.3f, 7.2f);
        const int fa = (int)(std::fabs(std::sin(t * 9.3f)) * 26.0f * s.wv);
        SolidBrush fl(Col(fa, 255, 255, 255));
        g.FillRectangle(&fl, x, y, w, h);
    }

    g.Restore(st);
}

// ---------------------------------------------------------------- 鲸鱼娘（纯代码矢量绘制，见 whale_art.h）
// 不再加载任何位图立绘：角色由 GDI+ 路径/渐变逐层绘制，所有动作都由可调的动画参数驱动。
static void DrawWhalePet(Graphics& g) {
    const float t = s.whaleAnimT;                 // 已乘速度、暂停时冻结的动画时间
    const float amp = s.anim.amp;
    const float wt = s.wt, wm = s.wm, wv = s.wv;
    const float petW = s.petW, sleepW = s.sleepW, feedW = s.feedW;
    const bool paused = s.anim.paused;
    const float breath = paused ? 0.0f : std::sin(t * 2.2f);
    // 音乐律动：跟着节拍左右摇摆 / 弹跳 / 抬手 / 交替抬脚
    const float musicW = paused ? 0.0f : ClampF(s.musicW, 0.0f, 1.0f);
    const float mBeat = ClampF(s.musicBeat, 0.0f, 1.0f);
    const float mSway = ClampF(s.musicSway, -1.0f, 1.0f);
    const float mT = s.musicDanceT;
    auto tapWave = [](float ph) {
        return ph >= 1.0f ? 0.0f : std::sin(kPi * ClampF(ph, 0.0f, 1.0f));
    };
    const float boost = 1.0f + 0.55f * s.typeEnergy;
    const float tapPulse = max(tapWave(s.tapPhaseL), tapWave(s.tapPhaseR)) * wt * boost;

    // ---- 动作表演（点击/摸头/喂食/定时自动触发）：转圈跳 or 摇摆舞
    const bool acting = !paused && s.whaleJumpT < 1.0f;
    const float jp = acting ? ClampF(s.whaleJumpT, 0.0f, 1.0f) : 0.0f;
    const float arc = acting ? std::sin(kPi * jp) : 0.0f;
    const float jumpAmp = min(amp, 1.3f);         // 跳太高会顶出画布，略作限幅
    float jumpY = -20.0f * arc * jumpAmp;
    float spinDeg = 0.0f;
    float danceDeg = 0.0f;
    float squash = 0.0f;
    float spinScale = 1.0f;
    float kickDeg = 0.0f;        // 飞踢：右腿踢出角度（度）
    float kickLDeg = 0.0f;       // 飞踢：左腿踢出角度（度）
    float legActL = 0.0f, legActR = 0.0f;       // 表演动作里的腿部摆动（度）
    float legActLiftL = 0.0f, legActLiftR = 0.0f; // 表演动作里的抬脚高度（像素）
    float happyOverride = -1.0f; // >=0 时强制开心（眯眼）表情
    float armOverride = 99.0f;   // <90 时覆盖手臂参数
    if (acting) {
        const int kind = s.whaleJumpKind;
        if (kind == 0) {
            // 缓入缓出转一整圈：转圈时略微缩小，保证头顶/裙摆不超出窗口被裁切
            const float e = jp < 0.5f ? 2.0f * jp * jp : 1.0f - std::pow(-2.0f * jp + 2.0f, 2.0f) * 0.5f;
            spinDeg = 360.0f * e;
            spinScale = 1.0f - 0.22f * arc;
            const float edge = jp < 0.12f ? (1.0f - jp / 0.12f)
                             : (jp > 0.88f ? (jp - 0.88f) / 0.12f : 0.0f);
            squash = (-0.10f * arc + 0.13f * edge) * jumpAmp;   // 落地压扁、腾空拉长
        } else if (kind == 1) {
            // 开心摇摆舞：左右大幅摆动 + 两次小跳
            danceDeg = 11.0f * std::sin(jp * 4.0f * kPi) * (1.0f - 0.3f * jp) * amp;
            jumpY = -(9.0f + 10.0f * std::abs(std::sin(jp * 2.0f * kPi))) * (1.0f - jp * 0.15f) * jumpAmp;
            squash = -0.08f * arc * jumpAmp;
            // 跳舞时双腿跟着节拍交替外摆 + 抬脚
            const float ds = std::sin(jp * 4.0f * kPi) * (1.0f - 0.3f * jp);
            legActL = 9.0f * ds * amp;
            legActR = -9.0f * ds * amp;
            legActLiftL = std::max(0.0f, ds) * 5.5f * amp;
            legActLiftR = std::max(0.0f, -ds) * 5.5f * amp;
        } else if (kind == 2) {
            // 生气跺脚：原地连跺 + 鼓脸（闹别扭 / 等你哄时）
            const float stomp = std::fabs(std::sin(jp * 5.0f * kPi));
            jumpY = -7.0f * stomp * jumpAmp;
            danceDeg = 16.0f * std::sin(jp * 5.0f * kPi) * amp;
            squash = -0.05f * stomp * jumpAmp;
            armOverride = 0.85f + 0.2f * std::sin(jp * 5.0f * kPi) * amp;
            // 跺脚：左右脚交替抬起再跺下
            const float stp = std::sin(jp * 5.0f * kPi);
            legActL = 7.0f * stp * amp;
            legActR = -7.0f * stp * amp;
            legActLiftL = std::max(0.0f, stp) * 5.5f * amp;
            legActLiftR = std::max(0.0f, -stp) * 5.5f * amp;
        } else if (kind == 3) {
            // 旋风打乱：原地快速转两圈 + 双手甩动（把桌面图标搅乱）
            const float e = jp < 0.5f ? 2.0f * jp * jp : 1.0f - std::pow(-2.0f * jp + 2.0f, 2.0f) * 0.5f;
            spinDeg = 720.0f * e;
            spinScale = 1.0f - 0.16f * arc;
            jumpY = -10.0f * arc * jumpAmp;
            const float edge = jp < 0.10f ? (1.0f - jp / 0.10f)
                             : (jp > 0.90f ? (jp - 0.90f) / 0.10f : 0.0f);
            squash = (-0.07f * arc + 0.10f * edge) * jumpAmp;
            armOverride = 1.25f + 0.25f * std::sin(t * 16.0f) * amp;
            happyOverride = 1.0f;
        } else if (kind == 4) {
            // 飞踢：先蓄力后仰 → 右腿向右踢出 → 收腿（把图标踢歪）
            float outK = 0.0f;
            if (jp >= 0.22f && jp < 0.48f) outK = (jp - 0.22f) / 0.26f;
            else if (jp >= 0.48f && jp < 0.80f) outK = 1.0f;
            else if (jp >= 0.80f) outK = std::max(0.0f, 1.0f - (jp - 0.80f) / 0.20f);
            outK = ClampF(outK, 0.0f, 1.0f);
            const float sm = outK * outK * (3.0f - 2.0f * outK);
            const bool kickLeft = (s.roamKickDX < 0.0f);
            if (kickLeft) {
                kickLDeg = 96.0f * sm * min(amp, 1.25f);   // 左腿向左踢出（换腿，不镜像角色）
                if (jp < 0.22f) danceDeg = 30.0f * std::sin(kPi * 0.5f * (jp / 0.22f)) * min(amp, 1.3f);
                else            danceDeg = -26.0f * outK * min(amp, 1.3f);
            } else {
                kickDeg = -96.0f * sm * min(amp, 1.25f);
                if (jp < 0.22f) danceDeg = -30.0f * std::sin(kPi * 0.5f * (jp / 0.22f)) * min(amp, 1.3f);
                else            danceDeg = 26.0f * outK * min(amp, 1.3f);
            }
            jumpY = -(5.0f + 7.0f * outK) * arc * jumpAmp;
            squash = -0.05f * arc * jumpAmp;
            armOverride = 0.9f * outK + 0.15f * std::sin(t * 2.8f) * amp;
            happyOverride = 0.0f;
        } else if (kind == 5) {
            // 魔法复原：开心转一圈 + 双手上举挥动（把图标摆回原位）
            const float e = jp < 0.5f ? 2.0f * jp * jp : 1.0f - std::pow(-2.0f * jp + 2.0f, 2.0f) * 0.5f;
            spinDeg = 360.0f * e;
            spinScale = 1.0f - 0.16f * arc;
            jumpY = -(8.0f + 8.0f * std::fabs(std::sin(jp * 2.0f * kPi))) * (1.0f - jp * 0.1f) * jumpAmp;
            danceDeg = 7.0f * std::sin(jp * 4.0f * kPi) * (1.0f - 0.3f * jp) * amp;
            squash = -0.06f * arc * jumpAmp;
            armOverride = 1.2f + 0.3f * std::sin(jp * 8.0f * kPi) * amp;
            happyOverride = 1.0f;
            // 魔法复原：开心小跳步，双腿交替轻摆
            const float ms = std::sin(jp * 4.0f * kPi) * (1.0f - 0.3f * jp);
            legActL = 7.0f * ms * amp;
            legActR = -7.0f * ms * amp;
            legActLiftL = std::max(0.0f, ms) * 4.5f * amp;
            legActLiftR = std::max(0.0f, -ms) * 4.5f * amp;
        } else if (kind == 6) {
            // 待机新动作：伸个懒腰（微蹲后拉长、双手举高）
            const float st2 = std::max(0.0f, std::sin(kPi * jp));
            jumpY = -3.5f * st2 * jumpAmp;
            squash = 0.10f * st2 * min(amp, 1.2f);
            danceDeg = 5.0f * st2 * std::sin(jp * 2.0f * kPi) * amp;
            armOverride = 1.15f * st2 + 0.12f * std::sin(t * 2.8f) * amp;
            happyOverride = st2 > 0.55f ? 1.0f : 0.0f;
        }
    }

    // ---- 溜达走路：小碎步上下弹 + 朝行进方向前倾 + 手臂 / 头发 / 尾巴摆动（由 TickWhaleRoam 的 roamWalkW / roamFace 驱动）
    const float walkW = paused ? 0.0f : ClampF(s.roamWalkW, 0.0f, 1.0f);
    const float walkFace = ClampF(s.roamFace, -1.0f, 1.0f);
    const float walkPh = t * 10.5f;
    const float walkBob = -3.2f * std::fabs(std::sin(walkPh)) * walkW * amp;
    const float walkTilt = 4.6f * walkW * walkFace;
    const float walkStep = std::sin(walkPh) * walkW;

    // ---- 腿部动画：待机时双腿错相轻摆（重心左右轻移）＋ 走路时交替外摆抬脚的小碎步 ＋ 开心时小踢腿
    float legLDeg = 0.0f, legRDeg = 0.0f, legLiftL = 0.0f, legLiftR = 0.0f;
    if (!paused) {
        const float idleSwing = std::sin(t * 1.35f);
        legLDeg  = 2.0f * idleSwing * amp;
        legRDeg  = -1.5f * idleSwing * amp;
        legLiftL = std::max(0.0f,  idleSwing) * 1.1f * amp;
        legLiftR = std::max(0.0f, -idleSwing) * 1.1f * amp;
        // 走路：左右腿反相外摆 + 交替抬脚（幅度随 walkW 渐入渐出，停下自然收住）
        const float swing = std::sin(walkPh) * walkW * amp;
        legLDeg  += 12.5f * swing;
        legRDeg  -= 12.5f * swing;
        legLiftL += std::max(0.0f,  std::sin(walkPh)) * 6.2f * walkW * amp;
        legLiftR += std::max(0.0f, -std::sin(walkPh)) * 6.2f * walkW * amp;
        // 被摸头 / 喂食时开心地交替小踢腿
        const float joyLeg = std::sin(t * 9.0f) * (petW + 0.8f * feedW);
        legLDeg  += 5.0f * joyLeg * amp;
        legRDeg  -= 5.0f * joyLeg * amp;
        legLiftL += std::max(0.0f,  joyLeg) * 3.0f * amp;
        legLiftR += std::max(0.0f, -joyLeg) * 3.0f * amp;
        // 音乐律动：踩拍左右交替抬脚 + 外摆
        const float mStep = mSway * musicW;
        legLDeg  += 11.0f * mStep * amp;
        legRDeg  -= 11.0f * mStep * amp;
        legLiftL += std::max(0.0f,  mStep) * 5.2f * amp;
        legLiftR += std::max(0.0f, -mStep) * 5.2f * amp;
    }
    legLDeg += legActL;
    legRDeg += legActR;
    legLiftL += legActLiftL;
    legLiftR += legActLiftR;
    legLDeg  = ClampF(legLDeg, -26.0f, 26.0f);
    legRDeg  = ClampF(legRDeg, -26.0f, 26.0f);
    legLiftL = ClampF(legLiftL, 0.0f, 7.0f);
    legLiftR = ClampF(legLiftR, 0.0f, 7.0f);

    // ---- 待机/互动姿态：呼吸、轻摆、打字弹跳、看视频摇晃、睡觉歪头
    float swayDeg = 2.8f * std::sin(t * 1.35f) + 1.1f * std::sin(t * 2.75f)
                  - 1.8f * wm * (s.lookX / 2.6f)
                  + 1.8f * wv * std::sin(t * 2.8f)
                  + 5.5f * wt * std::sin(t * 7.0f)
                  + 7.0f * petW * std::sin(t * 10.0f)
                  - 9.0f * sleepW
                  + ClampF(-s.whaleDragVel * 1.2f, -14.0f, 14.0f);
    swayDeg = ClampF(swayDeg * amp, -14.0f, 14.0f) + danceDeg * 0.35f + walkTilt
            + (9.5f * mSway + 2.0f * std::sin(mT * 3.1f)) * musicW * amp;
    const float bob = breath * 2.0f * amp + walkBob - (2.4f + 8.0f * mBeat) * musicW * amp;
    const float tapBounce = -6.0f * tapPulse * amp;
    const float happyBounce = (-5.0f * petW * std::abs(std::sin(t * 9.0f))
                              - 4.0f * feedW * std::abs(std::sin(t * 8.0f))
                              - 2.5f * wv * std::abs(std::sin(t * 2.8f))) * amp;
    const float sc = 1.0f + 0.018f * breath * amp + 0.025f * petW
                   - 0.010f * sleepW + 0.016f * tapPulse * amp;
    const float sxScale = sc * (1.0f - squash * 0.55f);
    const float syScale = sc * (1.0f + squash);
    const float dx = s.lookX * 2.2f * wm + s.mouseVecX * 0.14f * wm
                   + 1.5f * wv * std::sin(t * 2.8f) + 2.0f * wt * std::sin(t * 6.5f)
                   + 5.0f * mSway * musicW * amp;
    const float H = 270.0f;

    // ---- 海洋气泡：待机缓缓上浮，表演/摸头时更密集（随动画暂停/热气开关一起冻结/关闭）
    if (s.anim.steam && !paused) {
        static const float kBaseX[6] = { 62.0f, 258.0f, 96.0f, 238.0f, 282.0f, 46.0f };
        for (int i = 0; i < 6; ++i) {
            const float ph = std::fmod(t * 0.26f + (float)i * 0.19f, 1.0f);
            const float bx = kBaseX[i] + std::sin(t * 1.6f + (float)i * 1.7f) * 9.0f * amp;
            const float by = 252.0f - ph * 210.0f;
            const float br = 3.5f + (float)((i * 3) % 5) + 2.0f * arc;
            const float ba = ClampF(std::sin(kPi * ph) * (0.34f + 0.46f * arc + 0.22f * petW), 0.0f, 1.0f);
            if (ba <= 0.02f) continue;
            Pen bp(Col((int)(ba * 210), 132, 198, 255), 1.7f);
            g.DrawEllipse(&bp, bx - br, by - br, br * 2.0f, br * 2.0f);
            SolidBrush hl(Col((int)(ba * 230), 255, 255, 255));
            FillEllipseC(g, &hl, bx - br * 0.35f, by - br * 0.35f, br * 0.28f, br * 0.28f);
        }
    }

    // ---- 把运行时状态翻译成矢量角色的姿态参数
    whaleart::Pose p;
    p.t = t;
    p.amp = amp;
    p.tilt = 0.0f;                                 // 整体倾斜在外层变换里做（含转圈）
    p.squash = 0.0f;                               // 压扁/拉长也在外层变换里做
    p.headTilt = (-8.0f * sleepW + 1.4f * (s.lookX / 2.6f) + 5.0f * petW * std::sin(t * 4.5f)
                  + 2.2f * wv * std::sin(t * 2.8f) + 2.4f * wt * std::sin(t * 6.5f) * (tapWave(s.tapPhaseL) - tapWave(s.tapPhaseR))
                  + ClampF(-s.whaleDragVel * 0.8f, -8.0f, 8.0f)) * min(amp, 1.4f);
    p.headTilt += (4.0f * mSway + 1.6f * mBeat) * musicW * amp;
    p.lookX = ClampF(s.lookX / 2.6f + s.mouseVecX * 0.02f * wm, -1.0f, 1.0f);
    p.lookY = ClampF(s.lookY / 2.2f + s.mouseVecY * 0.02f * wm, -1.0f, 1.0f);
    p.blink = (!paused && s.anim.blink && s.blinkT > 0.0f) ? 1.0f : 0.0f;
    p.happy = max(petW, feedW) > 0.5f ? 1.0f : 0.0f;
    p.sleep = sleepW > 0.5f ? 1.0f : 0.0f;
    p.mouth = ClampF(0.5f * petW + 0.4f * feedW + 0.55f * tapPulse + 0.25f * max(wt, wv)
                     + 0.35f * musicW, 0.0f, 1.0f);
    p.arm = (0.65f * std::sin(t * 2.8f) + 0.9f * wv * std::sin(t * 2.9f) + 0.8f * petW * std::sin(t * 9.0f)) * amp
          + 0.9f * tapPulse + (feedW > 0.3f ? 0.9f : 0.0f);
    if (acting) {
        if (armOverride < 90.0f) p.arm = armOverride;
        if (happyOverride >= 0.0f && petW <= 0.5f && feedW <= 0.5f) p.happy = happyOverride > 0.5f ? 1.0f : 0.0f;
    }
    if (musicW > 0.55f && petW <= 0.5f && feedW <= 0.5f && !s.sleeping) p.happy = 1.0f;
    p.arm = ClampF(p.arm, -1.4f, 1.4f);
    // 捣蛋表情：闹别扭 / 捣蛋 / 等你哄时鼓脸生气；飞踢时尾巴甩得更凶
    p.angry = (s.prankStage >= 1 && s.prankStage <= 3 && !s.sleeping && !paused) ? 1.0f : 0.0f;
    p.kick = (acting && s.whaleJumpKind == 4 && s.roamKickDX >= 0.0f) ? kickDeg : 0.0f;
    p.kickL = (acting && s.whaleJumpKind == 4 && s.roamKickDX < 0.0f) ? kickLDeg : 0.0f;
    p.legL = legLDeg;
    p.legR = legRDeg;
    p.legLiftL = legLiftL;
    p.legLiftR = legLiftR;
    p.tail = std::sin(t * 2.2f + 0.6f) * amp + 0.5f * arc * (s.whaleJumpKind == 1 ? 1.0f : 0.3f);
    if (acting && s.whaleJumpKind == 4) p.tail = 1.4f * std::sin(t * 10.0f) * amp;
    if (s.prankStage >= 1 && s.prankStage <= 3 && !paused) {
        // 生气时尾巴烦躁地小幅快甩
        p.tail = std::sin(t * 7.0f) * 1.1f * amp;
    }
    p.hair = std::sin(t * 1.6f) * amp + 0.55f * walkStep * amp - 0.35f * walkW * walkFace * amp
           + 0.7f * mSway * musicW * amp;
    // 走路时手臂小幅前后摆（右臂随步伐、左臂反相），并带一点驱赶蚊子的活泼感
    p.arm += 0.85f * walkStep * amp;
    // 音乐律动：双手轮流抬高挥舞 + 踩拍外摆
    p.arm += (0.85f * std::sin(mT * 5.2f) + 0.6f * mSway) * musicW * amp;
    p.arm = ClampF(p.arm, -1.4f, 1.4f);
    p.tail += 1.15f * std::sin(walkPh) * walkW * amp + 0.95f * std::sin(mT * 5.2f) * musicW * amp;
    p.fin = std::sin(t * 1.9f + 0.4f) * amp + 0.6f * arc + 0.5f * walkStep
          + 0.45f * mSway * musicW * amp;
    p.steam = 0.55f + 0.35f * std::sin(t * 1.8f);
    if (walkW > 0.02f) {
        p.headTilt += 1.6f * walkStep * amp + 2.2f * walkW * walkFace;
    }
    p.lookX = ClampF(p.lookX + 0.30f * walkW * walkFace, -1.0f, 1.0f);
    p.breath = !paused;
    p.hairOn = s.anim.hair;
    p.tailOn = s.anim.tail;
    p.finOn = s.anim.fin;
    p.steamOn = s.anim.steam && !paused;
    p.blinkOn = s.anim.blink;
    (void)wm;

    GraphicsState gs = g.Save();
    g.TranslateTransform(170.0f + dx, 297.0f + bob + tapBounce + happyBounce + jumpY);
    g.RotateTransform(swayDeg);
    if (spinDeg != 0.0f) {      // 绕身体中部转圈，不绕脚底甩出去
        g.TranslateTransform(0.0f, -H * 0.53f);
        g.RotateTransform(spinDeg);
        g.TranslateTransform(0.0f, H * 0.53f);
    }
    g.ScaleTransform(sxScale * spinScale, syScale * spinScale);
    g.TranslateTransform(-170.0f, -297.0f);
    whaleart::Draw(g, p);
    g.Restore(gs);

    // ---- 捣蛋 / 生气 / 复原的小表情特效（画在角色上层，不随身体旋转）
    const float angryW = ClampF(s.prankAngryW, 0.0f, 1.0f);
    const bool prankLook = (s.prankStage >= 1 && s.prankStage <= 3 && !s.sleeping);
    if (prankLook && angryW > 0.04f && !paused) {
        // 生气「💢」：四段小弧围成一圈，随呼吸鼓动
        const float pulse = 1.0f + 0.14f * std::sin(t * 9.0f);
        Pen vp(Col((int)(240 * angryW), 246, 88, 104), 3.4f);
        vp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        for (int k = 0; k < 4; ++k) {
            GraphicsState vs = g.Save();
            g.TranslateTransform(272.0f, 46.0f);
            g.RotateTransform((float)(45 + k * 90));
            g.ScaleTransform(pulse, pulse);
            g.DrawArc(&vp, 4.0f, 4.0f, 12.0f, 12.0f, 15.0f, 95.0f);
            g.Restore(vs);
        }
    }
    if (acting) {
        const int kind = s.whaleJumpKind;
        if (kind == 3) {
            // 旋风打乱：绕身体两圈浅蓝弧线
            const int sa = (int)(160.0f * std::sin(kPi * jp));
            Pen sp(Col(sa, 150, 224, 255), 3.2f);
            sp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            for (int k = 0; k < 2; ++k) {
                const float rx = 114.0f - k * 18.0f, ry = 72.0f - k * 12.0f;
                g.DrawArc(&sp, 170.0f - rx, 180.0f - ry, rx * 2.0f, ry * 2.0f,
                          (float)(-30 + k * 150) + jp * 720.0f, 150.0f);
            }
        } else if (kind == 4) {
            // 飞踢：右侧踢出一道亮弧
            float outK = 0.0f;
            if (jp >= 0.22f && jp < 0.48f) outK = (jp - 0.22f) / 0.26f;
            else if (jp >= 0.48f && jp < 0.80f) outK = 1.0f;
            else if (jp >= 0.80f) outK = std::max(0.0f, 1.0f - (jp - 0.80f) / 0.20f);
            outK = ClampF(outK, 0.0f, 1.0f);
            if (outK > 0.05f) {
                const int a = (int)(220.0f * std::sin(kPi * outK));
                Pen kp(Col(a, 255, 226, 132), 4.4f);
                kp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                Pen kp2(Col((int)(a * 0.7f), 255, 255, 255), 2.2f);
                kp2.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                if (s.roamKickDX < 0.0f) {
                    // 左踢：弧线直接画在左脚一侧（不镜像角色）
                    g.DrawArc(&kp, 36.0f, 230.0f, 98.0f, 58.0f, 340.0f, -118.0f);
                    g.DrawArc(&kp2, 44.0f, 236.0f, 82.0f, 46.0f, 336.0f, -108.0f);
                } else {
                    g.DrawArc(&kp, 206.0f, 230.0f, 98.0f, 58.0f, 200.0f, 118.0f);
                    g.DrawArc(&kp2, 214.0f, 236.0f, 82.0f, 46.0f, 204.0f, 108.0f);
                }
            }
        } else if (kind == 5) {
            // 复原魔法：四颗小星星绕着转
            const float orbitA = std::sin(kPi * jp);
            for (int k = 0; k < 4; ++k) {
                const float ang = jp * 2.0f * kPi + (float)k * kPi * 0.5f;
                const float cx = 170.0f + std::cos(ang) * 104.0f;
                const float cy = 186.0f + std::sin(ang) * 62.0f;
                const float r = 7.5f + 2.5f * std::sin(t * 8.0f + k);
                PointF pts[8];
                for (int n = 0; n < 8; ++n) {
                    const float rr = (n & 1) ? r * 0.42f : r;
                    const float a2 = (float)n * kPi / 4.0f - kPi * 0.5f;
                    pts[n] = PointF(cx + std::cos(a2) * rr, cy + std::sin(a2) * rr);
                }
                GraphicsPath sp; sp.AddPolygon(pts, 8); sp.CloseFigure();
                SolidBrush sb(Col((int)(235.0f * orbitA), 255, 236, 150));
                g.FillPath(&sb, &sp);
            }
        }
    }
}


// ---------------------------------------------------------------- 鲸鱼变身形态（小鲸鱼在桌面上游动）
static void DrawWhaleForm(Graphics& g) {
    GraphicsState ws = g.Save();
    const float t = s.whaleAnimT;
    const float amp = ClampF(s.anim.amp, 0.6f, 1.4f);
    const float bob = std::sin(t * 3.0f) * 4.5f * amp;
    const bool faceRight = (s.whaleSwimDir > 0);

    // 身后的小水泡尾迹（朝游动反方向散开，画布右侧 = 尾部方向）
    for (int i = 0; i < 9; ++i) {
        const float ph = std::fmod(t * 0.32f + i * 0.173f, 1.0f);
        const float bx = 126.0f + ph * 32.0f + std::sin(t * 2.0f + i) * 6.0f;
        const float by = -30.0f + i * 10.5f + ph * 22.0f + std::sin(t * 2.4f + i * 1.7f) * 7.0f;
        const float bxc = faceRight ? (340.0f - bx) : bx;   // 尾迹始终在尾巴后方
        const float br = (4.0f + (i % 3) * 2.1f) * (0.35f + 0.65f * std::sin(kPi * ph));
        const int ba = (int)(105.0f * std::sin(kPi * ph));
        if (ba <= 4) continue;
        SolidBrush bb(Col(ba, 146, 186, 220));
        FillEllipseC(g, &bb, bxc, by, br, br);
        Pen bp(Col(ba > 150 ? 225 : ba + 70, 220, 234, 250), 1.3f);
        DrawEllipseC(g, &bp, bxc, by, br, br);
    }

    g.TranslateTransform(170.0f, 155.0f + bob);
    if (faceRight) g.ScaleTransform(-1.0f, 1.0f);   // 参考图朝左；向右游时水平翻转
    g.RotateTransform(std::sin(t * 2.6f) * 3.0f * amp);
    g.ScaleTransform(0.9f, 0.9f);                   // 参考图像素 → 340x310 逻辑画布
    g.TranslateTransform(-158.0f, -186.0f);

    // 取色对齐鲸鱼娘（whale_art.h）：板岩蓝发色作身体主色、深藏青尾鳍色作阴影，整体比参考图更深、更沉
    const Color kBlue(255, 62, 96, 158);          // 身体主色：板岩海蓝 #3E609E（介于鲸鱼娘发色 #546696 与发尾 #7498BC 之间）
    const Color kBlueDeep(255, 36, 54, 100);      // 底部阴影 / 深色：鲸鱼娘尾鳍深藏青 #243664
    const Color kInk(255, 5, 6, 10);
    const Color kBelly(255, 252, 253, 255);
    const Color kAqua(255, 146, 186, 220);        // 肚皮条纹带 / 水花：偏灰的浅海蓝（同发尾色系）
    const Color kCheek(255, 243, 186, 180);       // 腮红：同鲸鱼娘 kBlush

    auto inkPen = [&](Pen& p, float w) {
        p.SetColor(kInk);
        p.SetWidth(w);
        p.SetLineJoin(LineJoinRound);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    };
    Pen pen(kInk, 6.0f);

    // ---------- 远处的小背鳍（左下角，从肚皮后面探出一点）
    {
        GraphicsPath fin;
        fin.AddBezier(PointF(66, 268), PointF(66.5f, 278), PointF(67.5f, 290), PointF(70, 297));
        fin.AddBezier(PointF(70, 297), PointF(71.5f, 300), PointF(74, 300), PointF(77, 297));
        fin.AddBezier(PointF(77, 297), PointF(81, 293), PointF(84, 288.5f), PointF(88, 282));
        fin.AddBezier(PointF(88, 282), PointF(87, 273), PointF(78, 268), PointF(66, 268));
        fin.CloseFigure();
        SolidBrush ff(Col(255, 46, 66, 112));
        g.FillPath(&ff, &fin);
        inkPen(pen, 5.4f);
        g.DrawPath(&pen, &fin);
    }

    // ---------- 尾鳍（在身体后面，随游动上下轻摆）
    {
        GraphicsState fs = g.Save();
        g.TranslateTransform(247.0f, 185.0f);
        g.RotateTransform(std::sin(t * 4.2f) * 7.0f * amp);
        g.TranslateTransform(-247.0f, -185.0f);
        GraphicsPath fluke;
        fluke.AddBezier(PointF(245, 186), PointF(252, 176), PointF(261, 171.5f), PointF(271, 175));
        fluke.AddBezier(PointF(271, 175), PointF(280, 179), PointF(286, 188), PointF(288, 198));
        fluke.AddBezier(PointF(288, 198), PointF(288.5f, 204), PointF(286, 207), PointF(281, 205));
        fluke.AddBezier(PointF(281, 205), PointF(272, 202), PointF(262, 200), PointF(254, 201));
        fluke.AddBezier(PointF(254, 201), PointF(250, 202), PointF(247, 199), PointF(245, 194));
        fluke.CloseFigure();
        SolidBrush ff(kBlue);
        g.FillPath(&ff, &fluke);
        {
            GraphicsState cs = g.Save();
            g.SetClip(&fluke);
            SolidBrush fsh(kBlueDeep);
            GraphicsPath fsd;
            fsd.AddBezier(PointF(243, 190), PointF(254, 191), PointF(266, 193), PointF(277, 197));
            fsd.AddBezier(PointF(277, 197), PointF(282, 199), PointF(285, 202), PointF(284, 206));
            fsd.AddLine(PointF(284, 206), PointF(240, 206));
            fsd.CloseFigure();
            g.FillPath(&fsh, &fsd);
            g.Restore(cs);
        }
        inkPen(pen, 6.0f);
        g.DrawPath(&pen, &fluke);
        g.Restore(fs);
    }

    // ---------- 整只鲸鱼的外轮廓（圆滚滚的头 + 卷尾 + 胸鳍，一次填充）
    GraphicsPath body;
    // 头顶 → 右侧脸颊
    body.AddBezier(PointF(113, 116), PointF(124, 115.5f), PointF(134, 117.5f), PointF(142, 120.5f));
    body.AddBezier(PointF(142, 120.5f), PointF(152, 124), PointF(159, 127), PointF(165, 131));
    body.AddBezier(PointF(165, 131), PointF(176, 138), PointF(186, 148), PointF(193, 158));
    body.AddBezier(PointF(193, 158), PointF(199, 167), PointF(204, 177), PointF(207.5f, 186));
    body.AddBezier(PointF(207.5f, 186), PointF(208.5f, 189), PointF(209, 191), PointF(209, 193));
    // 翘起的卷尾
    body.AddBezier(PointF(209, 193), PointF(212, 186), PointF(212.5f, 177), PointF(217, 170));
    body.AddBezier(PointF(217, 170), PointF(221, 163.5f), PointF(227, 160.5f), PointF(232, 162.5f));
    body.AddBezier(PointF(232, 162.5f), PointF(238, 165), PointF(242, 171), PointF(244.5f, 179));
    body.AddBezier(PointF(244.5f, 179), PointF(245.5f, 183), PointF(246, 187), PointF(246.3f, 190));
    // 尾柄外侧 → 底部
    body.AddBezier(PointF(246.3f, 190), PointF(248.5f, 197), PointF(249.5f, 207), PointF(249, 218));
    body.AddBezier(PointF(249, 218), PointF(249, 234), PointF(245, 247), PointF(238, 258));
    body.AddBezier(PointF(238, 258), PointF(229, 270), PointF(214, 278), PointF(198, 283));
    body.AddBezier(PointF(198, 283.5f), PointF(189, 286.8f), PointF(181, 290), PointF(174, 292.5f));
    // 胸鳍右缘 → 鳍尖
    body.AddBezier(PointF(174, 292.5f), PointF(173, 298), PointF(171, 305), PointF(167, 311));
    // 鳍尖 → 胸鳍左缘 → 白肚皮底边
    body.AddBezier(PointF(167, 311), PointF(163, 307), PointF(156, 301), PointF(150, 296));
    body.AddBezier(PointF(150, 296), PointF(141, 297), PointF(131, 295.5f), PointF(121, 293.5f));
    body.AddBezier(PointF(121, 293.5f), PointF(108, 291.5f), PointF(96, 288), PointF(85, 284.5f));
    body.AddBezier(PointF(85, 284.5f), PointF(75, 281), PointF(66, 275), PointF(59, 268));
    // 左侧轮廓 → 头顶
    body.AddBezier(PointF(59, 268), PointF(49, 258), PointF(42, 246), PointF(37, 233));
    body.AddBezier(PointF(37, 233), PointF(32, 220), PointF(29, 208), PointF(31, 196));
    body.AddBezier(PointF(31, 196), PointF(30, 180), PointF(43, 152), PointF(66, 135));
    body.AddBezier(PointF(66, 135), PointF(70, 130), PointF(76, 126), PointF(82, 124));
    body.AddBezier(PointF(82, 124), PointF(90, 120.5f), PointF(101, 117), PointF(113, 116));
    body.CloseFigure();

    SolidBrush bodyBrush(kBlue);
    g.FillPath(&bodyBrush, &body);

    // ---------- 肚皮 / 底部阴影（都裁剪在身体轮廓内）
    {
        GraphicsState cs = g.Save();
        g.SetClip(&body);

        // 尾巴右下内侧的深蓝阴影
        SolidBrush deep(kBlueDeep);
        GraphicsPath sh;
        sh.AddBezier(PointF(239, 200), PointF(245, 203), PointF(247, 214), PointF(246, 228));
        sh.AddBezier(PointF(246, 228), PointF(245, 241), PointF(238, 252), PointF(227, 261));
        sh.AddBezier(PointF(227, 261), PointF(213, 270), PointF(195, 274), PointF(179, 271));
        sh.AddBezier(PointF(179, 271), PointF(178, 266), PointF(180, 262), PointF(185, 261));
        sh.AddBezier(PointF(185, 261), PointF(200, 258), PointF(214, 254), PointF(225, 246));
        sh.AddBezier(PointF(225, 246), PointF(235, 238), PointF(240, 225), PointF(238, 208));
        sh.CloseFigure();
        g.FillPath(&deep, &sh);

        // 左侧白肚皮（下巴线以下、胸鳍左侧）
        GraphicsPath bellyL;
        bellyL.AddBezier(PointF(26, 200), PointF(36, 209), PointF(48, 217), PointF(60, 222));
        bellyL.AddBezier(PointF(60, 222), PointF(72, 228.5f), PointF(88, 235), PointF(102, 236.5f));
        bellyL.AddBezier(PointF(102, 236.5f), PointF(108, 236.5f), PointF(112, 234.5f), PointF(115, 235.3f));
        bellyL.AddBezier(PointF(115, 235.3f), PointF(119, 236.5f), PointF(123, 241), PointF(127, 247.5f));
        bellyL.AddBezier(PointF(127, 247.5f), PointF(131, 254.5f), PointF(134, 263), PointF(136, 272));
        bellyL.AddBezier(PointF(136, 272), PointF(140, 284), PointF(146, 293), PointF(154, 301));
        bellyL.AddLine(PointF(154, 301), PointF(175, 330));
        bellyL.AddLine(PointF(175, 330), PointF(15, 330));
        bellyL.AddLine(PointF(15, 330), PointF(20, 205));
        bellyL.CloseFigure();
        SolidBrush white(kBelly);
        g.FillPath(&white, &bellyL);

        // 左肚皮底部的浅蓝条纹带
        {
            GraphicsState bs = g.Save();
            g.SetClip(&bellyL, CombineModeIntersect);
            SolidBrush aqua(kAqua);
            GraphicsPath band;
            band.AddBezier(PointF(56, 257), PointF(66, 264), PointF(78, 268.5f), PointF(92, 272.5f));
            band.AddBezier(PointF(92, 272.5f), PointF(104, 275), PointF(113, 275.5f), PointF(122, 277));
            band.AddBezier(PointF(122, 277), PointF(130, 278.5f), PointF(138, 282), PointF(145, 289));
            band.AddLine(PointF(145, 289), PointF(175, 330));
            band.AddLine(PointF(175, 330), PointF(40, 330));
            band.AddLine(PointF(40, 330), PointF(40, 260));
            band.CloseFigure();
            g.FillPath(&aqua, &band);
            g.Restore(bs);
        }

        // 右侧（胸鳍与尾柄之间）的白肚皮 + 浅蓝条纹带
        GraphicsPath bellyR;
        bellyR.AddBezier(PointF(172, 263), PointF(176.5f, 267.5f), PointF(183, 270.3f), PointF(193, 271.6f));
        bellyR.AddBezier(PointF(193, 271.6f), PointF(202, 272.8f), PointF(209, 273.8f), PointF(216, 273.6f));
        bellyR.AddLine(PointF(216, 273.6f), PointF(226, 282));
        bellyR.AddLine(PointF(226, 282), PointF(184, 312));
        bellyR.AddLine(PointF(184, 312), PointF(166, 310));
        bellyR.CloseFigure();
        g.FillPath(&white, &bellyR);
        {
            GraphicsState bs = g.Save();
            g.SetClip(&bellyR, CombineModeIntersect);
            SolidBrush aqua(kAqua);
            GraphicsPath bandR;
            bandR.AddBezier(PointF(170, 273.5f), PointF(182, 278), PointF(198, 278), PointF(212, 274.5f));
            bandR.AddLine(PointF(212, 274.5f), PointF(230, 290));
            bandR.AddLine(PointF(230, 290), PointF(182, 312));
            bandR.AddLine(PointF(182, 312), PointF(164, 300));
            bandR.CloseFigure();
            g.FillPath(&aqua, &bandR);
            g.Restore(bs);
        }

        g.Restore(cs);
    }

    // ---------- 卷尾中央的白色圆孔 + 黑色粗圆环
    {
        SolidBrush ink(kInk);
        FillEllipseC(g, &ink, 223.2f, 201.3f, 13.0f, 14.4f);
        SolidBrush hole(Col(255, 255, 255, 255));
        FillEllipseC(g, &hole, 222.3f, 201.5f, 8.5f, 9.3f);
    }

    // ---------- 头顶喷水：水幕（浅蓝扇形，底部被头顶描边压住）随呼吸伸缩
    const float sw = std::sin(t * 3.4f) * 0.055f * amp;        // 水柱伸缩幅度
    const float ssw = std::sin(t * 4.1f + 0.9f) * 0.04f * amp;  // 水柱左右轻摆
    {
        GraphicsState jw = g.Save();
        g.TranslateTransform(126.0f, 116.0f);
        g.RotateTransform(ssw * 80.0f);
        g.ScaleTransform(1.0f + sw, 1.0f + sw * 1.5f);
        g.TranslateTransform(-126.0f, -116.0f);
        GraphicsPath jet;
        jet.AddBezier(PointF(118, 116), PointF(120, 104), PointF(114, 93), PointF(101, 87));
        jet.AddBezier(PointF(101, 87), PointF(97, 84), PointF(98, 80), PointF(105, 78));
        jet.AddBezier(PointF(105, 78), PointF(122, 75.5f), PointF(142, 77), PointF(158, 82));
        jet.AddBezier(PointF(158, 82), PointF(168, 85), PointF(173, 89), PointF(171, 94));
        jet.AddBezier(PointF(171, 94), PointF(164, 98), PointF(154, 95), PointF(145, 100));
        jet.AddBezier(PointF(145, 100), PointF(139, 105), PointF(135, 110), PointF(134, 116));
        jet.CloseFigure();
        SolidBrush jb(kAqua);
        g.FillPath(&jb, &jet);
        g.Restore(jw);
    }

    // ---------- 身体各部分描边
    inkPen(pen, 6.0f);
    g.DrawPath(&pen, &body);

    // 下巴线 → 胸鳍左缘 → 鳍尖 → 胸鳍右缘
    {
        GraphicsPath lineA;
        lineA.AddBezier(PointF(30, 203), PointF(36, 210), PointF(46, 216), PointF(58, 221.5f));
        lineA.AddBezier(PointF(58, 221.5f), PointF(70, 228), PointF(86, 235), PointF(102, 236.5f));
        lineA.AddBezier(PointF(102, 236.5f), PointF(108, 236.5f), PointF(112, 234.5f), PointF(115, 235.3f));
        lineA.AddBezier(PointF(115, 235.3f), PointF(119, 236.5f), PointF(123, 241), PointF(127, 247.5f));
        lineA.AddBezier(PointF(127, 247.5f), PointF(131, 254.5f), PointF(134, 263), PointF(136, 272));
        lineA.AddBezier(PointF(136, 272), PointF(140, 284), PointF(146, 293), PointF(154, 301));
        lineA.AddBezier(PointF(154, 301), PointF(159, 305), PointF(164, 309), PointF(167, 311));
        lineA.AddBezier(PointF(167, 311), PointF(169, 310), PointF(170, 307), PointF(170.5f, 303));
        lineA.AddBezier(PointF(170.5f, 303), PointF(171, 294), PointF(172, 280), PointF(174, 270));
        lineA.AddBezier(PointF(174, 270), PointF(175, 266), PointF(175.5f, 263), PointF(176, 260));
        inkPen(pen, 6.0f);
        g.DrawPath(&pen, &lineA);
    }
    // 胸鳍右侧与尾柄之间的肚皮分界线
    {
        GraphicsPath lineB;
        lineB.AddBezier(PointF(176, 263), PointF(177, 267.5f), PointF(182, 270), PointF(192, 271.3f));
        lineB.AddBezier(PointF(192, 271.3f), PointF(200, 272.3f), PointF(207, 273.5f), PointF(213, 272.8f));
        lineB.AddBezier(PointF(213, 272.8f), PointF(216, 272.4f), PointF(218, 273.5f), PointF(219.5f, 275.5f));
        inkPen(pen, 4.6f);
        g.DrawPath(&pen, &lineB);
    }

    // ---------- 头顶水柱：两道黑色弧线 + 水花/水滴，随呼吸伸缩 + 轻摆，每颗水滴各自跳动
    {
        GraphicsState js = g.Save();
        g.TranslateTransform(126.0f, 114.0f);
        g.RotateTransform(ssw * 80.0f);
        g.ScaleTransform(1.0f + sw, 1.0f + sw * 1.6f);
        g.TranslateTransform(-126.0f, -114.0f);

        GraphicsPath arcL, arcR;
        arcL.AddBezier(PointF(118, 115), PointF(119, 104), PointF(115, 95), PointF(107, 90));
        arcL.AddBezier(PointF(107, 90), PointF(101, 86), PointF(95, 86), PointF(92, 90));
        arcR.AddBezier(PointF(134, 114), PointF(134, 104), PointF(138, 97), PointF(144, 93));
        arcR.AddBezier(PointF(144, 93), PointF(149, 90), PointF(154, 89), PointF(157, 89));
        inkPen(pen, 6.0f);
        g.DrawPath(&pen, &arcL);
        g.DrawPath(&pen, &arcR);

        SolidBrush aqua(kAqua);
        // 水滴绕自身中心（cx,cy）平移 / 旋转 / 挤压，让每颗水滴有自己的动态
        auto blob = [&](GraphicsPath& d, float cx, float cy, float dx, float dy, float rotDeg, float sx, float sy) {
            GraphicsState bs = g.Save();
            g.TranslateTransform(cx + dx, cy + dy);
            g.RotateTransform(rotDeg);
            g.ScaleTransform(sx, sy);
            g.TranslateTransform(-cx, -cy);
            g.FillPath(&aqua, &d);
            inkPen(pen, 5.4f);
            g.DrawPath(&pen, &d);
            g.Restore(bs);
        };

        // 左侧逗号状水花：随着喷水向内外鼓动
        GraphicsPath d1;
        d1.AddBezier(PointF(112, 94), PointF(109, 86), PointF(102, 81), PointF(94, 80.5f));
        d1.AddBezier(PointF(94, 80.5f), PointF(87, 81), PointF(84, 87), PointF(87, 91));
        d1.AddBezier(PointF(87, 91), PointF(91, 95), PointF(101, 94.5f), PointF(108, 95.5f));
        d1.AddBezier(PointF(108, 95.5f), PointF(111, 96), PointF(113, 95), PointF(112, 94));
        d1.CloseFigure();
        const float p1 = std::sin(t * 5.2f) * amp;
        blob(d1, 99.0f, 88.5f, -1.6f * p1, 0.6f * p1, p1 * 5.0f, 1.0f + 0.06f * p1, 1.0f - 0.05f * p1);

        // 左上方弯水滴：像喷泉一样上下弹跳 + 左右轻晃
        GraphicsPath d2;
        d2.AddBezier(PointF(117, 80), PointF(115, 74), PointF(113, 69), PointF(110, 65));
        d2.AddBezier(PointF(110, 65), PointF(107, 58.5f), PointF(101, 56), PointF(97, 60));
        d2.AddBezier(PointF(97, 60), PointF(93.5f, 64.5f), PointF(97, 69.5f), PointF(104, 70.5f));
        d2.AddBezier(PointF(104, 70.5f), PointF(108, 71), PointF(111.5f, 74), PointF(114, 77));
        d2.AddBezier(PointF(114, 77), PointF(115.5f, 78.5f), PointF(116.5f, 79.5f), PointF(117, 80));
        d2.CloseFigure();
        const float p2 = std::sin(t * 5.6f) * amp;
        blob(d2, 106.0f, 67.0f, -2.4f * p2, -3.8f * p2, p2 * 10.0f, 1.0f, 1.0f);

        // 右上方弯水滴（与水花错开相位，交替弹起）
        GraphicsPath d3;
        d3.AddBezier(PointF(135, 80), PointF(136, 75), PointF(138, 69), PointF(141, 65));
        d3.AddBezier(PointF(141, 65), PointF(144, 58.5f), PointF(150, 56), PointF(154, 60));
        d3.AddBezier(PointF(154, 60), PointF(157, 64.5f), PointF(153, 69.5f), PointF(146, 70.5f));
        d3.AddBezier(PointF(146, 70.5f), PointF(143, 71), PointF(140, 74), PointF(138, 77));
        d3.AddBezier(PointF(138, 77), PointF(136.5f, 78.5f), PointF(135.5f, 79.5f), PointF(135, 80));
        d3.CloseFigure();
        const float p3 = std::sin(t * 5.6f + 2.2f) * amp;
        blob(d3, 146.0f, 67.0f, 2.4f * p3, -3.8f * p3, -p3 * 10.0f, 1.0f, 1.0f);

        // 右侧圆水珠：向外弹出 + 呼吸放大缩小
        {
            const float p4 = std::sin(t * 6.4f + 1.0f) * amp;
            const float ex = 160.5f + 2.6f * p4;
            const float ey = 90.5f - 2.4f * p4;
            const float er = 8.8f * (1.0f + 0.13f * p4);
            SolidBrush ink(kInk);
            FillEllipseC(g, &ink, ex, ey, er, er);
            FillEllipseC(g, &aqua, ex - 0.5f, ey, er * 0.545f, er * 0.545f);
        }

        g.Restore(js);
    }

    // ---------- 循环喷出的细小水珠：从水柱顶端三处不断冒起、向外侧飘散并淡出
    for (int i = 0; i < 5; ++i) {
        const float ph = std::fmod(t * 0.55f + i * 0.2f + 1.0f, 1.0f);
        const int lane = i % 3;                         // 0=左喷口 1=中间 2=右喷口
        const float bx = (lane == 0) ? 100.0f : ((lane == 1) ? 129.0f : 155.0f);
        const float dir = (lane == 0) ? -1.0f : ((lane == 2) ? 1.0f : 0.25f);
        const float drift = (5.0f + 9.0f * ph) * std::min(1.0f, ph * 2.6f);
        const float px = bx + dir * drift + std::sin(t * 3.2f + i * 1.3f) * 1.4f;
        const float py = 73.0f - (int)(18.0f + (i % 2) * 6.0f) * ph - 6.0f * ph * ph;
        const float pr = (2.3f + (i % 2) * 0.8f) * std::sin(kPi * ph) + 0.45f;
        const float fadeIn = std::min(1.0f, ph * 5.0f);
        const float fadeOut = std::min(1.0f, (1.0f - ph) * 2.4f);
        const int pa = (int)(255.0f * fadeIn * fadeOut);
        if (pa <= 10 || pr <= 0.4f) continue;
        SolidBrush pb(Col(pa, 146, 186, 220));
        FillEllipseC(g, &pb, px, py, pr, pr);
        Pen pp(Col(pa, 5, 6, 10), 1.6f);
        pp.SetLineJoin(LineJoinRound);
        DrawEllipseC(g, &pp, px, py, pr, pr);
    }

    // ---------- 黑豆眼 + 高光（眨眼时变成一条弯弯的闭眼线）
    if (s.anim.blink && s.blinkT > 0.0f) {
        SolidBrush lid(kBlue);
        FillEllipseC(g, &lid, 113.5f, 200.0f, 15.5f, 16.5f);
        Pen ep(kInk, 4.6f);
        ep.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawBezier(&ep, PointF(101, 199), PointF(105, 206), PointF(121, 206), PointF(125, 199));
    } else {
        SolidBrush ink(kInk);
        FillEllipseC(g, &ink, 113.5f, 199.6f, 13.0f, 12.9f);
        SolidBrush hi(Col(255, 255, 255, 255));
        FillEllipseC(g, &hi, 111.6f, 195.4f, 3.9f, 3.6f);
    }

    // ---------- 粉色腮红
    {
        SolidBrush blush(kCheek);
        FillEllipseC(g, &blush, 136.5f, 223.3f, 14.2f, 11.4f);
    }

    g.Restore(ws);
}

// ---------------------------------------------------------------- 整帧绘制
static void Render() {
    if (g_petSizeWindowSync && s.hwnd) {
        RECT r = {};
        GetWindowRect(s.hwnd, &r);
        if (r.left != s.winX || r.top != s.winY ||
            r.right - r.left != g_outW || r.bottom - r.top != g_outH)
            SetWindowPos(s.hwnd, nullptr, s.winX, s.winY, g_outW, g_outH,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        g_petSizeWindowSync = false;
    }
    static Bitmap* bmp = nullptr;
    static Graphics* gp = nullptr;
    if (!bmp) {
        bmp = new Bitmap(kW, kH, PixelFormat32bppPARGB);
        gp = new Graphics(bmp);
        gp->SetSmoothingMode(SmoothingModeAntiAlias);
        gp->SetPixelOffsetMode(PixelOffsetModeHalf);
        gp->SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
    }
    Graphics& g = *gp;
    g.Clear(Color(0, 0, 0, 0));

    // 落地软影：贴在任何壁纸上都不显得"飘"（多层低透明度椭圆模拟柔和衰减）
    // 鲸鱼娘起跳时影子跟着缩小变淡，落地恢复；小橘猫已裁到桌面板为止（不画地面），不需要落地影
    if (s.skin == 1 && !s.whaleForm) {
        const float jumpArc = (s.whaleJumpT < 1.0f)
                                  ? std::sin(kPi * ClampF(s.whaleJumpT, 0.0f, 1.0f)) : 0.0f;
        const float shk = 1.0f - 0.34f * jumpArc;
        SolidBrush sh1(Col((int)(26 * shk), 18, 12, 8));
        FillEllipseC(g, &sh1, 170.0f, 301.0f, 160.0f * shk, 12.5f);
        SolidBrush sh2(Col((int)(40 * shk), 18, 12, 8));
        FillEllipseC(g, &sh2, 170.0f, 300.0f, 144.0f * shk, 9.0f);
        SolidBrush sh3(Col((int)(58 * shk), 18, 12, 8));
        FillEllipseC(g, &sh3, 170.0f, 299.0f, 126.0f * shk, 5.8f);
    }

    const float t = s.time;
    const float wt = s.wt, wm = s.wm, wv = s.wv;
    const float wi = ClampF(1.0f - wt - wm - wv, 0.0f, 1.0f);
    const float sleepW = s.sleepW, petW = s.petW, feedW = s.feedW;
    const float breath = std::sin(t * 2.1f);
    const float energy = s.typeEnergy;
    const float boost = 1.0f + 0.55f * energy;   // 连敲越快，抬爪越高、身体摆幅越大
    auto tapWave = [](float ph) {
        return ph >= 1.0f ? 0.0f : std::sin(kPi * ClampF(ph, 0.0f, 1.0f));
    };
    const float tapL = tapWave(s.tapPhaseL) * wt * boost;
    const float tapR = tapWave(s.tapPhaseR) * wt * boost;
    const float tapPulse = max(tapL, tapR);

    // ---- 姿态（打字时爪子大幅抬起、身体轻弹、脑袋一点一点跟着敲）
    if (s.skin == 1) {
        if (s.whaleForm) DrawWhaleForm(g);
        else DrawWhalePet(g);
    } else {
    // 小橘猫：整幅下移 kCatDrop，猫身 + 键盘 + 鼠标一起落在画布底部（上方留给状态气泡）
    g.TranslateTransform(0.0f, kCatDrop);
    const float bodyDx = -4.0f * wv + 2.5f * wt * (tapL - tapR);
    const float bodyDy = breath * 1.4f + 3.5f * sleepW - 3.5f * wt * tapPulse;
    const float headDx = bodyDx - 2.0f * wv - 3.0f * wt + s.mouseVecX * 0.12f * wm;
    const float headDy = -2.5f * wv + breath * 1.1f + 17.0f * sleepW + 1.5f * petW +
                         3.0f * wt * tapPulse;
    const float headTilt = 0.085f * wv - 0.055f * wm * (s.lookX / 2.6f) - 0.11f * sleepW -
                           0.05f * petW + 0.075f * wt * (tapL - tapR);
    const float hx = CAT_CX + headDx, hy = HEAD_CY + headDy;

    const float petMouseX = 196.0f + s.petMouseX;
    const float petMouseY = 223.5f + s.petMouseY;

    // 爪子位置：待机/打字/鼠标/电视 四个姿态按权重混合（爪子落在下方键盘/鼠标上）
    const float restLx = 88.0f, restLy = 213.5f;
    const float restRx = 140.0f, restRy = 213.5f;
    const float typeLx = 84.0f - 5.0f * tapL, typeLy = 213.5f - kTypeLift * tapL;
    const float typeRx = 144.0f + 5.0f * tapR, typeRy = 213.5f - kTypeLift * tapR;
    const float mLx = 88.0f, mLy = 213.5f;
    const float mRx = petMouseX - 12.0f, mRy = petMouseY + 0.5f;
    const float tvLx = 108.0f, tvLy = 212.0f;
    const float tvRx = 138.0f, tvRy = 212.0f;
    const float pawLx = restLx * wi + typeLx * wt + mLx * wm + tvLx * wv;
    const float pawLy = restLy * wi + typeLy * wt + mLy * wm + tvLy * wv;
    const float pawRx = restRx * wi + typeRx * wt + mRx * wm + tvRx * wv;
    const float pawRy = restRy * wi + typeRy * wt + mRy * wm + tvRy * wv;

    // ---- 尾巴（身体左后侧）
    {
        // 打字时尾巴甩得又快又大，是"卖力敲键盘"最显眼的信号
        const float sway = std::sin(t * (1.7f + 11.0f * wt)) *
                           (7.0f + 8.0f * wt * boost + 6.0f * wv) +
                           std::sin(t * 0.9f) * 3.0f;
        PointF tp[4] = {
            PointF(66.0f, 198.0f), PointF(46.0f, 206.0f),
            PointF(28.0f, 192.0f + sway * 0.25f), PointF(20.0f + sway * 0.55f, 158.0f - sway * 0.4f)
        };
        Pen pOut(Col(255, 138, 75, 30), 19.0f);
        pOut.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        Pen pIn(Col(255, 244, 166, 84), 14.0f);
        pIn.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawCurve(&pOut, tp, 4);
        g.DrawCurve(&pIn, tp, 4);
        SolidBrush bTip(Col(255, 255, 246, 232));
        FillEllipseC(g, &bTip, tp[3].X, tp[3].Y, 7.0f, 7.0f);
        Pen tipOut(Col(255, 138, 75, 30), 2.0f);
        DrawEllipseC(g, &tipOut, tp[3].X, tp[3].Y, 7.0f, 7.0f);
    }

    // ---- 猫身体
    {
        const float bx = CAT_CX + bodyDx, by = 158.0f + bodyDy;
        SolidBrush bOut(Col(255, 138, 75, 30));
        FillEllipseC(g, &bOut, bx, by, 48.0f, 54.0f);
        SolidBrush bFur(Col(255, 244, 166, 84));
        FillEllipseC(g, &bFur, bx, by, 45.5f, 51.5f);
        SolidBrush bHi2(Col(40, 255, 234, 190));
        FillEllipseC(g, &bHi2, bx - 18.0f, by - 24.0f, 16.0f, 10.0f);
        SolidBrush bBelly(Col(255, 255, 246, 232));
        FillEllipseC(g, &bBelly, bx, by + 10.0f, 26.0f, 32.0f);
        Pen stripe(Col(205, 217, 130, 43), 3.4f);
        stripe.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&stripe, bx - 43.0f, by - 20.0f, bx - 29.0f, by - 15.0f);
        g.DrawLine(&stripe, bx - 44.0f, by - 6.0f, bx - 30.0f, by - 3.0f);
        g.DrawLine(&stripe, bx + 43.0f, by - 20.0f, bx + 29.0f, by - 15.0f);
        g.DrawLine(&stripe, bx + 44.0f, by - 6.0f, bx + 30.0f, by - 3.0f);

        // 后腿（坐姿大腿）与后脚掌：去掉椅背后把猫的下半身补齐，坐姿更完整
        auto haunch = [&](float dir) {
            const float hx = bx + dir * 27.0f;
            const float hy = by + 35.0f;
            SolidBrush hOut(Col(255, 138, 75, 30));
            FillEllipseC(g, &hOut, hx, hy, 19.0f, 17.0f);
            SolidBrush hFur(Col(255, 244, 166, 84));
            FillEllipseC(g, &hFur, hx, hy, 16.8f, 14.8f);
            // 大腿弧线毛纹
            Pen fold(Col(150, 217, 130, 43), 2.6f);
            fold.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&fold, hx - 9.0f, hy - 6.0f, 18.0f, 15.0f,
                      dir < 0.0f ? 300.0f : 150.0f, dir < 0.0f ? 110.0f : -110.0f);
            // 后脚掌（米白）
            const float fx = bx + dir * 25.0f;
            const float fy = by + 49.5f;
            SolidBrush fOut(Col(255, 138, 75, 30));
            FillEllipseC(g, &fOut, fx, fy, 12.0f, 7.8f);
            SolidBrush fPaw(Col(255, 255, 246, 232));
            FillEllipseC(g, &fPaw, fx, fy, 10.2f, 6.2f);
            Pen toe(Col(165, 138, 75, 30), 1.5f);
            toe.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&toe, fx - 3.2f, fy - 1.2f, fx - 3.2f, fy + 2.0f);
            g.DrawLine(&toe, fx + 3.2f, fy - 1.2f, fx + 3.2f, fy + 2.0f);
        };
        haunch(-1.0f);
        haunch(1.0f);
    }

    // ---- 猫头
    {
        const float sad = ClampF((40.0f - s.mood) / 20.0f, 0.0f, 1.0f);
        GraphicsState gs = g.Save();
        g.TranslateTransform(hx, hy);
        g.RotateTransform(headTilt * 180.0f / kPi);

        // 耳朵
        const float droop = 6.0f * sad + 9.0f * sleepW;
        auto ear = [&](float dir) {
            const float twitch = 4.0f * wt * tapPulse;   // 敲键时耳朵跟着一抖一抖
            const PointF p1(dir * 40.0f, -16.0f + droop * 0.4f);
            const PointF p2(dir * 37.0f, -56.0f + droop * 1.6f - twitch);
            const PointF p3(dir * 7.0f, -33.0f);
            GraphicsPath ep;
            ep.AddLine(p1, p2);
            ep.AddLine(p2, p3);
            ep.CloseFigure();
            SolidBrush bFur(Col(255, 244, 166, 84));
            Pen pOut(Col(255, 138, 75, 30), 5.0f);
            pOut.SetLineJoin(LineJoinRound);
            g.FillPath(&bFur, &ep);
            g.DrawPath(&pOut, &ep);
            GraphicsPath ip;
            ip.AddLine(PointF(dir * 33.0f, -24.0f + droop * 0.5f),
                       PointF(dir * 31.0f, -46.0f + droop * 1.5f - twitch * 0.8f));
            ip.AddLine(PointF(dir * 31.0f, -46.0f + droop * 1.5f - twitch * 0.8f),
                       PointF(dir * 16.0f, -33.0f));
            ip.CloseFigure();
            SolidBrush bIn(Col(255, 246, 168, 178));
            g.FillPath(&bIn, &ip);
        };
        ear(-1.0f);
        ear(1.0f);

        // 头
        SolidBrush bOut(Col(255, 138, 75, 30));
        FillEllipseC(g, &bOut, 0.0f, 0.0f, 47.0f, 43.0f);
        SolidBrush bFur(Col(255, 244, 166, 84));
        FillEllipseC(g, &bFur, 0.0f, 0.0f, 44.8f, 40.8f);
        // 额头柔和高光：小尺寸下也能看出毛发蓬松的层次
        SolidBrush bHi(Col(48, 255, 236, 196));
        FillEllipseC(g, &bHi, -15.0f, -21.0f, 21.0f, 12.0f);

        // 额头 M 纹 + 脸颊条纹
        Pen stripe(Col(255, 217, 130, 43), 4.2f);
        stripe.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&stripe, -11.0f, -35.0f, -9.0f, -24.0f);
        g.DrawLine(&stripe, 0.0f, -37.0f, 0.0f, -25.0f);
        g.DrawLine(&stripe, 11.0f, -35.0f, 9.0f, -24.0f);
        Pen cs(Col(225, 217, 130, 43), 3.2f);
        cs.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        g.DrawLine(&cs, -43.0f, -4.0f, -34.0f, -2.0f);
        g.DrawLine(&cs, -42.0f, 8.0f, -34.0f, 8.0f);
        g.DrawLine(&cs, 43.0f, -4.0f, 34.0f, -2.0f);
        g.DrawLine(&cs, 42.0f, 8.0f, 34.0f, 8.0f);

        // 腮红
        if (petW > 0.02f || s.mood >= 75.0f) {
            const float k = max(petW, s.mood >= 75.0f ? 0.6f : 0.0f);
            SolidBrush bl(Col((int)(84 * k), 255, 128, 140));
            FillEllipseC(g, &bl, -30.0f, 13.0f, 8.0f, 4.5f);
            FillEllipseC(g, &bl, 30.0f, 13.0f, 8.0f, 4.5f);
        }

        // 口鼻
        SolidBrush bMuz(Col(255, 255, 246, 232));
        FillEllipseC(g, &bMuz, 0.0f, 14.0f, 22.0f, 14.0f);

        // 胡须
        Pen wh(Col(170, 110, 70, 40), 1.5f);
        for (int k = -1; k <= 1; ++k) {
            g.DrawLine(&wh, -23.0f, 12.0f, -47.0f, 7.0f + k * 6.0f);
            g.DrawLine(&wh, 23.0f, 12.0f, 47.0f, 7.0f + k * 6.0f);
        }

        // 眼睛
        const bool closed = (sleepW > 0.5f) || (s.blinkT > 0.0f);
        const bool heartEye = (petW > 0.5f);
        const bool tvEye = (wv > 0.5f);
        if (heartEye) {
            SolidBrush hb(Col(255, 255, 96, 128));
            DrawHeart(g, &hb, -17.0f, -3.0f, 8.5f);
            DrawHeart(g, &hb, 17.0f, -3.0f, 8.5f);
            SolidBrush hlw(Col(230, 255, 255, 255));
            FillEllipseC(g, &hlw, -20.5f, -7.5f, 2.0f, 2.0f);
            FillEllipseC(g, &hlw, 13.5f, -7.5f, 2.0f, 2.0f);
        } else if (closed) {
            Pen ep(Col(255, 90, 52, 24), 2.8f);
            ep.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&ep, -27.0f, -8.0f, 20.0f, 12.0f, 20.0f, 140.0f);
            g.DrawArc(&ep, 7.0f, -8.0f, 20.0f, 12.0f, 20.0f, 140.0f);
        } else {
            for (int side = -1; side <= 1; side += 2) {
                const float ex = side * 17.0f, ey = -3.0f;
                const float rx = tvEye ? 10.4f : 9.5f;
                const float ry = tvEye ? 12.0f : 11.0f;
                SolidBrush bw(Col(255, 255, 255, 255));
                FillEllipseC(g, &bw, ex, ey, rx, ry);
                Pen eo(Col(255, 107, 58, 22), 1.8f);
                DrawEllipseC(g, &eo, ex, ey, rx, ry);
                SolidBrush iris(Col(255, 126, 197, 82));
                FillEllipseC(g, &iris, ex + s.lookX * 0.5f, ey + s.lookY * 0.5f,
                             tvEye ? 7.0f : 6.3f, tvEye ? 8.0f : 7.6f);
                SolidBrush pup(Col(255, 28, 22, 20));
                FillEllipseC(g, &pup, ex + s.lookX, ey + s.lookY, tvEye ? 2.8f : 3.2f, tvEye ? 4.6f : 5.2f);
                SolidBrush hl(Col(255, 255, 255, 255));
                FillEllipseC(g, &hl, ex + s.lookX - 2.0f, ey + s.lookY - 2.6f, 1.8f, 1.8f);
                if (tvEye) {
                    SolidBrush refl(Col(205, 180, 235, 255));
                    FillRound(g, &refl, ex + s.lookX + 2.0f, ey + s.lookY - 5.0f, 3.2f, 4.6f, 1.2f);
                }
            }
            // 打字时专注的小眉毛（让"认真敲键盘"的表情更到位）
            if (wt > 0.35f && !tvEye) {
                Pen focus(Col((int)(190 * wt), 107, 58, 22), 2.2f);
                focus.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                g.DrawLine(&focus, -26.0f, -18.0f, -11.0f, -14.0f);
                g.DrawLine(&focus, 26.0f, -18.0f, 11.0f, -14.0f);
            }
            if (sad > 0.05f && !tvEye) {
                Pen bp(Col((int)(200 * sad), 107, 58, 22), 2.4f);
                bp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                g.DrawLine(&bp, -25.0f, -19.0f, -11.0f, -15.0f);
                g.DrawLine(&bp, 25.0f, -19.0f, 11.0f, -15.0f);
            }
        }

        // 鼻子
        {
            GraphicsPath np;
            np.AddLine(PointF(-5.5f, 6.0f), PointF(5.5f, 6.0f));
            np.AddLine(PointF(5.5f, 6.0f), PointF(0.0f, 12.5f));
            np.CloseFigure();
            SolidBrush bn(Col(255, 240, 138, 155));
            g.FillPath(&bn, &np);
            Pen npOut(Col(255, 180, 90, 100), 1.5f);
            npOut.SetLineJoin(LineJoinRound);
            g.DrawPath(&npOut, &np);
        }

        // 嘴
        Pen mp(Col(255, 90, 52, 24), 2.2f);
        mp.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        if (petW > 0.5f || feedW > 0.5f) {
            GraphicsPath mo;
            mo.AddBezier(PointF(-9.0f, 16.0f), PointF(-5.0f, 24.0f), PointF(5.0f, 24.0f), PointF(9.0f, 16.0f));
            mo.CloseFigure();
            SolidBrush bm(Col(255, 224, 104, 112));
            g.FillPath(&bm, &mo);
            g.DrawPath(&mp, &mo);
        } else if (tvEye) {
            SolidBrush bm(Col(255, 224, 104, 112));
            FillEllipseC(g, &bm, 0.0f, 19.0f, 4.2f, 5.0f);
            Pen mo2(Col(255, 90, 52, 24), 1.8f);
            DrawEllipseC(g, &mo2, 0.0f, 19.0f, 4.2f, 5.0f);
        } else if (sad > 0.4f) {
            GraphicsPath mo;
            mo.AddBezier(PointF(-8.0f, 21.0f), PointF(-4.0f, 16.0f), PointF(4.0f, 16.0f), PointF(8.0f, 21.0f));
            g.DrawPath(&mp, &mo);
        } else {
            GraphicsPath mo;
            mo.AddBezier(PointF(0.0f, 12.0f), PointF(-2.0f, 18.0f), PointF(-8.0f, 18.0f), PointF(-10.0f, 14.0f));
            mo.AddBezier(PointF(0.0f, 12.0f), PointF(2.0f, 18.0f), PointF(8.0f, 18.0f), PointF(10.0f, 14.0f));
            g.DrawPath(&mp, &mo);
        }

        g.Restore(gs);
    }

    // ---- 键盘（只保留键盘本体与敲击反馈；桌椅、显示器已取消）
    {
        // 底部轻阴影，让悬空的键盘贴在桌面底边不突兀
        SolidBrush ksh(Col(36, 20, 16, 12));
        FillEllipseC(g, &ksh, 104.0f, 230.5f, 60.0f, 5.5f);
        SolidBrush kb(Col(255, 42, 46, 58));
        FillRound(g, &kb, 46.0f, 215.0f, 116.0f, 16.5f, 4.0f);
        Pen kbe(Col(255, 24, 27, 36), 1.8f);
        DrawRound(g, &kbe, 46.0f, 215.0f, 116.0f, 16.5f, 4.0f);
        // 顶部细高光，小尺寸下也有立体感
        SolidBrush khi(Col(36, 255, 255, 255));
        FillRound(g, &khi, 50.0f, 216.4f, 108.0f, 1.8f, 0.9f);
        for (int row = 0; row < 2; ++row) {
            for (int i = 0; i < 8; ++i) {
                const float kx = 50.0f + i * 13.6f + row * 3.0f;
                const float ky = 218.6f + row * 6.0f;
                bool lit = false;
                if (s.tapPhaseL < 0.65f && row == 0 && (i == 2 || i == 3)) lit = true;
                if (s.tapPhaseR < 0.65f && row == 0 && (i == 5 || i == 6)) lit = true;
                SolidBrush key(lit ? Col(255, 255, 232, 156) : Col(255, 88, 96, 116));
                FillRound(g, &key, kx, ky, 10.0f, 4.2f, 1.8f);
            }
        }
        // 敲击瞬间键帽下方的暖光，让"噼里啪啦"更有冲击力
        if (wt > 0.05f) {
            auto keyGlow = [&](float ph, float px) {
                if (ph >= 0.7f) return;
                const int a = (int)(150.0f * (1.0f - ph / 0.7f) * wt);
                SolidBrush gl(Col(a, 255, 226, 150));
                FillEllipseC(g, &gl, px, 228.5f, 15.0f, 3.8f);
            };
            keyGlow(s.tapPhaseL, 78.0f);
            keyGlow(s.tapPhaseR, 142.0f);
            // 敲击瞬间的亮星：小尺寸下也能一眼看出"敲下去了"
            auto tapFlash = [&](float ph, float px) {
                if (ph >= 0.28f) return;
                const int a = (int)(220.0f * (1.0f - ph / 0.28f) * wt);
                SolidBrush core(Col(a, 255, 252, 220));
                FillEllipseC(g, &core, px, 213.5f, 4.2f, 3.0f);
                Pen ray(Col(a, 255, 226, 140), 2.2f);
                ray.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                g.DrawLine(&ray, px - 9.0f, 213.5f, px - 5.0f, 213.5f);
                g.DrawLine(&ray, px + 5.0f, 213.5f, px + 9.0f, 213.5f);
                g.DrawLine(&ray, px, 204.5f, px, 208.5f);
            };
            tapFlash(s.tapPhaseL, 82.0f);
            tapFlash(s.tapPhaseR, 146.0f);
        }
    }

    // ---- 鼠标垫 + 鼠标（鼠标跟着真实鼠标移动，右爪推着它）
    {
        SolidBrush msh(Col(34, 20, 16, 12));
        FillEllipseC(g, &msh, 197.0f, 233.5f, 30.0f, 5.0f);
        SolidBrush pad(Col(255, 66, 112, 172));
        FillRound(g, &pad, 168.0f, 215.0f, 58.0f, 20.5f, 5.0f);
        Pen pade(Col(255, 44, 78, 126), 1.6f);
        DrawRound(g, &pade, 168.0f, 215.0f, 58.0f, 20.5f, 5.0f);
        SolidBrush mo(Col(255, 236, 240, 246));
        FillEllipseC(g, &mo, petMouseX, petMouseY, 7.4f, 9.6f);
        Pen moe(Col(255, 90, 100, 118), 1.8f);
        DrawEllipseC(g, &moe, petMouseX, petMouseY, 7.4f, 9.6f);
        Pen wheel(Col(255, 90, 100, 118), 1.6f);
        g.DrawLine(&wheel, petMouseX, petMouseY - 5.2f, petMouseX, petMouseY - 2.0f);
    }

    // ---- 快速抬爪的残影：小尺寸下也能读出"动作很快"
    if (wt > 0.05f) {
        auto trail = [&](float px, float py, float ph) {
            if (ph >= 1.0f) return;
            const int a = (int)(105.0f * std::sin(kPi * ClampF(ph, 0.0f, 1.0f)) * wt);
            if (a <= 0) return;
            SolidBrush b(Col(a, 255, 236, 180));
            FillEllipseC(g, &b, px, py + 8.0f, 7.5f, 4.8f);
            FillEllipseC(g, &b, px, py + 15.0f, 5.2f, 3.2f);
        };
        trail(pawLx, pawLy, s.tapPhaseL);
        trail(pawRx, pawRy, s.tapPhaseR);
    }

    // ---- 手臂 + 猫爪
    {
        auto drawArm = [&](float sx, float sy, float px, float py, bool left) {
            const float c1x = sx + (left ? -8.0f : 8.0f);
            const float c1y = sy + 30.0f;
            const float c2x = (sx + px) * 0.5f;
            const float c2y = (sy + py) * 0.5f + 12.0f;
            GraphicsPath arm;
            arm.AddBezier(PointF(sx, sy), PointF(c1x, c1y), PointF(c2x, c2y), PointF(px, py));
            Pen pOut(Col(255, 138, 75, 30), 19.0f);
            pOut.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            Pen pIn(Col(255, 244, 166, 84), 14.0f);
            pIn.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawPath(&pOut, &arm);
            g.DrawPath(&pIn, &arm);
            SolidBrush bOut(Col(255, 138, 75, 30));
            SolidBrush bPaw(Col(255, 255, 246, 232));
            FillEllipseC(g, &bOut, px, py, 11.0f, 10.0f);
            FillEllipseC(g, &bPaw, px, py, 9.0f, 8.2f);
            Pen toe(Col(170, 138, 75, 30), 1.6f);
            toe.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawLine(&toe, px - 3.0f, py + 1.6f, px - 3.0f, py + 4.8f);
            g.DrawLine(&toe, px + 3.0f, py + 1.6f, px + 3.0f, py + 4.8f);
        };
        const float shLx = CAT_CX - 33.0f + bodyDx;
        const float shRx = CAT_CX + 33.0f + bodyDx;
        const float shY = 140.0f + bodyDy;
        drawArm(shLx, shY, pawLx, pawLy, true);
        drawArm(shRx, shY, pawRx, pawRy, false);
    }

    }   // end 小橘猫场景

    // ---- 特效：爱心 / 打字火花 / Zzz / 音符 / 小鱼
    for (const auto& h : s.hearts) {
        const float k = h.life / h.maxLife;
        const int a = (int)(255 * min(1.0f, k * 1.6f));
        SolidBrush hb(Col(a, 255, 96, 128));
        const float wob = std::sin((h.maxLife - h.life) * 5.0f + h.seed) * 4.0f;
        DrawHeart(g, &hb, h.x + wob, h.y, h.size * (0.7f + 0.3f * (1.0f - k)));
    }
    for (const auto& sp : s.sparks) {
        const float k = sp.life / sp.maxLife;
        const int a = (int)(225 * k);
        Pen spk(Col(a, 255, 232, 146), 2.4f);
        spk.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        const float r = 3.5f + (1.0f - k) * 7.0f;
        g.DrawLine(&spk, sp.x - r, sp.y, sp.x - r * 0.35f, sp.y - r * 0.55f);
        g.DrawLine(&spk, sp.x + r, sp.y, sp.x + r * 0.35f, sp.y - r * 0.55f);
        g.DrawLine(&spk, sp.x, sp.y - r, sp.x, sp.y - r * 1.5f);
    }
    for (const auto& c : s.chars) {
        const float k = c.life / c.maxLife;
        const int a = (int)(235 * min(1.0f, k * 1.8f));
        const float sc = c.size * (0.8f + 0.55f * (1.0f - k));
        wchar_t txt[2] = { c.ch, 0 };
        GraphicsState cs2 = g.Save();
        g.TranslateTransform(c.x + std::sin((c.maxLife - c.life) * 3.0f) * 3.0f, c.y);
        g.ScaleTransform(sc / 16.0f, sc / 16.0f);
        SolidBrush cb(Col(a, c.r, c.g, c.b));
        const Font& f = (c.ch == L'Z') ? *g_fZ : *g_fNote;
        DrawTextRect(g, txt, f, &cb, -15.0f, -12.0f, 30.0f, 24.0f);
        g.Restore(cs2);
    }
    if (feedW > 0.05f) {
        const int a = (int)(255 * ClampF(feedW, 0.0f, 1.0f));
        // 小鱼干
        const float fx = (s.skin == 1 ? 210.0f : CAT_CX + 44.0f) + std::sin(t * 3.0f) * 3.0f;
        const float fy = (s.skin == 1 ? 132.0f : 122.0f) + std::sin(t * 5.0f) * 2.0f;
        SolidBrush fb(Col(a, 120, 170, 230));
        FillEllipseC(g, &fb, fx, fy, 11.0f, 6.0f);
        GraphicsPath tailp;
        tailp.AddLine(PointF(fx + 9.0f, fy), PointF(fx + 18.0f, fy - 6.0f));
        tailp.AddLine(PointF(fx + 18.0f, fy - 6.0f), PointF(fx + 18.0f, fy + 6.0f));
        tailp.CloseFigure();
        g.FillPath(&fb, &tailp);
        SolidBrush fe(Col(a, 30, 50, 80));
        FillEllipseC(g, &fe, fx - 5.5f, fy - 1.5f, 1.5f, 1.5f);
        Pen fs(Col((int)(a * 0.6f), 255, 255, 255), 1.4f);
        g.DrawArc(&fs, fx - 5.0f, fy - 2.0f, 8.0f, 6.0f, 300.0f, 120.0f);
    }

    // 小橘猫场景 + 特效都画完了：撤掉下移偏移（鲸鱼娘本来就没加）
    if (s.skin == 0) g.ResetTransform();

    // ---- 缩放到当前档位大小（逻辑 340x310 → 输出 g_outW x g_outH）
    // 逻辑分辨率里画完再用高质量双三次缩下去：轮廓依旧平滑、细节不会锯齿；
    // 状态气泡改在输出分辨率上单独画，缩小后字号才看得清。
    static Bitmap* outBmp = nullptr;
    static Graphics* outGp = nullptr;
    static int outCacheW = 0, outCacheH = 0;
    if (!outBmp || outCacheW != g_outW || outCacheH != g_outH) {
        delete outGp; outGp = nullptr;
        delete outBmp; outBmp = nullptr;
        outBmp = new Bitmap(g_outW, g_outH, PixelFormat32bppPARGB);
        outGp = new Graphics(outBmp);
        outGp->SetSmoothingMode(SmoothingModeAntiAlias);
        outGp->SetPixelOffsetMode(PixelOffsetModeHalf);
        outGp->SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);
        outCacheW = g_outW;
        outCacheH = g_outH;
    }
    outGp->Clear(Color(0, 0, 0, 0));
    {
        ImageAttributes ia;
        ia.SetWrapMode(WrapModeTileFlipXY);
        outGp->SetCompositingMode(CompositingModeSourceCopy);
        outGp->SetInterpolationMode(InterpolationModeHighQualityBicubic);
        outGp->SetPixelOffsetMode(PixelOffsetModeHighQuality);
        outGp->DrawImage(bmp, Rect(0, 0, g_outW, g_outH), 0, 0, kW, kH, UnitPixel, &ia);
        outGp->SetCompositingMode(CompositingModeSourceOver);
        outGp->SetPixelOffsetMode(PixelOffsetModeHalf);
    }

    // ---- 状态气泡（输出分辨率上绘制，小尺寸下依然清晰）
    if (s.bubbleA > 0.02f && !s.bubbleText.empty()) {
        const int a = (int)(240 * s.bubbleA);
        RectF box;
        outGp->MeasureString(s.bubbleText.c_str(), -1, g_fTiny, PointF(0.0f, 0.0f), &box);
        const float bhx = (s.skin == 1 ? 170.0f : (CAT_CX + 20.0f)) * g_petScale;
        const float tw = box.Width + 10.0f;
        const float bh = (g_sizeIdx == PET_SIZE_SMALL) ? 12.0f :
                         (g_sizeIdx == PET_SIZE_LARGE) ? 18.0f : 14.0f;
        const float bx = ClampF(bhx - tw * 0.5f, 0.5f, (float)g_outW - tw - 0.5f);
        // 小橘猫整幅下移了 kCatDrop，气泡也跟着下移，保持贴在头顶上方
        const float by = (s.skin == 0) ? (kCatDrop * g_petScale + 1.0f) : 1.0f;
        SolidBrush bsh(Col((int)(a * 0.20f), 60, 40, 20));
        FillRound(*outGp, &bsh, bx + 0.5f, by + 1.0f, tw, bh, 7.0f);
        SolidBrush bgb(Col(a, 255, 252, 247));
        FillRound(*outGp, &bgb, bx, by, tw, bh, 7.0f);
        Pen bd(Col(a, 226, 210, 190), 1.0f);
        DrawRound(*outGp, &bd, bx, by, tw, bh, 7.0f);
        GraphicsPath tailp;
        tailp.AddLine(PointF(bhx - 2.5f, by + bh - 0.5f), PointF(bhx, by + bh + 3.0f));
        tailp.AddLine(PointF(bhx, by + bh + 3.0f), PointF(bhx + 2.5f, by + bh - 0.5f));
        tailp.CloseFigure();
        outGp->FillPath(&bgb, &tailp);
        SolidBrush tb(Col(a, 92, 70, 52));
        DrawTextRect(*outGp, s.bubbleText.c_str(), *g_fTiny, &tb, bx, by, tw, bh);
    }

    // ---- 拷贝到分层窗口（按当前档位的输出尺寸）
    static HDC hdcScreen = nullptr, hdcMem = nullptr;
    static HBITMAP hDib = nullptr;
    static void* dibBits = nullptr;
    static int dibW = 0, dibH = 0;
    if (!hdcScreen) hdcScreen = GetDC(nullptr);
    if (!hDib || dibW != g_outW || dibH != g_outH) {
        if (hDib) { DeleteObject(hDib); hDib = nullptr; }
        if (hdcMem) { DeleteDC(hdcMem); hdcMem = nullptr; }
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = g_outW;
        bi.bmiHeader.biHeight = -g_outH;          // top-down
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        hDib = CreateDIBSection(hdcScreen, &bi, DIB_RGB_COLORS, &dibBits, nullptr, 0);
        hdcMem = CreateCompatibleDC(hdcScreen);
        SelectObject(hdcMem, hDib);
        dibW = g_outW;
        dibH = g_outH;
    }
    BitmapData bd;
    Rect lockRect(0, 0, g_outW, g_outH);
    if (outBmp->LockBits(&lockRect, ImageLockModeRead, PixelFormat32bppPARGB, &bd) == Ok) {
        for (int y = 0; y < g_outH; ++y)
            memcpy((BYTE*)dibBits + (size_t)y * g_outW * 4, (BYTE*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)g_outW * 4);
        outBmp->UnlockBits(&bd);
    }
    POINT src = { 0, 0 };
    SIZE sz = { g_outW, g_outH };
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    UpdateLayeredWindow(s.hwnd, hdcScreen, nullptr, &sz, hdcMem, &src, 0, &bf, ULW_ALPHA);
}

// ---------------------------------------------------------------- 每帧逻辑
static void WakeUp() {
    if (!s.sleeping) return;
    s.sleeping = false;
    s.manualSleep = false;
    s.autoSleep = false;
}

static void PushChar(wchar_t ch, float x, float y, float vy, float size, float life, int r, int g, int b) {
    CharFx c;
    c.ch = ch; c.x = x; c.y = y; c.vy = vy; c.size = size; c.maxLife = c.life = life;
    c.r = r; c.g = g; c.b = b;
    s.chars.push_back(c);
}

// ---------------------------------------------------------------- 鲸鱼娘·全屏溜达 & 飞踢图标
static const float kPrankIdleSec = 45.0f;   // 多久没人陪她玩就开始闹别扭
static const int   kPrankMaxKicks = 3;      // 每轮最多走到 3 个图标面前各踢飞一个
static const float kPrankWaitAfterKicks = 30.0f; // 踢完一轮后先歇 30 秒，再继续去踢（图标保持乱着，等奖励才复原）
static const float kRoamSpeed = 58.0f;      // 平时溜达速度（屏幕像素 / 秒）
static const float kRoamToIconSpeed = 120.0f; // 去踢图标时哒哒哒小跑的速度

static void ShowBubbleNow(const wchar_t* txt) {
    s.bubbleText = txt;
    s.bubbleT = 0.0f;
}

// 复原优先：能覆盖还没来得及被主循环取走的飞踢动作
static void QueuePrankRestore() {
    g_prankAction.store(PRANK_RESTORE);
    g_prankIconsDirty.store(false);
}

// 逐个复原：只把指定下标的一个图标摆回原位；槽里有别的动作时返回 false（下一拍再试）
static bool QueuePrankRestoreOne(int idx) {
    if (idx < 0) return false;
    if (g_prankAction.load() != PRANK_NONE) return false;
    g_prankRestoreIdx.store(idx);
    int expect = 0;
    if (!g_prankAction.compare_exchange_strong(expect, PRANK_RESTORE_ONE)) return false;
    return true;
}

// 踢飞指定图标；槽里若已经压着「复原」就丢弃这次踢（奖励优先）。返回是否成功入队
static bool QueuePrankKick(int idx, float dirX, float dirY) {
    g_prankKickIdx.store(idx);
    g_prankKickDirX.store(dirX);
    g_prankKickDirY.store(dirY);
    int expect = 0;
    if (!g_prankAction.compare_exchange_strong(expect, PRANK_KICK_AT)) return false;
    g_prankIconsDirty.store(true);
    return true;
}

// 陪她玩 / 奖励她（喂小鱼干、摸摸头、拖她换位置）：重置无聊计时；若她在捣蛋就立刻停下、去把图标摆回原位
static void WhaleOnPlayed(bool isReward) {
    s.playIdle = 0.0f;
    s.roamPauseT = max(s.roamPauseT, 3.0f);   // 先停在她被摸 / 被喂的地方撒个娇
    s.roamTargetIdx = -1;
    s.roamMode = 0;
    s.roamKickSent = false;
    if (s.skin != 1) return;
    if (s.prankStage == 2 || s.prankStage == 3) {
        QueuePrankRestore();
        s.prankStage = 4;
        s.prankRestoreT = 1.15f;
        s.whaleJumpT = 0.0f;
        s.whaleJumpKind = 5;
        s.whaleNextAct = 6.0f;
        ShowBubbleNow(isReward ? L"小鱼干！摆回去～" : L"这还差不多～");
    } else if (s.prankStage == 4) {
        // 已经在摆回去了，不重复触发
    } else if (s.prankStage == 1 || s.prankStage == 5) {
        s.prankStage = 0;
        s.prankCount = 0;
        s.prankTimer = 0.0f;
    }
}

// ---------------------------------------------------------------- 鲸鱼娘：全屏溜达 / 走到图标前飞踢
static void RoamApplyPos(float fx, float fy, bool stance)
{
    RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (!stance) {
        // 平时溜达：留在工作区内，整只都在屏幕上
        const float maxX = (float)std::max((int)wa.left, (int)wa.right - g_outW);
        const float maxY = (float)std::max((int)wa.top, (int)wa.bottom - g_outH);
        fx = ClampF(fx, (float)wa.left, maxX);
        fy = ClampF(fy, (float)wa.top, maxY);
    } else {
        // 踢图标站位：允许探出屏幕左右边一点，让踢出去的脚正好够到边缘的图标
        const float minX = (float)wa.left - 96.0f, maxX = (float)wa.right - g_outW + 96.0f;
        const float minY = (float)wa.top - 44.0f, maxY = (float)wa.bottom - g_outH + 44.0f;
        fx = ClampF(fx, minX, std::max(minX, maxX));
        fy = ClampF(fy, minY, std::max(minY, maxY));
    }
    s.roamX = fx; s.roamY = fy;
    const int ix = (int)std::llround(fx), iy = (int)std::llround(fy);
    if (ix != s.winX || iy != s.winY) {
        s.winX = ix; s.winY = iy;
        if (s.hwnd) SetWindowPos(s.hwnd, nullptr, ix, iy, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
}

static void RoamStopWalk(float dt, float k = 10.0f)
{
    s.roamWalkW += (0.0f - s.roamWalkW) * (1.0f - std::exp(-dt * k));
    s.roamFace *= std::exp(-dt * 5.0f);
}

// 捣蛋阶段 2：溜达到某个没被踢过的图标左边，站定 → 飞踢 → 只踢飞那一个
static void TickWhaleRoamToIcon(float dt)
{
    RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const float spd = kRoamToIconSpeed * ClampF(s.anim.speed, 0.65f, 1.5f);
    const std::vector<pet::PrankIconInfo> targets = SnapshotIconTargets();
    auto findInfo = [&](int idx, pet::PrankIconInfo& out) -> bool {
        for (const auto& t : targets) if (t.index == idx) { out = t; return true; }
        return false;
    };

    // 正在飞踢：等踢腿伸到最远时把那只图标踢飞
    if (s.roamMode == 3) {
        RoamStopWalk(dt, 14.0f);
        const float wantFace = (s.roamKickDX >= 0.0f) ? 1.0f : -1.0f;
        s.roamFace += (wantFace - s.roamFace) * (1.0f - std::exp(-dt * 12.0f));
        pet::PrankIconInfo info;
        const bool ok = findInfo(s.roamTargetIdx, info);
        if (!s.roamKickSent && s.whaleJumpT >= 0.46f && ok) {
            float dirX = s.roamKickDX, dirY = s.roamKickDY;
            // 用踢出去的脚 → 图标 实时方向再校一次（图标被踢飞的方向自然远离她）
            const float footLocalX = (s.roamKickDX < 0.0f) ? 116.0f : 242.0f;
            const float footX = (float)s.winX + footLocalX * g_petScale;
            const float footY = (float)s.winY + 268.0f * g_petScale;
            const float vx = info.cx - footX, vy = info.cy - footY;
            const float vl = std::sqrt(vx * vx + vy * vy);
            if (vl > 4.0f) { dirX = vx / vl; dirY = vy / vl; }
            if (!QueuePrankKick(info.index, dirX, dirY)) return;   // 槽里压着别的动作：下一帧再踢一次，别漏掉
            s.roamKickSent = true;
            s.prankCount++;
            ShowBubbleNow(L"看我的飞踢！");
            // 脚尖处炸开一圈小星星 + “啪”，让踢中的反馈更明显（左踢时整体镜像到角色左侧）
            const float kDir = (s.roamKickDX < 0.0f) ? -1.0f : 1.0f;
            const float kEffectX = (s.roamKickDX < 0.0f) ? 79.0f : 268.0f;   // 左脚中心本地 x≈116，向外偏移
            const float kStarX = (s.roamKickDX < 0.0f) ? 109.0f : 238.0f;
            PushChar(L'啪', kEffectX + (float)(rand() % 16 - 8), 236.0f, -12.0f * kDir, 16.0f, 0.8f, 255, 196, 96);
            for (int k = 0; k < 7; ++k) {
                const float ang = (float)k / 7.0f * 2.0f * kPi + 0.25f;
                SparkFx sp;
                sp.x = kStarX + std::cos(ang) * 9.0f * kDir;
                sp.y = 262.0f + std::sin(ang) * 9.0f;
                sp.vx = std::cos(ang) * 52.0f * kDir;
                sp.vy = std::sin(ang) * 52.0f;
                sp.life = sp.maxLife = 0.34f;
                s.sparks.push_back(sp);
            }
        }
        if (s.whaleJumpT >= 1.0f) {
            s.roamMode = 0;
            s.roamWait = 0.55f;
            s.roamTargetIdx = -1;
            if (s.prankCount >= kPrankMaxKicks) {
                s.prankStage = 3;               // 这一轮踢够了：先哼一会儿，待会儿自己摆回去再继续
                s.prankTimer = kPrankWaitAfterKicks;
                ShowBubbleNow(L"哼，等会儿还要踢！");
            }
        }
        return;
    }

    pet::PrankIconInfo info;
    if (s.roamTargetIdx >= 0 && !findInfo(s.roamTargetIdx, info)) {
        s.roamTargetIdx = -1;                   // 目标没了 / 被收走
        s.roamMode = 0;
        s.roamWait = 0.0f;
    }
    if (s.roamTargetIdx < 0) {
        RoamStopWalk(dt);
        s.roamWait -= dt;
        if (s.roamWait > 0.0f) return;
        // 先把每个候选的评分算好（含随机抖动），再按分数排序。
        // 注意：不能在 std::sort 的比较器里调用 rand()/做有副作用的计算——
        // 比较结果必须满足严格弱序，否则排序会越界写坏堆（0xC0000374 闪退）。
        const float charCx = s.roamX + 170.0f * g_petScale;
        const float charCy = s.roamY + 155.0f * g_petScale;
        const float sxMin0 = (float)wa.left - 96.0f, sxMax0 = (float)wa.right - g_outW + 96.0f;
        const float maxStanceX = std::max(sxMin0, sxMax0);
        struct RoamCand { float score; int idx; float standX; };
        std::vector<RoamCand> cand;
        cand.reserve(targets.size());
        const float syMin0 = (float)wa.top - 44.0f;
        const float maxStanceY = std::max(syMin0, (float)wa.bottom - g_outH + 44.0f);
        auto collectCands = [&](bool allowKicked) {
            cand.clear();
            for (const auto& t : targets) {
                if (t.index < 0) continue;
                if (!allowKicked && t.kicked) continue;   // 先挑还没被踢飞的；全踢过了就再踢已经飞走的
                if (t.cx < wa.left - 8.0f || t.cx > wa.right + 8.0f || t.cy < wa.top - 8.0f || t.cy > wa.bottom + 8.0f) continue;
                const float stanceY = ClampF(t.cy - 268.0f * g_petScale, syMin0, maxStanceY);
                // 左右两个方向都算一遍：站图标左边 → 右脚朝右踢；站图标右边 → 左脚朝左踢。
                // 两边都站得下时按“离当前站位更近 + 随机抖动”挑，所以不会永远只往右边踢。
                bool has = false;
                RoamCand best = {};
                auto trySide = [&](float sideX, float dir) {
                    if (sideX < sxMin0 - 6.0f || sideX > maxStanceX + 6.0f) return;   // 这一侧超出可站位范围
                    const float sx = ClampF(sideX, sxMin0, maxStanceX);
                    const float footLocal = (dir > 0.0f) ? 242.0f : 116.0f; // 右脚在本地 x≈242，左脚在本地 x≈116
                    if (std::fabs(sx + footLocal * g_petScale - t.cx) > 24.0f) return; // 脚尖够不到图标中心
                    const float stanceCx = sx + 170.0f * g_petScale;
                    const float stanceCy = stanceY + 155.0f * g_petScale;
                    const float d = std::sqrt((stanceCx - charCx) * (stanceCx - charCx) +
                                              (stanceCy - charCy) * (stanceCy - charCy));
                    const float score = d + (float)(rand() % 120);
                    if (!has || score < best.score) { best = { score, t.index, sx }; has = true; }
                };
                trySide(t.cx - 242.0f * g_petScale, +1.0f);              // 站左边，右腿向右踢
                trySide(t.cx - 116.0f * g_petScale, -1.0f);              // 站右边，左腿向左踢（不用镜像，换左腿）
                if (has) cand.push_back(best);
            }
        };
        collectCands(false);
        if (cand.empty()) collectCands(true);
        if (cand.empty()) {                     // 没有可踢的图标：哼一会儿，等下一轮再看看
            s.prankStage = 3;
            s.prankTimer = kPrankWaitAfterKicks;
            ShowBubbleNow(s.prankCount > 0 ? L"哼，等会儿还要踢！" : L"没图标可踢…哼");
            return;
        }
        // 优化选目标：优先「站到左侧、右腿正好够得着」的图标，再优先离她近的（少走路、不横穿整个桌面），在最近的 5 个里随机挑
        std::sort(cand.begin(), cand.end(), [](const RoamCand& a, const RoamCand& b) {
            if (a.score < b.score) return true;
            if (b.score < a.score) return false;
            return a.idx < b.idx;               // 同分按下标定序，保证严格弱序
        });
        const int pickN = std::min((int)cand.size(), 5);
        const RoamCand pick = cand[(size_t)(rand() % pickN)];
        s.roamTargetIdx = pick.idx;
        findInfo(s.roamTargetIdx, info);
        s.roamMode = 2;
        // 站到图标旁：站左侧就右腿向右踢，站右侧就镜像角色用左脚向左踢
        const float sx = pick.standX;
        const float sy = info.cy - 268.0f * g_petScale;
        const float sxMin = (float)wa.left - 96.0f, sxMax = (float)wa.right - g_outW + 96.0f;
        const float syMin = (float)wa.top - 44.0f, syMax = (float)wa.bottom - g_outH + 44.0f;
        s.roamTX = ClampF(sx, sxMin, std::max(sxMin, sxMax));
        s.roamTY = ClampF(sy, syMin, std::max(syMin, syMax));
        s.roamWait = 0.0f;
    }
    // 朝图标旁的站位走过去
    const float dx = s.roamTX - s.roamX, dy = s.roamTY - s.roamY;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float step = dt * spd;
    if (dist <= step + 1.5f) {
        RoamApplyPos(s.roamTX, s.roamTY, true);
        RoamStopWalk(dt, 18.0f);
        s.roamMode = 3;                         // 站定 → 起脚飞踢
        s.whaleJumpT = 0.0f;
        s.whaleJumpKind = 4;
        s.roamKickSent = false;
        s.roamKickDX = (info.cx >= s.roamX + 242.0f * g_petScale) ? 1.0f : -1.0f;
        s.roamKickDY = 0.0f;
        ShowBubbleNow(L"就决定是你啦！");
    } else {
        RoamApplyPos(s.roamX + dx / dist * step, s.roamY + dy / dist * step, true);
        s.roamWalkW += (1.0f - s.roamWalkW) * (1.0f - std::exp(-dt * 12.0f));
        const float tf = ClampF(dx / 80.0f, -1.0f, 1.0f);
        s.roamFace += (tf - s.roamFace) * (1.0f - std::exp(-dt * 8.0f));
    }
}

// 鲸鱼娘：平时全屏随机溜达（走到目标点 → 歇一会儿 → 再换地方）；闹脾气时站定跺脚，复原时站定跳舞
static void TickWhaleRoam(float dt)
{
    if (s.whaleForm) return;
    const WhaleAnimCfg& wa = s.anim;
    if (s.dragging || s.menuOpen) {             // 用户正拖着她 / 开着菜单：别抢位置
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        RoamStopWalk(dt);
        s.roamTargetIdx = -1;
        if (s.roamMode == 2 || s.roamMode == 3) { s.roamMode = 0; s.roamWait = 0.0f; }
        return;
    }
    if (!s.roamInited) { s.roamInited = true; s.roamX = (float)s.winX; s.roamY = (float)s.winY; }
    if (std::fabs(s.roamX - (float)s.winX) > 24.0f || std::fabs(s.roamY - (float)s.winY) > 24.0f) {
        // 窗口被外部挪过（拖动 / 换尺寸重新居中）：从新位置重新起步，别把人瞬移回去
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        s.roamMode = 0; s.roamWait = 0.6f; s.roamTargetIdx = -1;
        RoamStopWalk(dt, 20.0f);
    }

    if (s.whaleForm) { s.whaleNextSwim = kWhaleCleanupInterval; }
    const bool active = wa.roam && !wa.paused && !s.sleeping;
    if (!active) {
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        RoamStopWalk(dt);
        s.roamMode = 0; s.roamTargetIdx = -1; s.roamWait = 0.0f;
        return;
    }
    if (s.roamPauseT > 0.0f) {                  // 刚被摸头 / 喂食 / 拖完：原地撒会儿娇再继续溜达
        s.roamPauseT -= dt;
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        RoamStopWalk(dt);
        return;
    }
    if (s.musicW > 0.35f) {                     // 跟着音乐跳舞：站定跳，不四处溜达也不去踢图标
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        RoamStopWalk(dt);
        s.roamMode = 0; s.roamTargetIdx = -1; s.roamWait = 0.0f;
        return;
    }
    const int stage = s.prankStage;
    if (stage == 1 || stage == 4 || (stage == 5 && s.whaleJumpT < 1.0f)) {
        RoamStopWalk(dt);                       // 跺脚 / 魔法复原舞：站定表演
        if (stage == 4) { s.roamMode = 0; s.roamTargetIdx = -1; s.roamWait = 0.0f; }
        return;
    }
    if (stage == 2) { TickWhaleRoamToIcon(dt); return; }
    if (s.roamMode == 2 || s.roamMode == 3) { s.roamMode = 0; s.roamWait = 0.0f; s.roamTargetIdx = -1; }

    // 随机表演（转圈跳 / 摇摆舞 / 伸懒腰）时站定跳完再走
    if (s.whaleJumpT < 1.0f) { RoamStopWalk(dt); return; }

    RECT wrc = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wrc, 0);
    const float minX = (float)wrc.left, maxX = (float)std::max((int)wrc.left, (int)wrc.right - g_outW);
    const float minY = (float)wrc.top, maxY = (float)std::max((int)wrc.top, (int)wrc.bottom - g_outH);

    if (s.roamMode != 1) {
        // 歇脚：同步位置（可能刚被换尺寸居中），倒计时结束挑一个远处的新目标
        s.roamX = (float)s.winX; s.roamY = (float)s.winY;
        RoamStopWalk(dt);
        s.roamWait -= dt;
        if (s.roamWait > 0.0f) return;
        float bx = s.roamX, by = s.roamY;
        for (int k = 0; k < 10; ++k) {
            const float tx = minX + (float)(rand() % 1000) / 1000.0f * (maxX - minX);
            const float ty = minY + (float)(rand() % 1000) / 1000.0f * (maxY - minY);
            if (std::fabs(tx - s.roamX) + std::fabs(ty - s.roamY) >= 220.0f) { bx = tx; by = ty; break; }
        }
        s.roamTX = bx; s.roamTY = by;
        s.roamMode = 1;
        return;
    }
    // 溜达中：匀速走过去（闹脾气阶段 3 走得慢悠悠）
    const float spd = kRoamSpeed * ClampF(wa.speed, 0.6f, 1.6f) * (stage == 3 ? 0.72f : 1.0f);
    const float dx = s.roamTX - s.roamX, dy = s.roamTY - s.roamY;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float step = dt * spd;
    if (dist <= step + 0.5f) {
        RoamApplyPos(s.roamTX, s.roamTY, false);
        s.roamMode = 0;
        s.roamWait = 1.8f + (float)(rand() % 34) / 10.0f;   // 歇 1.8~5.1 秒再换地方
        RoamStopWalk(dt, 8.0f);
    } else {
        RoamApplyPos(s.roamX + dx / dist * step, s.roamY + dy / dist * step, false);
        s.roamWalkW += (1.0f - s.roamWalkW) * (1.0f - std::exp(-dt * 10.0f));
        const float tf = ClampF(dx / 90.0f, -1.0f, 1.0f);
        s.roamFace += (tf - s.roamFace) * (1.0f - std::exp(-dt * 6.0f));
    }
}


// ---------------------------------------------------------------- 鲸鱼变身：开始 / 结束 / 逐帧游动
static void StartWhaleSwim(bool cleanup = false) {
    if (s.skin != 1 || s.whaleForm) return;
    if (s.sleeping) { s.sleeping = false; s.manualSleep = false; s.autoSleep = false; }
    // 5 分钟自动轮换：变身小鲸鱼，把被鲸鱼娘踢乱的图标逐个摆回原位
    s.whaleRestoreQueue.clear();
    s.whaleCleanupIdx = -1;
    s.whaleCleanupEnding = false;
    s.whaleCleanupWait = 0.45f;
    if (cleanup) {
        std::vector<pet::PrankIconInfo> targets = SnapshotIconTargets();
        for (const auto& t : targets) {
            if (t.kicked) s.whaleRestoreQueue.push_back(t.index);
        }
        if (s.whaleRestoreQueue.empty()) cleanup = false;   // 没有乱的图标，就当作一次普通游动
    }
    if (cleanup) {
        // 打断当前的捣蛋循环，收尾由小鲸鱼逐个整理
        s.prankStage = 0;
        s.prankCount = 0;
        s.prankTimer = 0.0f;
        s.prankRestoreT = 0.0f;
        s.roamKickSent = false;
        s.playIdle = 0.0f;
    }
    s.whaleCleanup = cleanup;
    RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const float minX = (float)wa.left, maxX = (float)std::max((int)wa.left, (int)wa.right - g_outW);
    const float minY = (float)wa.top, maxY = (float)std::max((int)wa.top, (int)wa.bottom - g_outH);
    const float curX = ClampF(s.roamInited ? s.roamX : (float)s.winX, minX, maxX);
    const float curY = ClampF(s.roamInited ? s.roamY : (float)s.winY, minY, maxY);
    int dir = (curX < (minX + maxX) * 0.5f) ? 1 : -1;
    float endX = ClampF(curX + dir * std::max(420.0f, (maxX - minX) * 0.68f), minX, maxX);
    if (std::fabs(endX - curX) < 220.0f) {
        dir = -dir;
        endX = ClampF(curX + dir * std::max(420.0f, (maxX - minX) * 0.68f), minX, maxX);
    }
    s.whaleForm = true;
    s.whaleFormT = 0.0f;
    s.whaleFormDur = 9.0f;
    s.whaleSwimX0 = curX;
    s.whaleSwimX1 = endX;
    s.whaleSwimDir = dir;
    const float margin = 26.0f;
    const float yLo = std::min(maxY, minY + margin), yHi = std::max(yLo, maxY - margin);
    s.whaleSwimBaseY = ClampF(curY, yLo, yHi);
    s.whaleSwimAmp = 22.0f * ClampF(s.anim.amp, 0.6f, 1.3f);
    s.whaleSwimPhase = 0.0f;
    s.roamMode = 0;
    s.roamTargetIdx = -1;
    s.roamWait = 0.0f;
    s.whaleJumpT = 9.0f;
    ShowBubbleNow(cleanup ? L"变身小鲸鱼，去把图标摆好～" : L"变身小鲸鱼～");
    for (int i = 0; i < 8; ++i) {
        PushChar(L'o', 170.0f + (float)(rand() % 160 - 80), 140.0f + (float)(rand() % 100 - 50),
                 (float)(rand() % 20 - 10), -24.0f, 1.1f, 170, 230, 255);
    }
}

static void EndWhaleSwim(bool arrived) {
    if (!s.whaleForm) return;
    const bool wasCleanup = s.whaleCleanup;
    // 整理途中被拖动 / 被音乐打断：兜底把剩下的图标一次性摆回去
    if (wasCleanup && (s.whaleCleanupIdx >= 0 || !s.whaleRestoreQueue.empty())) {
        QueuePrankRestore();
    }
    s.whaleForm = false;
    s.whaleCleanup = false;
    s.whaleCleanupEnding = false;
    s.whaleCleanupIdx = -1;
    s.whaleCleanupWait = 0.0f;
    s.whaleRestoreQueue.clear();
    s.whaleFormT = 0.0f;
    s.roamX = (float)s.winX;
    s.roamY = (float)s.winY;
    s.roamMode = 0;
    s.roamTargetIdx = -1;
    s.roamWait = 1.4f;
    s.whaleNextSwim = kWhaleCleanupInterval;   // 每 5 分钟一轮自动变身整理
    RoamStopWalk(1.0f, 20.0f);
    if (arrived) ShowBubbleNow(wasCleanup ? L"图标都摆好啦～" : L"游回来啦～");
    for (int i = 0; i < 6; ++i) {
        PushChar(L'o', 170.0f + (float)(rand() % 120 - 60), 160.0f + (float)(rand() % 80 - 40),
                 (float)(rand() % 16 - 8), -18.0f, 0.9f, 190, 236, 255);
    }
}

// 小鲸鱼整理模式：一条一条游到被踢乱的图标处，把它单独动画摆回原位
static void TickWhaleCleanup(float dt) {
    if (s.dragging || s.menuOpen) return;
    const float sp = 620.0f * ClampF(s.anim.speed, 0.55f, 1.6f);
    std::vector<pet::PrankIconInfo> targets = SnapshotIconTargets();
    auto findInfo = [&](int idx, pet::PrankIconInfo& out) -> bool {
        for (const auto& t : targets) {
            if (t.index == idx) { out = t; return true; }
        }
        return false;
    };
    if (s.whaleCleanupEnding) {
        s.whaleCleanupWait -= dt;
        if (s.whaleCleanupWait <= 0.0f) EndWhaleSwim(true);
        return;
    }
    if (s.whaleCleanupWait > 0.0f) { s.whaleCleanupWait -= dt; return; }
    if (s.whaleCleanupIdx < 0) {
        bool picked = false;
        while (!s.whaleRestoreQueue.empty()) {
            int idx = s.whaleRestoreQueue.front();
            s.whaleRestoreQueue.erase(s.whaleRestoreQueue.begin());
            pet::PrankIconInfo info;
            if (findInfo(idx, info) && info.kicked) {
                s.whaleCleanupIdx = idx;
                picked = true;
                break;
            }
        }
        if (!picked) {
            // 全部逐个摆好了：做一次整体兜底（清理脏标记 / 处理隐藏图标），然后游回去
            s.whaleCleanupEnding = true;
            s.whaleCleanupWait = 0.95f;
            QueuePrankRestore();
            ShowBubbleNow(L"图标都摆好啦～");
            return;
        }
    }
    pet::PrankIconInfo info;
    if (!findInfo(s.whaleCleanupIdx, info) || !info.kicked) {
        s.whaleCleanupIdx = -1;
        s.whaleCleanupWait = 0.08f;
        return;
    }
    RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const float minX = (float)wa.left, maxX = (float)std::max((int)wa.left, (int)wa.right - g_outW);
    const float minY = (float)wa.top, maxY = (float)std::max((int)wa.top, (int)wa.bottom - g_outH);
    // 小鲸鱼视觉中心在窗口本地 (170,155) 附近，让中心对准图标
    const float tx = ClampF(info.cx - 170.0f * g_petScale, minX, maxX);
    const float ty = ClampF(info.cy - 155.0f * g_petScale, minY, maxY);
    const float dx = tx - s.roamX, dy = ty - s.roamY;
    const float dist = std::sqrt(dx * dx + dy * dy);
    const float step = sp * dt;
    if (dist <= step + 12.0f) {
        RoamApplyPos(tx, ty, false);
        s.roamX = tx; s.roamY = ty;
        if (QueuePrankRestoreOne(s.whaleCleanupIdx)) {
            s.whaleSwimDir = (info.cx >= tx + 170.0f * g_petScale) ? 1 : -1;
            s.whaleCleanupIdx = -1;
            s.whaleCleanupWait = 0.55f;
            ShowBubbleNow(L"这个摆回去～");
            for (int i = 0; i < 5; ++i) {
                PushChar(L'★', 170.0f + (float)(rand() % 60 - 30), 150.0f + (float)(rand() % 44 - 22),
                         (float)(rand() % 26 - 13), -22.0f, 0.7f, 255, 232, 150);
            }
        } else {
            s.whaleCleanupWait = 0.08f;   // 动作槽忙，稍等再发
        }
    } else {
        s.whaleSwimDir = (dx >= 0.0f) ? 1 : -1;
        const float nx = ClampF(s.roamX + dx / dist * step, minX, maxX);
        const float ny = ClampF(s.roamY + dy / dist * step, minY, maxY);
        RoamApplyPos(nx, ny, false);
    }
}

static void TickWhaleSwim(float dt) {
    if (s.dragging || s.menuOpen) {
        // 用户拖动 / 打开菜单时暂停游动路径，保持当前位置
        s.whaleSwimX0 = (float)s.winX;
        s.whaleSwimX1 = (float)s.winX;
        s.whaleSwimBaseY = (float)s.winY;
        return;
    }
    if (s.whaleCleanup) { TickWhaleCleanup(dt); return; }
    const float sp = ClampF(s.anim.speed, 0.6f, 1.6f);
    s.whaleFormT += dt * sp;
    const float u = ClampF(s.whaleFormT / s.whaleFormDur, 0.0f, 1.0f);
    const float e = u * u * (3.0f - 2.0f * u);
    const float x = s.whaleSwimX0 + (s.whaleSwimX1 - s.whaleSwimX0) * e;
    const float wave = std::sin(u * kPi * 2.0f + s.whaleSwimPhase) * s.whaleSwimAmp;
    const float y = s.whaleSwimBaseY + wave;
    RoamApplyPos(x, y, false);
    s.roamX = x; s.roamY = y;
    if (u >= 1.0f) EndWhaleSwim(true);
}

static void Tick(float dt) {
    s.time += dt;
    const DWORD now = GetTickCount();

    // 键盘：每次按键触发对应爪子一次大幅快速敲击（左右交替），连敲时能量升高、动作更夸张
    const int kc = g_keyCount.load();
    if (kc != s.lastKeyCount) {
        int d = kc - s.lastKeyCount;
        if (d > 6) d = 6;
        s.lastKeyCount = kc;
        s.tapPaw ^= 1;
        if (s.tapPaw == 0) s.tapPhaseL = 0.0f; else s.tapPhaseR = 0.0f;
        s.typeEnergy = min(1.0f, s.typeEnergy + 0.16f + 0.05f * d);
        s.codeScrollTarget += 24.0f * d;
        if (s.syncOn && !s.sleeping) {
            const float sx = (s.tapPaw == 0) ? 82.0f : 146.0f;
            for (int i = 0; i < 3; ++i) {
                SparkFx sp;
                sp.x = sx + (float)(rand() % 12 - 6);
                sp.y = 212.0f;
                sp.vx = (float)(rand() % 26 - 13);
                sp.vy = -(20.0f + (float)(rand() % 24));
                sp.maxLife = sp.life = 0.20f + (float)(rand() % 10) / 100.0f;
                s.sparks.push_back(sp);
            }
        }
        if (s.sleeping) WakeUp();
    }
    const float phaseStep = dt / kTapDur;
    if (s.tapPhaseL < 9.0f) s.tapPhaseL += phaseStep;
    if (s.tapPhaseR < 9.0f) s.tapPhaseR += phaseStep;
    s.typeEnergy *= std::exp(-dt * 2.4f);

    // 鼠标：累计移动量驱动爪子推鼠标 + 眼睛跟随方向
    const int mdx = g_mouseDx.exchange(0);
    const int mdy = g_mouseDy.exchange(0);
    if (mdx != 0 || mdy != 0) {
        const float k = min(1.0f, dt * 10.0f);
        s.mouseVecX += (ClampF((float)mdx, -30.0f, 30.0f) - s.mouseVecX) * k;
        s.mouseVecY += (ClampF((float)mdy, -30.0f, 30.0f) - s.mouseVecY) * k;
        s.petMouseX = ClampF(s.petMouseX + mdx * 0.07f, -13.0f, 13.0f);
        s.petMouseY = ClampF(s.petMouseY + mdy * 0.07f, -5.5f, 5.5f);
        if (s.sleeping) WakeUp();
    } else {
        s.mouseVecX *= std::exp(-dt * 6.0f);
        s.mouseVecY *= std::exp(-dt * 6.0f);
    }
    s.petMouseX *= std::exp(-dt * 1.6f);
    s.petMouseY *= std::exp(-dt * 1.6f);

    // 瞳孔跟随真实光标
    POINT cur = {};
    if (GetCursorPos(&cur)) {
        const float relX = (float)(cur.x - s.winX) - (s.skin == 1 ? 170.0f : (CAT_CX + 40.0f)) * g_petScale;
        const float relY = (float)(cur.y - s.winY) - PetHeadY() * g_petScale;
        const float d = std::sqrt(relX * relX + relY * relY);
        if (d > 1.0f) {
            const float tx = ClampF(relX / max(d, 160.0f) * 2.6f, -2.6f, 2.6f);
            const float ty = ClampF(relY / max(d, 160.0f) * 2.2f, -2.2f, 2.2f);
            const float k = min(1.0f, dt * 8.0f);
            s.lookX += (tx - s.lookX) * k;
            s.lookY += (ty - s.lookY) * k;
        }
    }

    // 同步判定：打字 > 鼠标 > 看电视 > 待机
    const DWORD lastKey = g_lastKeyTick.load();
    const DWORD lastMouse = g_lastMouseTick.load();
    const bool typing = s.syncOn && !s.sleeping && (now - lastKey < 800);
    const bool mousing = s.syncOn && !s.sleeping && (now - lastMouse < 450);
    const bool watching = s.syncOn && !s.sleeping && (g_watching.load() != 0);
    float tt = 0.0f, tm = 0.0f, tv = 0.0f;
    if (typing) tt = 1.0f;
    else if (mousing) tm = 1.0f;
    else if (watching) tv = 1.0f;
    const float k = 1.0f - std::exp(-dt * 9.0f);
    s.wt += (tt - s.wt) * k;
    s.wm += (tm - s.wm) * k;
    s.wv += (tv - s.wv) * k;

    // 系统音频：有音乐/声音在播放时，鲸鱼娘跟着节拍跳舞；同时播放音乐期间不算「没人陪她玩」
    {
        const int peakRaw = g_audioPeak.load();
        const float lvNow = ClampF((float)peakRaw / 2600.0f, 0.0f, 1.0f);
        s.audioLevel += (lvNow - s.audioLevel) * (1.0f - std::exp(-dt * (lvNow > s.audioLevel ? 26.0f : 9.0f)));
        s.audioAvg += (lvNow - s.audioAvg) * (1.0f - std::exp(-dt * 1.1f));
        if (peakRaw > 42) s.musicHold = 1.8f;
        else s.musicHold = max(0.0f, s.musicHold - dt);
        const bool musicAudio = s.musicHold > 0.0f;
        // 自动睡着时如果开始放音乐，鲸鱼娘会醒来跳舞（手动点睡觉的保持睡觉）
        if (musicAudio && s.skin == 1 && s.sleeping && !s.manualSleep && !s.anim.paused) WakeUp();
        const bool musicNow = musicAudio && !s.sleeping && !s.anim.paused;
        if (musicNow && s.audioLevel > s.audioAvg * 1.18f + 0.05f && s.audioLevel > 0.08f && s.musicBeatCd <= 0.0f) {
            s.musicBeat = 1.0f;
            s.musicBeatCd = 0.16f;
            s.musicSide = -s.musicSide;
        }
        s.musicBeatCd = max(0.0f, s.musicBeatCd - dt);
        s.musicBeat *= std::exp(-dt * 5.2f);
        if (musicNow) {
            s.musicDanceT += dt * (0.9f + 0.45f * s.audioLevel);
            const float autoSway = std::sin(s.musicDanceT * 3.2f);
            const float targetSway = (0.55f * (float)s.musicSide + 0.45f * autoSway) *
                                     (0.55f + 0.55f * ClampF(s.audioLevel * 1.2f, 0.0f, 1.0f));
            s.musicSway += (targetSway - s.musicSway) * (1.0f - std::exp(-dt * 8.0f));
        } else {
            s.musicSway *= std::exp(-dt * 5.0f);
        }
        const float mwTarget = (s.skin == 1 && musicNow && !s.dragging && s.prankStage != 4) ? 1.0f : 0.0f;
        s.musicW += (mwTarget - s.musicW) * (1.0f - std::exp(-dt * 5.0f));
    }
    const bool mediaCalm = s.musicHold > 0.0f || (g_watching.load() != 0);   // 放着音乐 / 全屏盖住桌面：不捣蛋

    // 自动睡觉：2.5 分钟无键鼠操作且没在看视频 / 听音乐
    const DWORD lastInput = max(lastKey, lastMouse);
    if (s.syncOn && !s.manualSleep && !s.sleeping && !watching && !mediaCalm && (now - lastInput > 150000)) {
        s.autoSleep = true;
        s.sleeping = true;
    }
    s.sleepW += ((s.sleeping ? 1.0f : 0.0f) - s.sleepW) * (1.0f - std::exp(-dt * 5.0f));

    if (s.petTimer > 0.0f) s.petTimer = max(0.0f, s.petTimer - dt);
    if (s.feedTimer > 0.0f) s.feedTimer = max(0.0f, s.feedTimer - dt);
    s.petW += ((s.petTimer > 0.0f ? 1.0f : 0.0f) - s.petW) * (1.0f - std::exp(-dt * 8.0f));
    s.feedW += ((s.feedTimer > 0.0f ? 1.0f : 0.0f) - s.feedW) * (1.0f - std::exp(-dt * 8.0f));

    // 鲸鱼娘：矢量动画时间（乘速度；暂停时冻结）+ 动作表演推进 + 待机自动表演 + 打字时飘音符 + 拖动惯性
    s.whaleDragVel *= std::exp(-dt * 6.0f);
    {
        const WhaleAnimCfg& wa = s.anim;
        if (!wa.paused) {
            s.whaleAnimT += dt * wa.speed;
            if (s.whaleAnimT > 3600.0f) s.whaleAnimT -= 3600.0f;   // 长时间运行保持浮点精度
        }
        if (s.skin == 1) {
            const float actSpd = ClampF(wa.speed, 0.55f, 1.8f);
            if (!wa.paused && s.whaleJumpT < 1.0f) {
                s.whaleJumpT += dt * actSpd / 0.85f;
                if (s.whaleJumpT >= 1.0f) s.whaleJumpT = 9.0f;
            }
            if (!wa.paused && wa.autoAct && !s.sleeping && !s.whaleForm && s.musicW < 0.35f &&
                (s.prankStage == 0 || s.prankStage == 5) &&
                s.petTimer <= 0.0f && s.feedTimer <= 0.0f && s.whaleJumpT >= 1.0f) {
                s.whaleNextAct -= dt * actSpd;
                if (s.whaleNextAct <= 0.0f) {
                    s.whaleNextAct = 5.5f + (float)(rand() % 35) / 10.0f;
                    s.whaleJumpT = 0.0f;
                    const int r = rand() % 100;      // 转圈跳 / 摇摆舞 / 伸懒腰
                    s.whaleJumpKind = (r < 34) ? 0 : (r < 68 ? 1 : 6);
                }
            }
            // ---- 鲸鱼变身：每 5 分钟自动变成小鲸鱼，把被踢乱的图标逐个摆回原位；用户拖动时立即变回鲸鱼娘
            if (s.musicW > 0.25f && s.whaleForm) EndWhaleSwim(false);   // 音乐响起：先变回鲸鱼娘跳舞
            if (s.whaleForm) {
                TickWhaleSwim(dt);
                if (s.dragging) EndWhaleSwim(false);
            } else if (!wa.paused && wa.roam && !s.sleeping && s.musicW < 0.35f && !mediaCalm &&
                       s.petTimer <= 0.0f && s.feedTimer <= 0.0f && !s.dragging && !s.menuOpen) {
                s.whaleNextSwim -= dt * actSpd;
                // 捣蛋状态机里也照常倒计时：到点就变身打断捣蛋循环，逐个整理图标（奖励复原动画 stage4 时先让路）
                if (s.whaleNextSwim <= 0.0f && s.whaleJumpT >= 1.0f && s.prankStage != 4) {
                    s.whaleNextSwim = kWhaleCleanupInterval;
                    StartWhaleSwim(true);   // 5 分钟一轮：小鲸鱼逐个把被踢乱的图标摆回去
                }
            }
            // ---- 捣蛋状态机：没人陪她玩 → 闹别扭 → 走到图标面前飞踢（每轮 3 个）→ 歇一会儿再继续踢 → 奖励后才摆回原位
            const bool stopPrank = !wa.prank || mediaCalm;
            if (stopPrank) {
                if (s.prankStage == 2 || s.prankStage == 3) {
                    QueuePrankRestore();
                    s.prankStage = 4;
                    s.prankRestoreT = 1.15f;
                    s.whaleJumpT = 0.0f;
                    s.whaleJumpKind = 5;
                } else if (s.prankStage == 1) {
                    s.prankStage = 0; s.prankCount = 0; s.prankTimer = 0.0f;
                }
                s.roamTargetIdx = -1;
                if (s.roamMode == 2 || s.roamMode == 3) { s.roamMode = 0; s.roamWait = 0.0f; }
            }
            // 音乐响起时中断还没跳完的随机表演（复原动作除外），专心跟着音乐跳舞
            if (s.musicW > 0.45f && s.whaleJumpT < 1.0f && s.prankStage != 4) s.whaleJumpT = 9.0f;
            if (!wa.paused) {
                const bool away = s.sleeping || mediaCalm;   // 睡着了 / 在看视频 / 听音乐 / 被全屏盖住：不算“不陪她玩”
                if (away) s.playIdle = 0.0f;                  // 音乐/全屏结束后重新计时，避免刚停就立刻闹脾气
                // 无聊计时按真实时间累计（变身小鲸鱼的 9 秒游动期间除外）；5 分钟整理结束变回鲸鱼娘后重新累计 45 秒
                if (wa.prank && !away && s.prankStage == 0 && !s.whaleForm) s.playIdle += dt;
                if (wa.prank && !away && !s.whaleForm) {
                    if (s.prankStage == 0) {
                        if (s.playIdle >= kPrankIdleSec) {
                            s.prankStage = 1;
                            s.prankCount = 0;
                            s.prankTimer = 3.0f;
                            s.whaleJumpT = 0.0f;
                            s.whaleJumpKind = 2;               // 生气跺脚
                            s.roamMode = 0; s.roamWait = 0.0f; s.roamTargetIdx = -1;
                            ShowBubbleNow(L"好无聊…陪我玩嘛");
                        }
                    } else if (s.prankStage == 1) {
                        s.prankTimer -= dt;
                        if (s.prankTimer <= 0.0f && s.whaleJumpT >= 1.0f) {
                            s.prankStage = 2;                  // 出发去找图标踢
                            s.prankCount = 0;
                            s.roamTargetIdx = -1;
                            s.roamMode = 0;
                            s.roamWait = 0.15f;
                            ShowBubbleNow(L"去踢飞一个图标！");
                        }
                    } else if (s.prankStage == 2 && !wa.roam) {
                        // 关闭了「全屏溜达」：没法走到图标面前，结束这一轮
                        s.prankStage = 0;
                        s.prankCount = 0;
                        s.prankTimer = 0.0f;
                        s.playIdle = 0.0f;
                    } else if (s.prankStage == 3) {
                        // 一轮踢满 3 个（或暂时没图标可踢）：先哼一会儿，然后继续去踢。
                        // 踢乱的图标保持原样，绝不自动摆回去——只有被喂小鱼干 / 摸摸头（奖励）才复原。
                        s.prankTimer -= dt;
                        if (s.prankTimer <= 0.0f && s.whaleJumpT >= 1.0f) {
                            s.prankStage = 2;
                            s.prankCount = 0;
                            s.prankTimer = 0.0f;
                            s.roamTargetIdx = -1;
                            s.roamMode = 0;
                            s.roamWait = 0.15f;
                            ShowBubbleNow(L"还没玩够，继续踢！");
                        }
                    }
                }
                if (s.prankStage == 4) {
                    s.prankRestoreT -= dt;
                    if (s.prankRestoreT <= 0.0f) {
                        s.prankStage = 5;
                        s.prankTimer = 2.2f;
                        s.prankCount = 0;
                        ShowBubbleNow(L"摆好啦～嘿嘿");
                    }
                } else if (s.prankStage == 5) {
                    s.prankTimer -= dt;
                    if (s.prankTimer <= 0.0f) { s.prankStage = 0; s.playIdle = 0.0f; }
                }
            }
            const float angryTarget = (s.prankStage >= 1 && s.prankStage <= 3 && !s.sleeping) ? 1.0f : 0.0f;
            s.prankAngryW += (angryTarget - s.prankAngryW) * (1.0f - std::exp(-dt * 7.0f));
            TickWhaleRoam(dt);
            if ((s.wt > 0.35f || (s.skin == 1 && s.musicW > 0.35f)) && !s.sleeping) {
                s.noteSpawn -= dt;
                if (s.noteSpawn <= 0.0f) {
                    s.noteSpawn = (s.skin == 1 && s.musicW > 0.35f) ? 0.28f : 0.42f;
                    PushChar(L'♪', 170.0f + (float)(rand() % (s.musicW > 0.35f ? 150 : 76) - (s.musicW > 0.35f ? 75 : 38)),
                             70.0f + (float)(rand() % 24), -19.0f, 15.0f, 1.15f, 128, 196, 255);
                }
            }
        }
    }

    // 眨眼（动画暂停 / 关闭「眨眼」开关时保持睁眼）
    if (s.anim.paused || !s.anim.blink) {
        s.blinkT = 0.0f;
    } else if (s.blinkT > 0.0f) {
        s.blinkT -= dt;
    } else {
        s.blinkTimer -= dt;
        if (s.blinkTimer <= 0.0f) {
            s.blinkT = 0.13f;
            s.blinkTimer = 2.0f + (float)(rand() % 250) / 100.0f;
        }
    }

    // 心情
    s.moodTimer += dt;
    if (s.moodTimer >= 4.0f) {
        s.moodTimer = 0.0f;
        if (s.sleeping) s.mood = min(100.0f, s.mood + 2.0f);
        else if (s.mood > 20.0f) s.mood -= 1.0f;
    }

    // 代码滚动
    s.codeScroll += (s.codeScrollTarget - s.codeScroll) * min(1.0f, dt * 10.0f);

    // 爱心
    if (s.petTimer > 0.0f) {
        s.heartSpawn -= dt;
        if (s.heartSpawn <= 0.0f) {
            s.heartSpawn = 0.16f;
            HeartFx h;
            h.x = PetCenterX() + (float)(rand() % 84 - 42);
            h.y = (s.skin == 1 ? 26.0f : 58.0f) + (float)(rand() % 20);
            h.vy = -(22.0f + (float)(rand() % 16));
            h.maxLife = h.life = 1.0f + (float)(rand() % 40) / 100.0f;
            h.size = 5.8f + (float)(rand() % 4);
            h.seed = (float)(rand() % 100) / 10.0f;
            s.hearts.push_back(h);
        }
    }
    for (auto& h : s.hearts) { h.life -= dt; h.y += h.vy * dt; }
    s.hearts.erase(std::remove_if(s.hearts.begin(), s.hearts.end(),
                                  [](const HeartFx& h) { return h.life <= 0.0f; }), s.hearts.end());

    for (auto& sp : s.sparks) {
        sp.life -= dt;
        sp.x += sp.vx * dt;
        sp.y += sp.vy * dt;
        sp.vy += 75.0f * dt;   // 轻微重力，火花落下更像敲击飞溅
    }
    s.sparks.erase(std::remove_if(s.sparks.begin(), s.sparks.end(),
                                  [](const SparkFx& sp) { return sp.life <= 0.0f; }), s.sparks.end());

    // 睡觉 Zzz
    if (s.sleeping) {
        s.zzzSpawn -= dt;
        if (s.zzzSpawn <= 0.0f) {
            s.zzzSpawn = 0.9f;
            PushChar(L'Z', PetCenterX() + 30.0f + (float)(rand() % 12), PetHeadY() - 16.0f, -14.0f, 15.0f, 1.6f, 96, 120, 170);
        }
    }
    // 喂食音符
    if (s.feedTimer > 0.0f) {
        s.noteSpawn -= dt;
        if (s.noteSpawn <= 0.0f) {
            s.noteSpawn = 0.32f;
            PushChar(L'♪', PetCenterX() + 26.0f + (float)(rand() % 26), s.skin == 1 ? 104.0f : 112.0f, -20.0f, 15.0f, 1.2f, 220, 110, 160);
        }
    }
    for (auto& c : s.chars) { c.life -= dt; c.y += c.vy * dt; }
    s.chars.erase(std::remove_if(s.chars.begin(), s.chars.end(),
                                 [](const CharFx& c) { return c.life <= 0.0f; }), s.chars.end());

    // 模式 / 气泡
    int mode = 0;
    if (s.sleeping) mode = 4;
    else if (s.petTimer > 0.0f) mode = 5;
    else if (s.feedTimer > 0.0f) mode = 6;
    else if (s.skin == 1 && s.prankStage == 4) mode = 10;
    else if (s.skin == 1 && s.prankStage == 3) mode = 9;
    else if (s.skin == 1 && s.prankStage == 2) mode = 8;
    else if (s.skin == 1 && s.prankStage == 1) mode = 7;
    else if (s.skin == 1 && s.prankStage == 5) mode = 11;
    else if (s.skin == 1 && s.musicW > 0.55f) mode = 12;
    else if (s.wt > 0.5f) mode = 1;
    else if (s.wm > 0.5f) mode = 2;
    else if (s.wv > 0.5f) mode = 3;
    if (mode != s.mode) {
        s.mode = mode;
        s.bubbleT = 0.0f;
        switch (mode) {
        case 1: s.bubbleText = L"打字飞快～"; break;
        case 2: s.bubbleText = L"鼠标同步中～"; break;
        case 3: s.bubbleText = L"一起看电视～"; break;
        case 4: s.bubbleText = L"做个好梦…"; break;
        case 5: s.bubbleText = L"好舒服～"; break;
        case 6: s.bubbleText = L"小鱼干真香！"; break;
        case 7: s.bubbleText = L"好无聊…陪我玩嘛"; break;
        case 8: s.bubbleText = L"嘿咻～捣蛋啦！"; break;
        case 9: s.bubbleText = L"拿小鱼干来哄我！"; break;
        case 10: s.bubbleText = L"好耶！摆回去～"; break;
        case 11: s.bubbleText = L"摆好啦～嘿嘿"; break;
        case 12: s.bubbleText = L"跟着音乐跳舞～"; break;
        default: s.bubbleText = L"陪你待着～"; break;
        }
    }
    s.bubbleT += dt;
    const bool persist = (mode >= 1 && mode <= 3) || mode == 12;
    const float bTarget = (persist || s.bubbleT < 2.4f) ? 1.0f : 0.0f;
    s.bubbleA += (bTarget - s.bubbleA) * (1.0f - std::exp(-dt * 6.0f));
}

// ---------------------------------------------------------------- 桌面层 z 序守护
// Win10 桌面刷新会把桌面壳（Progman / WorkerW）临时抬到最前：
// 置顶宠物会被短暂盖住；非置顶宠物则可能被压到桌面壳 / 壁纸下面，看起来“隐藏了一下”。
static bool PetIsShellClass(const wchar_t* cls) {
    return !wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"SHELLDLL_DefView");
}

static bool PetIsOwnDesktopWindow(HWND w) {
    if (!w || w == s.hwnd) return true;
    DWORD pid = 0;
    GetWindowThreadProcessId(w, &pid);
    if (pid != GetCurrentProcessId()) return false;
    wchar_t cls[64] = {};
    if (!GetClassNameW(w, cls, 63)) return false;
    return !wcscmp(cls, L"DesktopPetCat") || !wcscmp(cls, L"DynamicWallpaperWnd") ||
           !wcscmp(cls, L"WmDesktopWidget") || !wcscmp(cls, L"WmDesktopNav") ||
           !wcscmp(cls, L"WmNoteEditHost") || !wcscmp(cls, L"WallMotionChrome");
}

// 桌面层基准：取 z 序最高的可见“壁纸窗口 / 桌面壳”，不能无条件用壁纸窗口——
// 桌面刷新期间桌面壳可能暂时压到壁纸上方，这时应把基准当成壳，宠物才会被放回壳和壁纸之上。
static HWND PetDesktopBase() {
    const int scrW = GetSystemMetrics(SM_CXSCREEN), scrH = GetSystemMetrics(SM_CYSCREEN);
    for (HWND w = GetTopWindow(nullptr); w; w = GetWindow(w, GW_HWNDNEXT)) {
        if (!IsWindowVisible(w)) continue;
        wchar_t cls[64] = {};
        if (!GetClassNameW(w, cls, 63)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(w, &pid);
        if (!wcscmp(cls, L"DynamicWallpaperWnd")) {
            if (pid == GetCurrentProcessId() && !GetParent(w)) return w;
            continue;
        }
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) {
            if (pid == GetCurrentProcessId()) continue;
            const bool hasDef = FindWindowExW(w, nullptr, L"SHELLDLL_DefView", nullptr) != nullptr;
            RECT r = {};
            if (!GetWindowRect(w, &r)) continue;
            const bool full = (r.right - r.left) >= scrW && (r.bottom - r.top) >= scrH * 9 / 10;
            if (hasDef || full) return w;
        }
    }
    return nullptr;
}

static void SyncPetDesktopLayer() {
    if (!s.hwnd || !IsWindow(s.hwnd) || !IsWindowVisible(s.hwnd)) return;
    LONG_PTR ex = GetWindowLongPtrW(s.hwnd, GWL_EXSTYLE);
    if (s.topmost) {
        if (!(ex & WS_EX_TOPMOST)) {
            SetWindowPos(s.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            return;
        }
        // 置顶状态一般不会被普通窗口盖住；只有桌面壳 / 壁纸被系统顶到 pet 上面时才重新置顶。
        for (HWND w = GetWindow(s.hwnd, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
            if (!IsWindowVisible(w)) continue;
            wchar_t cls[64] = {};
            if (!GetClassNameW(w, cls, 63)) break;
            if (!wcscmp(cls, L"DynamicWallpaperWnd") || PetIsShellClass(cls))
                SetWindowPos(s.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                             SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
            break;
        }
        return;
    }
    // 非置顶：保持「桌面壳 / 壁纸之上、普通应用之下」，并且要压在桌面小组件 / 网址导航之上。
    HWND base = PetDesktopBase();
    if (!base) return;
    HWND ceiling = nullptr;
    bool sawPet = false;
    bool widgetAbovePet = false;
    for (HWND w = GetWindow(base, GW_HWNDPREV); w; w = GetWindow(w, GW_HWNDPREV)) {
        if (!IsWindowVisible(w)) continue;
        if (w == s.hwnd) { sawPet = true; continue; }
        if (PetIsOwnDesktopWindow(w)) {
            if (sawPet) {
                wchar_t cls[64] = {};
                if (GetClassNameW(w, cls, 63) &&
                    (!wcscmp(cls, L"WmDesktopWidget") || !wcscmp(cls, L"WmDesktopNav") ||
                     !wcscmp(cls, L"WmNoteEditHost")))
                    widgetAbovePet = true;      // 小组件 / 导航压到宠物上面了：重新提到它们上方
            }
            continue;
        }
        ceiling = w;
        break;
    }
    if (sawPet && !widgetAbovePet) return;
    SetWindowPos(s.hwnd, ceiling ? ceiling : HWND_TOP, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

static void TickAndRender() {
    SyncPetDesktopLayer();
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    float dt = 1.0f / 30.0f;
    if (s.prevQ.QuadPart != 0 && s.qpf.QuadPart != 0)
        dt = (float)((double)(now.QuadPart - s.prevQ.QuadPart) / (double)s.qpf.QuadPart);
    s.prevQ = now;
    if (dt < 0.0f) dt = 0.0f;
    if (dt > 0.12f) dt = 0.12f;
    Tick(dt);
    Render();
}

// ---------------------------------------------------------------- 位置 / 配置
static std::wstring DataDir() {
    wchar_t buf[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    std::wstring d = std::wstring(buf) + L"\\DesktopPet";
    CreateDirectoryW(d.c_str(), nullptr);
    return d;
}

// ---------------------------------------------------------------- 办公桌 Logo
// 用户选的图片复制到 %LOCALAPPDATA%\DesktopPet\desk_logo.<ext>，固定文件名，
// 避免把中文路径写进 ini 再处理编码；启动时自动加载，右键菜单可替换 / 清除。
static std::wstring LogoBasePath() {
    wchar_t buf[MAX_PATH] = {};
    GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH);
    return std::wstring(buf) + L"\\DesktopPet\\desk_logo";
}
static const wchar_t* kLogoExts[] = { L".png", L".jpg", L".jpeg", L".bmp", L".gif" };

static void ClearDeskLogoFiles() {
    for (const wchar_t* e : kLogoExts)
        DeleteFileW((LogoBasePath() + e).c_str());
}
static void LoadDeskLogo() {
    delete g_deskLogo;
    g_deskLogo = nullptr;
    for (const wchar_t* e : kLogoExts) {
        std::wstring p = LogoBasePath() + e;
        if (GetFileAttributesW(p.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        Bitmap* b = new Bitmap(p.c_str());
        if (b && b->GetLastStatus() == Ok) { g_deskLogo = b; return; }
        delete b;
    }
}
static void ChooseDeskLogo() {
    DataDir();
    wchar_t file[MAX_PATH] = {};
    OPENFILENAMEW of = {};
    of.lStructSize = sizeof(of);
    of.hwndOwner = s.hwnd;
    of.lpstrFilter = L"图片 (*.png;*.jpg;*.jpeg;*.bmp;*.gif)\0*.png;*.jpg;*.jpeg;*.bmp;*.gif\0所有文件 (*.*)\0*.*\0\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    of.lpstrTitle = L"选择办公桌 Logo";
    if (!GetOpenFileNameW(&of)) return;
    std::wstring src(file);
    const size_t dot = src.find_last_of(L'.');
    const std::wstring ext = (dot == std::wstring::npos || dot + 1 >= src.size())
                                 ? std::wstring(L".png") : src.substr(dot);
    ClearDeskLogoFiles();
    const std::wstring dst = LogoBasePath() + ext;
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        MessageBoxW(s.hwnd, L"Logo 复制失败，请换一张图片试试。", L"设置桌牌 Logo", MB_OK | MB_ICONWARNING);
        return;
    }
    LoadDeskLogo();
    if (!g_deskLogo)
        MessageBoxW(s.hwnd, L"这张图片无法识别，请选择 PNG / JPG / BMP / GIF。", L"设置桌牌 Logo", MB_OK | MB_ICONWARNING);
}

// ---------------------------------------------------------------- pet.ini 读写小工具
// 所有配置都放在 %LOCALAPPDATA%\DesktopPet\pet.ini：主程序写「形象 / 启用 / 动画参数」，
// 宠物进程写「位置 / 大小 / 置顶 / 心情」。统一按「键」合并写回 + 临时文件替换，彼此不覆盖。
static void WriteIniPairs(const std::vector<std::pair<std::string, std::string>>& kvs) {
    const std::wstring p = DataDir() + L"\\pet.ini";
    const std::wstring tmp = p + L".tmp";
    std::vector<std::string> lines;
    std::vector<bool> done(kvs.size(), false);
    if (FILE* f = _wfopen(p.c_str(), L"rb")) {
        char line[512];
        while (fgets(line, sizeof(line), f)) {
            bool hit = false;
            for (size_t i = 0; i < kvs.size(); ++i) {
                const std::string prefix = kvs[i].first + "=";
                if (strncmp(line, prefix.c_str(), prefix.size()) == 0) {
                    lines.push_back(kvs[i].first + "=" + kvs[i].second + "\n");
                    done[i] = true;
                    hit = true;
                    break;
                }
            }
            if (!hit) lines.push_back(line);
        }
        fclose(f);
    }
    for (size_t i = 0; i < kvs.size(); ++i)
        if (!done[i]) lines.push_back(kvs[i].first + "=" + kvs[i].second + "\n");
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return;
    for (const auto& l : lines) fwrite(l.data(), 1, l.size(), f);
    fclose(f);
    for (int attempt = 0; attempt < 12; ++attempt) {
        if (MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) break;
        Sleep(4);
    }
}

// 主程序启动时是否自动带出宠物（pet.ini 的 enabled= 行；默认开启）
static bool ReadEnabled() {
    std::wstring p = DataDir() + L"\\pet.ini";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return true;
    bool en = true;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        if (sscanf(line, "enabled=%d", &v) == 1) en = v != 0;
    }
    fclose(f);
    return en;
}

static void WriteEnabled(bool on) {
    WriteIniPairs({ { "enabled", on ? "1" : "0" } });
}

// 宠物形象（pet.ini 的 skin= 行；0 小橘猫，1 鲸鱼娘）
static int g_skinCache = -1;
static DWORD g_skinCacheTick = 0;
static int ReadSkin() {
    std::wstring p = DataDir() + L"\\pet.ini";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return 0;
    int skin = 0, v = 0;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "skin=%d", &v) == 1) skin = (v == 1) ? 1 : 0;
    }
    fclose(f);
    return skin;
}

static void WriteSkin(int skin) {
    skin = (skin == 1) ? 1 : 0;
    g_skinCache = skin;
    g_skinCacheTick = GetTickCount();
    WriteIniPairs({ { "skin", skin == 1 ? "1" : "0" } });
}

// ---- 鲸鱼娘动画参数（pet.ini 的 anim_* 键，主程序面板与宠物右键菜单共用）
static float ClampAnimSpeed(float v) { return ClampF(v, 0.3f, 2.5f); }
static float ClampAnimAmp(float v) { return ClampF(v, 0.3f, 2.0f); }

static WhaleAnimCfg ReadAnim() {
    WhaleAnimCfg a;
    std::wstring p = DataDir() + L"\\pet.ini";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return a;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        float fl = 0.0f;
        if (sscanf(line, "anim_speed=%f", &fl) == 1) a.speed = ClampAnimSpeed(fl);
        else if (sscanf(line, "anim_amp=%f", &fl) == 1) a.amp = ClampAnimAmp(fl);
        else if (sscanf(line, "anim_paused=%d", &v) == 1) a.paused = v != 0;
        else if (sscanf(line, "anim_autoact=%d", &v) == 1) a.autoAct = v != 0;
        else if (sscanf(line, "anim_hair=%d", &v) == 1) a.hair = v != 0;
        else if (sscanf(line, "anim_tail=%d", &v) == 1) a.tail = v != 0;
        else if (sscanf(line, "anim_blink=%d", &v) == 1) a.blink = v != 0;
        else if (sscanf(line, "anim_fin=%d", &v) == 1) a.fin = v != 0;
        else if (sscanf(line, "anim_steam=%d", &v) == 1) a.steam = v != 0;
        else if (sscanf(line, "anim_prank=%d", &v) == 1) a.prank = v != 0;
        else if (sscanf(line, "anim_roam=%d", &v) == 1) a.roam = v != 0;
    }
    fclose(f);
    return a;
}

static void WriteAnim(const WhaleAnimCfg& raw) {
    WhaleAnimCfg a = raw;
    a.speed = ClampAnimSpeed(a.speed);
    a.amp = ClampAnimAmp(a.amp);
    char bs[32], ba[32];
    snprintf(bs, sizeof(bs), "%.2f", a.speed);
    snprintf(ba, sizeof(ba), "%.2f", a.amp);
    WriteIniPairs({
        { "anim_speed", bs }, { "anim_amp", ba },
        { "anim_paused", a.paused ? "1" : "0" }, { "anim_autoact", a.autoAct ? "1" : "0" },
        { "anim_hair", a.hair ? "1" : "0" }, { "anim_tail", a.tail ? "1" : "0" },
        { "anim_blink", a.blink ? "1" : "0" }, { "anim_fin", a.fin ? "1" : "0" },
        { "anim_steam", a.steam ? "1" : "0" },
        { "anim_prank", a.prank ? "1" : "0" },
        { "anim_roam", a.roam ? "1" : "0" },
    });
}

static WhaleAnimCfg g_animCache;
static DWORD g_animCacheTick = 0;
static bool g_animCacheValid = false;

// 应用尺寸档位（只更新全局缩放/输出尺寸，窗口和绘制缓冲区由调用方同步）
static void ApplyPetSize(int idx) {
    if (idx < PET_SIZE_SMALL || idx > PET_SIZE_LARGE) idx = PET_SIZE_MEDIUM;
    g_sizeIdx = idx;
    g_petScale = kSizeScales[idx];
    g_outW = (int)(kW * g_petScale + 0.5f);
    g_outH = (int)(kH * g_petScale + 0.5f);
    if (g_fTinySizes[0]) g_fTiny = g_fTinySizes[idx];   // 气泡字号随档位变化
}

static void SaveIni() {
    if (!s.hwnd) return;
    char bx[24], by[24], bw[24], bs[24], bt[24], bsy[24], bm[32];
    snprintf(bx, sizeof(bx), "%d", s.winX);
    snprintf(by, sizeof(by), "%d", s.winY);
    snprintf(bw, sizeof(bw), "%d", g_outW);
    snprintf(bs, sizeof(bs), "%d", g_sizeIdx);
    snprintf(bt, sizeof(bt), "%d", s.topmost ? 1 : 0);
    snprintf(bsy, sizeof(bsy), "%d", s.syncOn ? 1 : 0);
    snprintf(bm, sizeof(bm), "%.1f", s.mood);
    // 只更新宠物进程自己的字段，主程序写的 enabled / skin / anim_* 原样保留
    WriteIniPairs({ { "x", bx }, { "y", by }, { "w", bw }, { "size", bs },
                    { "topmost", bt }, { "sync", bsy }, { "mood", bm } });
    g_skinCache = s.skin;
    g_skinCacheTick = GetTickCount();
}


static void LoadIni() {
    std::wstring p = DataDir() + L"\\pet.ini";
    FILE* f = _wfopen(p.c_str(), L"rb");
    if (!f) return;
    char line[256];
    bool hx = false, hy = false;
    int savedW = 0, savedSize = -1;
    while (fgets(line, sizeof(line), f)) {
        int v = 0;
        float m = 0.0f;
        if (sscanf(line, "x=%d", &v) == 1) { s.winX = v; hx = true; }
        else if (sscanf(line, "y=%d", &v) == 1) { s.winY = v; hy = true; }
        else if (sscanf(line, "w=%d", &v) == 1) savedW = v;
        else if (sscanf(line, "size=%d", &v) == 1) savedSize = v;
        else if (sscanf(line, "topmost=%d", &v) == 1) s.topmost = v != 0;
        else if (sscanf(line, "sync=%d", &v) == 1) s.syncOn = v != 0;
        else if (sscanf(line, "mood=%f", &m) == 1) s.mood = ClampF(m, 0.0f, 100.0f);
        else if (sscanf(line, "skin=%d", &v) == 1) s.skin = (v == 1) ? 1 : 0;
    }
    fclose(f);
    // 老配置没有 size 字段，按原样保持「中」；新版才需要应用用户选过的档位
    ApplyPetSize(savedSize);
    // 老配置存的是缩小前的位置（窗口更小但位置不变会跑到屏幕中间）：按右下角锚点平移回来
    if (hx && hy && savedW == 0) {
        s.winX += kW - g_outW;
        s.winY += kH - g_outH;
    }
    s.hasSavedPos = hx && hy;
    s.anim = ReadAnim();     // 鲸鱼娘的动画参数（速度/幅度/暂停/分部件开关）
}

static void MoveWindowTo(int x, int y, bool clamp);   // 定义在本函数之后，先声明

// 右键菜单切换尺寸：改窗口大小并保持中心位置不变，下一帧渲染会自动重建输出缓冲区
static void SetPetSize(int idx) {
    if (idx < PET_SIZE_SMALL || idx > PET_SIZE_LARGE || idx == g_sizeIdx) return;
    const int oldW = g_outW, oldH = g_outH;
    ApplyPetSize(idx);
    if (s.hwnd) {
        MoveWindowTo(s.winX + (oldW - g_outW) / 2, s.winY + (oldH - g_outH) / 2, true);
        // 分层窗口改 psize 时 Windows 会挪动窗口，下一帧按 s.winX/s.winY 强制校正
        g_petSizeWindowSync = true;
    }
    SaveIni();
}

static void MoveWindowTo(int x, int y, bool clamp) {
    if (clamp) {
        const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        x = max(vx - g_outW + 24, min(x, vx + vw - 24));
        y = max(vy - g_outH + 24, min(y, vy + vh - 24));
    }
    s.winX = x;
    s.winY = y;
    SetWindowPos(s.hwnd, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

// 命中区域：只有猫 / 桌子 / 显示器等实体区域接收点击，其余透明区穿透到桌面
static bool HitScene(float x, float y) {
    if (s.skin == 1) {
        // 鲸鱼娘立绘区域
        return x >= 52.0f && x <= 288.0f && y >= 12.0f && y <= 302.0f;
    }
    // 小橘猫整幅下移了 kCatDrop；只有猫 / 尾巴 / 键盘 / 鼠标垫接收点击
    const float sy = y - kCatDrop;
    if (sy >= 28.0f && sy <= 138.0f && x >= 56.0f && x <= 168.0f) return true;     // 头 + 耳朵
    if (x >= 58.0f && x <= 168.0f && sy >= 100.0f && sy <= 222.0f) return true;    // 身体 + 后腿 + 前爪
    if (x >= 42.0f && x <= 166.0f && sy >= 210.0f && sy <= 234.0f) return true;    // 键盘
    if (x >= 164.0f && x <= 232.0f && sy >= 208.0f && sy <= 238.0f) return true;   // 鼠标垫 + 鼠标
    if (x >= 12.0f && x <= 72.0f && sy >= 146.0f && sy <= 214.0f) return true;     // 尾巴
    return false;
}

// ---------------------------------------------------------------- 托盘 / 菜单
// 桌宠不再单独占用托盘图标：它在主程序托盘菜单「桌面宠物」里统一管理，右键桌宠本身也能打开宠物菜单。
static void HandleCommand(int cmd) {
    switch (cmd) {
    case CMD_FEED:
        WakeUp();
        s.feedTimer = 2.6f;
        s.noteSpawn = 0.0f;
        s.mood = min(100.0f, s.mood + 18.0f);
        if (s.skin == 1) { s.whaleJumpT = 0.0f; s.whaleJumpKind = 1; }
        WhaleOnPlayed(true);       // 奖励她：重置无聊计时；若她在捣蛋，就立刻去把图标摆回原位
        break;
    case CMD_PET:
        WakeUp();
        s.petTimer = 2.0f;
        s.heartSpawn = 0.0f;
        s.mood = min(100.0f, s.mood + 6.0f);
        if (s.skin == 1) { s.whaleJumpT = 0.0f; s.whaleJumpKind = 0; }
        WhaleOnPlayed(false);      // 陪她玩：同样会把她哄好、把图标摆回去
        break;
    case CMD_SLEEP:
        if (s.sleeping) {
            s.sleeping = false;
            s.manualSleep = false;
            s.autoSleep = false;
        } else {
            s.manualSleep = true;
            s.sleeping = true;
        }
        break;
    case CMD_SYNC:
        s.syncOn = !s.syncOn;
        SaveIni();
        break;
    case CMD_TOPMOST:
        s.topmost = !s.topmost;
        SetWindowPos(s.hwnd, s.topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        SaveIni();
        break;
    case CMD_SET_LOGO:
        ChooseDeskLogo();
        break;
    case CMD_CLEAR_LOGO:
        delete g_deskLogo;
        g_deskLogo = nullptr;
        ClearDeskLogoFiles();
        break;
    case CMD_SIZE_SMALL:
    case CMD_SIZE_MEDIUM:
    case CMD_SIZE_LARGE:
        SetPetSize(cmd - CMD_SIZE_SMALL);
        break;
    case CMD_SKIN_CAT:
        if (s.prankStage == 2 || s.prankStage == 3) QueuePrankRestore();   // 换成小橘猫也要先把图标摆回去
        s.prankStage = 0; s.prankCount = 0; s.prankTimer = 0.0f; s.playIdle = 0.0f;
        s.skin = 0;
        SaveIni();
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        break;
    case CMD_SKIN_WHALE:
        s.prankStage = 0; s.prankCount = 0; s.prankTimer = 0.0f; s.playIdle = 0.0f;
        s.skin = 1;
        s.whaleForm = false; s.whaleNextSwim = kWhaleCleanupInterval; s.whaleJumpT = 0.0f;      // 切换过来先转圈跳一下打招呼
        s.whaleJumpKind = 0;
        s.whaleNextAct = 4.0f;
        SaveIni();
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        break;
    // ---- 动画调节（鲸鱼娘的矢量动画；与主程序面板共用 pet.ini，实时生效）
    case CMD_ANIM_PAUSE:  s.anim.paused = !s.anim.paused; WriteAnim(s.anim); break;
    case CMD_ANIM_AUTOACT: s.anim.autoAct = !s.anim.autoAct; WriteAnim(s.anim); break;
    case CMD_ANIM_SPD0: s.anim.speed = 0.6f; WriteAnim(s.anim); break;
    case CMD_ANIM_SPD1: s.anim.speed = 1.0f; WriteAnim(s.anim); break;
    case CMD_ANIM_SPD2: s.anim.speed = 1.6f; WriteAnim(s.anim); break;
    case CMD_ANIM_SPD3: s.anim.speed = 2.2f; WriteAnim(s.anim); break;
    case CMD_ANIM_AMP0: s.anim.amp = 0.6f; WriteAnim(s.anim); break;
    case CMD_ANIM_AMP1: s.anim.amp = 1.0f; WriteAnim(s.anim); break;
    case CMD_ANIM_AMP2: s.anim.amp = 1.5f; WriteAnim(s.anim); break;
    case CMD_ANIM_HAIR:  s.anim.hair  = !s.anim.hair;  WriteAnim(s.anim); break;
    case CMD_ANIM_TAIL:  s.anim.tail  = !s.anim.tail;  WriteAnim(s.anim); break;
    case CMD_ANIM_BLINK: s.anim.blink = !s.anim.blink; WriteAnim(s.anim); break;
    case CMD_ANIM_FIN:   s.anim.fin   = !s.anim.fin;   WriteAnim(s.anim); break;
    case CMD_ANIM_STEAM: s.anim.steam = !s.anim.steam; WriteAnim(s.anim); break;
    case CMD_ANIM_PRANK: s.anim.prank = !s.anim.prank; WriteAnim(s.anim); break;
    case CMD_ANIM_ROAM:  s.anim.roam  = !s.anim.roam;  WriteAnim(s.anim); break;
    case CMD_WHALE_SWIM: StartWhaleSwim(); break;
    case CMD_ABOUT:
        MessageBoxW(s.hwnd,
            L"桌面宠物\n\n"
            L"小橘猫（默认）：坐在键盘和鼠标前陪你，和你同步做事：\n"
            L"· 你敲键盘，它也噼里啪啦敲键盘\n"
            L"· 你移动鼠标，它的爪子也跟着推鼠标\n"
            L"· 你看视频 / 全屏播放时，它也会守在键盘前陪你看电视\n\n"
            L"鲸鱼娘：纯代码矢量绘制（不依赖图片素材），\n"
            L"平时会在整个桌面上自由溜达、眨眼、摆尾、扇动鱼鳍，还会捂嘴笑、转圈跳、摇摆舞和伸懒腰；\n会时不时变身成小鲸鱼在桌面上游一圈再变回来（右键菜单「变身鲸鱼游一圈」可立即触发）。\n"
            L"播放音乐时，她会跟着节拍跳舞；播放音乐或全屏看视频时，她不会捣蛋踢图标。\n"
            L"不陪她玩（约 45 秒没摸摸头 / 喂食）她会闹别扭，然后跑到某个图标面前：\n"
            L"只有她溜达到哪个图标跟前，才把那个图标踢飞（一次只踢那一个，不会弄乱全部图标）；\n"
            L"喂小鱼干或摸摸头哄哄她，她就会开心地把踢飞的图标全部摆回原来的位置。\n"
            L"「动画」子菜单可暂停 / 调速 / 调幅度 / 开关全屏溜达、各部件动画和捣蛋，\n"
            L"主程序「桌面宠物」面板里也有同样的调节项。\n\n"
            L"右键菜单可以上传自己的 Logo，显示在办公桌前的整块挡板上；\n"
            L"「大小」子菜单可切换 小 / 中 / 大，选择会自动记住。\n\n"
            L"左键点它：摸摸头  ·  按住拖动：换个位置  ·  右键：菜单",
            L"关于桌面宠物", MB_OK | MB_ICONINFORMATION);
        break;
    case CMD_EXIT:
        WriteEnabled(false);     // 用户关闭宠物：下次启动主程序不再自动打开，需从托盘手动启动
        g_exitRequested.store(true);   // 同步关闭主程序功能菜单里的「桌面宠物」开关
        DestroyWindow(s.hwnd);
        break;
    }
}

static void ShowMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, CMD_FEED, Tr(L"喂小鱼干", L"Feed a Fish Snack"));
    AppendMenuW(m, MF_STRING, CMD_PET, Tr(L"摸摸头", L"Pet Head"));
    AppendMenuW(m, MF_STRING, CMD_SLEEP, s.sleeping ? Tr(L"叫醒它", L"Wake Up") : Tr(L"让它睡一会儿", L"Take a Nap"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | (s.syncOn ? MF_CHECKED : MF_UNCHECKED), CMD_SYNC,
                Tr(L"同步我的操作（打字 / 鼠标 / 看视频）", L"Sync My Activity (typing / mouse / video)"));
    AppendMenuW(m, MF_STRING | (s.topmost ? MF_CHECKED : MF_UNCHECKED), CMD_TOPMOST, Tr(L"窗口置顶", L"Always on Top"));
    {
        HMENU sizeMenu = CreatePopupMenu();
        static const wchar_t* kSizeNamesEn[3] = { L"Small", L"Medium", L"Large" };
        for (int i = 0; i < 3; ++i) {
            AppendMenuW(sizeMenu,
                        MF_STRING | MFT_RADIOCHECK | (i == g_sizeIdx ? MF_CHECKED : MF_UNCHECKED),
                        CMD_SIZE_SMALL + i, Tr(kSizeNames[i], kSizeNamesEn[i]));
        }
        std::wstring label = UiIsEN() ? (std::wstring(L"Size (current: ") + kSizeNamesEn[g_sizeIdx] + L")")
                                      : (std::wstring(L"大小（当前：") + kSizeNames[g_sizeIdx] + L"）");
        AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)sizeMenu, label.c_str());
    }
    // 「形象（当前：…）」切换子菜单已按用户要求取消：桌面宠物右键菜单不再提供形象切换
    {
        // 鲸鱼娘动画调节（速度 / 幅度 / 暂停 / 自动表演 / 分部件开关）
        HMENU animMenu = CreatePopupMenu();
        AppendMenuW(animMenu, MF_STRING | (s.anim.paused ? MF_CHECKED : MF_UNCHECKED),
                    CMD_ANIM_PAUSE, Tr(L"暂停动画", L"Pause Animation"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.autoAct ? MF_CHECKED : MF_UNCHECKED),
                    CMD_ANIM_AUTOACT, Tr(L"待机自动表演（转圈 / 跳舞）", L"Idle Auto-Show (spin / dance)"));
        AppendMenuW(animMenu, MF_SEPARATOR, 0, nullptr);
        {
            HMENU spd = CreatePopupMenu();
            static const wchar_t* kSpdName[4] = { L"0.6×（慢）", L"1.0×（标准）", L"1.6×（快）", L"2.2×（很快）" };
            static const wchar_t* kSpdNameEn[4] = { L"0.6× (Slow)", L"1.0× (Normal)", L"1.6× (Fast)", L"2.2× (Very Fast)" };
            static const float kSpdVals[4] = { 0.6f, 1.0f, 1.6f, 2.2f };
            int curSpd = 1;
            for (int i = 0; i < 4; ++i) if (std::fabs(s.anim.speed - kSpdVals[i]) < 0.31f) curSpd = i;
            for (int i = 0; i < 4; ++i)
                AppendMenuW(spd, MF_STRING | MFT_RADIOCHECK | (i == curSpd ? MF_CHECKED : MF_UNCHECKED),
                            CMD_ANIM_SPD0 + i, Tr(kSpdName[i], kSpdNameEn[i]));
            wchar_t sb[64];
            if (UiIsEN()) swprintf(sb, 64, L"Speed (current %.1f×)", s.anim.speed);
            else          swprintf(sb, 64, L"速度（当前 %.1f×）", s.anim.speed);
            AppendMenuW(animMenu, MF_POPUP | MF_STRING, (UINT_PTR)spd, sb);
        }
        {
            HMENU ampM = CreatePopupMenu();
            static const wchar_t* kAmpName[3] = { L"0.6（小）", L"1.0（标准）", L"1.5（大）" };
            static const wchar_t* kAmpNameEn[3] = { L"0.6 (Small)", L"1.0 (Normal)", L"1.5 (Large)" };
            static const float kAmpVals[3] = { 0.6f, 1.0f, 1.5f };
            int curAmp = 1;
            for (int i = 0; i < 3; ++i) if (std::fabs(s.anim.amp - kAmpVals[i]) < 0.24f) curAmp = i;
            for (int i = 0; i < 3; ++i)
                AppendMenuW(ampM, MF_STRING | MFT_RADIOCHECK | (i == curAmp ? MF_CHECKED : MF_UNCHECKED),
                            CMD_ANIM_AMP0 + i, Tr(kAmpName[i], kAmpNameEn[i]));
            wchar_t ab[64];
            if (UiIsEN()) swprintf(ab, 64, L"Amplitude (current %.1f)", s.anim.amp);
            else          swprintf(ab, 64, L"幅度（当前 %.1f）", s.anim.amp);
            AppendMenuW(animMenu, MF_POPUP | MF_STRING, (UINT_PTR)ampM, ab);
        }
        AppendMenuW(animMenu, MF_SEPARATOR, 0, nullptr);
        AppendMenuW(animMenu, MF_STRING | (s.anim.hair ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_HAIR, Tr(L"头发飘动", L"Hair Sway"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.tail ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_TAIL, Tr(L"尾巴摆动", L"Tail Wag"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.blink ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_BLINK, Tr(L"自动眨眼", L"Auto Blink"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.fin ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_FIN, Tr(L"鱼鳍扇动", L"Fin Flap"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.steam ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_STEAM, Tr(L"海洋气泡", L"Sea Bubbles"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.roam ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_ROAM,
                    Tr(L"全屏溜达", L"Roam Full Screen"));
        AppendMenuW(animMenu, MF_STRING | (s.anim.prank ? MF_CHECKED : MF_UNCHECKED), CMD_ANIM_PRANK,
                    Tr(L"没人陪会捣蛋（溜达到图标前踢飞）", L"Mischief When Idle (kick icons)"));
        AppendMenuW(m, MF_POPUP | MF_STRING, (UINT_PTR)animMenu, Tr(L"动画（鲸鱼娘）", L"Animation (Whale Girl)"));
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    // 「设置办公桌 Logo… / 清除办公桌 Logo」已按用户要求取消（不再出现在右键菜单）
    if (s.skin == 1 && !s.whaleForm)
        AppendMenuW(m, MF_STRING, CMD_WHALE_SWIM, Tr(L"变身鲸鱼游一圈", L"Turn into a Whale & Swim"));
    AppendMenuW(m, MF_STRING, CMD_EXIT, Tr(L"退出", L"Exit"));
    POINT pt = {};
    GetCursorPos(&pt);
    HWND prev = GetForegroundWindow();
    SetForegroundWindow(s.hwnd);
    s.menuOpen = true;          // 菜单开着时先别溜达
    const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_NONOTIFY,
                                        pt.x, pt.y, 0, s.hwnd, nullptr);
    s.menuOpen = false;
    s.roamX = (float)s.winX; s.roamY = (float)s.winY;
    s.roamWait = max(s.roamWait, 0.8f);
    PostMessageW(s.hwnd, WM_NULL, 0, 0);
    if (prev && prev != s.hwnd && IsWindow(prev)) SetForegroundWindow(prev);
    DestroyMenu(m);
    if (cmd) HandleCommand(cmd);
}

// ---------------------------------------------------------------- 窗口过程
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (s.taskbarCreatedMsg && msg == s.taskbarCreatedMsg) {
        return 0;              // 没有单独的托盘图标，任务栏重建时无需处理
    }
    switch (msg) {
    case WM_NCHITTEST: {
        // 窗口只有当前档位的输出尺寸，命中区域仍按逻辑画布定义 → 坐标乘回去
        const int x = GET_X_LPARAM(lp) - s.winX;
        const int y = GET_Y_LPARAM(lp) - s.winY;
        return HitScene((float)x / g_petScale, (float)y / g_petScale) ? HTCLIENT : HTTRANSPARENT;
    }
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN: {
        if (s.whaleForm) EndWhaleSwim(false);
        SetCapture(hwnd);
        s.dragging = true;
        s.dragMoved = false;
        GetCursorPos(&s.dragStartCursor);
        s.dragStartWinX = s.winX;
        s.dragStartWinY = s.winY;
        if (s.sleeping) WakeUp();
        return 0;
    }
    case WM_MOUSEMOVE: {
        if (s.dragging && (GetAsyncKeyState(VK_LBUTTON) & 0x8000)) {
            POINT cur = {};
            GetCursorPos(&cur);
            const int dx = cur.x - s.dragStartCursor.x;
            const int dy = cur.y - s.dragStartCursor.y;
            if (!s.dragMoved && (abs(dx) + abs(dy) > 4)) s.dragMoved = true;
            if (s.dragMoved) MoveWindowTo(s.dragStartWinX + dx, s.dragStartWinY + dy, false);
            if (s.skin == 1) s.whaleDragVel = ClampF((float)dx * 0.55f, -16.0f, 16.0f);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (s.dragging) {
            s.dragging = false;
            ReleaseCapture();
            if (s.dragMoved) {
                SaveIni();
                WhaleOnPlayed(false);     // 拖着她换位置也算陪她玩
            } else if (!s.sleeping) {
                s.petTimer = 2.0f;
                s.heartSpawn = 0.0f;
                s.mood = min(100.0f, s.mood + 6.0f);
                if (s.skin == 1) { s.whaleJumpT = 0.0f; s.whaleJumpKind = 0; }
                WhaleOnPlayed(false);     // 左键摸摸头：陪她玩 / 哄她摆回图标
            }
        }
        return 0;
    }
    case WM_RBUTTONUP: {
        ShowMenu();
        return 0;
    }
    case WM_TIMER: {
        if (wp == 1) TickAndRender();
        return 0;
    }
    case WM_COMMAND: {
        HandleCommand(LOWORD(wp));
        return 0;
    }
    case WM_APP + 101: {       // 第二个实例唤起
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        s.petTimer = 1.5f;
        s.heartSpawn = 0.0f;
        return 0;
    }
    case WM_APP + 104: {       // 主程序桌面刷新 / 桌面壳抬起：立刻把宠物同步回桌面层
        SyncPetDesktopLayer();
        return 0;
    }
    case WM_APP + 102: {       // 主程序改了动画参数：立刻重读 pet.ini 生效
        s.anim = ReadAnim();
        if (!s.anim.blink || s.anim.paused) s.blinkT = 0.0f;
        if (s.hwnd) InvalidateRect(s.hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (g_prankIconsDirty.load()) g_prankAction.store(PRANK_RESTORE);   // 宠物退出时兜底：让主循环把图标摆回去
        SaveIni();
        KillTimer(hwnd, 1);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ---------------------------------------------------------------- 进程内启动 / 退出（供主程序调用）
static HANDLE g_thread = nullptr;

static DWORD WINAPI PetThreadProc(LPVOID) {
    srand(GetTickCount());
    s = AppState{};
    g_quit.store(false);
    g_keyCount.store(0);
    g_mouseDx.store(0);
    g_mouseDy.store(0);
    g_watching.store(0);
    g_audioPeak.store(0);

    // GDI+ 在进程内只初始化一次：Render() 里的静态 Bitmap/Graphics 重启后继续复用
    static bool gdipStarted = false;
    if (!gdipStarted) {
        GdiplusStartupInput gsi;
        ULONG_PTR token = 0;
        GdiplusStartup(&token, &gsi, nullptr);
        gdipStarted = true;
    }
    InitFonts();
    LoadDeskLogo();
    LoadIni();

    RECT wa = { 0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN) };
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    if (!s.hasSavedPos) {
        s.winX = wa.right - g_outW - 28;
        s.winY = wa.bottom - g_outH - 6;
    }

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);      // 重启时类已存在（ERROR_CLASS_ALREADY_EXISTS），忽略即可

    const DWORD ex = WS_EX_LAYERED | WS_EX_TOOLWINDOW | (s.topmost ? WS_EX_TOPMOST : 0);
    s.hwnd = CreateWindowExW(ex, kClass, s.skin == 1 ? L"桌面宠物 · 鲸鱼娘" : L"桌面宠物 · 小橘猫", WS_POPUP,
                             s.winX, s.winY, g_outW, g_outH, nullptr, nullptr, inst, nullptr);
    if (!s.hwnd) return 1;
    s.taskbarCreatedMsg = RegisterWindowMessageW(L"TaskbarCreated");
    s.roamX = (float)s.winX; s.roamY = (float)s.winY; s.roamInited = true;
    s.lastKeyCount = g_keyCount.load();
    const DWORD now0 = GetTickCount();
    g_lastKeyTick.store(now0);
    g_lastMouseTick.store(now0);
    QueryPerformanceFrequency(&s.qpf);
    QueryPerformanceCounter(&s.prevQ);

    HANDLE thHook = CreateThread(nullptr, 0, HookThread, nullptr, 0, nullptr);
    HANDLE thMon = CreateThread(nullptr, 0, MonitorThread, nullptr, 0, nullptr);

    TickAndRender();
    SetTimer(s.hwnd, 1, 33, nullptr);
    ShowWindow(s.hwnd, SW_SHOWNOACTIVATE);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    g_quit.store(true);
    if (thHook) { WaitForSingleObject(thHook, 500); CloseHandle(thHook); }
    if (thMon) { WaitForSingleObject(thMon, 500); CloseHandle(thMon); }
    s.hwnd = nullptr;
    return 0;
}

namespace pet {

bool IsRunning() {
    return FindWindowW(kClass, nullptr) != nullptr;
}

void Show() {
    if (HWND ex = FindWindowW(kClass, nullptr)) PostMessageW(ex, WM_APP + 101, 0, 0);
}

void KeepOnDesktop() {
    if (HWND ex = FindWindowW(kClass, nullptr)) PostMessageW(ex, WM_APP + 104, 0, 0);
}

bool Start() {
    if (IsRunning()) {
        Show();
        return true;
    }
    if (g_thread) {
        if (WaitForSingleObject(g_thread, 2000) == WAIT_OBJECT_0) {
            CloseHandle(g_thread);
            g_thread = nullptr;
        } else {
            return false;
        }
    }
    g_thread = CreateThread(nullptr, 0, PetThreadProc, nullptr, 0, nullptr);
    if (!g_thread) return false;
    for (int i = 0; i < 300; ++i) {
        if (IsRunning()) return true;
        if (WaitForSingleObject(g_thread, 0) == WAIT_OBJECT_0) break;
        Sleep(10);
    }
    return IsRunning();
}

void Stop() {
    if (HWND ex = FindWindowW(kClass, nullptr)) PostMessageW(ex, WM_CLOSE, 0, 0);
    if (g_thread) {
        if (WaitForSingleObject(g_thread, 2500) == WAIT_OBJECT_0) {
            CloseHandle(g_thread);
            g_thread = nullptr;
        }
    }
}

bool Enabled() {
    return ReadEnabled();
}

void SetEnabled(bool on) {
    WriteEnabled(on);
}

int Skin() {
    const DWORD now = GetTickCount();
    if (g_skinCache < 0 || now - g_skinCacheTick > 250) {
        g_skinCache = ReadSkin();
        g_skinCacheTick = now;
    }
    return g_skinCache;
}

void SetSkin(int skin) {
    skin = (skin == 1) ? 1 : 0;
    WriteSkin(skin);
    if (HWND ex = FindWindowW(kClass, nullptr))
        PostMessageW(ex, WM_COMMAND, (WPARAM)(CMD_SKIN_CAT + skin), 0);
}

AnimCfg Anim() {
    const DWORD now = GetTickCount();
    if (!g_animCacheValid || now - g_animCacheTick > 250) {
        g_animCache = ReadAnim();
        g_animCacheTick = now;
        g_animCacheValid = true;
    }
    AnimCfg c;
    c.speed = g_animCache.speed;
    c.amp = g_animCache.amp;
    c.paused = g_animCache.paused;
    c.autoAct = g_animCache.autoAct;
    c.hair = g_animCache.hair;
    c.tail = g_animCache.tail;
    c.blink = g_animCache.blink;
    c.fin = g_animCache.fin;
    c.steam = g_animCache.steam;
    c.prank = g_animCache.prank;
    c.roam = g_animCache.roam;
    return c;
}

void SetAnim(const AnimCfg& cfg) {
    WhaleAnimCfg a;
    a.speed = ClampAnimSpeed(cfg.speed);
    a.amp = ClampAnimAmp(cfg.amp);
    a.paused = cfg.paused;
    a.autoAct = cfg.autoAct;
    a.hair = cfg.hair;
    a.tail = cfg.tail;
    a.blink = cfg.blink;
    a.fin = cfg.fin;
    a.steam = cfg.steam;
    a.prank = cfg.prank;
    a.roam = cfg.roam;
    WriteAnim(a);
    g_animCache = a;
    g_animCacheTick = GetTickCount();
    g_animCacheValid = true;
    if (HWND ex = FindWindowW(kClass, nullptr))
        PostMessageW(ex, WM_APP + 102, 0, 0);
}

// 主循环每帧调用：取走一个待执行的捣蛋动作（在指定图标处踢飞 / 复原）
bool ConsumeExitRequest() {
    return g_exitRequested.exchange(false);
}

pet::PrankCommand PrankPoll() {
    pet::PrankCommand c;
    const int act = g_prankAction.exchange(0);
    if (act == PRANK_KICK_AT) {
        c.action = PRANK_KICK_AT;
        c.index = g_prankKickIdx.load();
        c.dirX = g_prankKickDirX.load();
        c.dirY = g_prankKickDirY.load();
        if (c.index >= 0) g_prankIconsDirty.store(true);
        else c.action = PRANK_NONE;
    } else if (act == PRANK_RESTORE) {
        c.action = PRANK_RESTORE;
        g_prankIconsDirty.store(false);
    } else if (act == PRANK_RESTORE_ONE) {
        c.action = PRANK_RESTORE_ONE;
        c.index = g_prankRestoreIdx.load();
        if (c.index < 0) c.action = PRANK_NONE;
    }
    return c;
}

void SetIconTargets(const std::vector<PrankIconInfo>& icons) {
    std::lock_guard<std::mutex> lk(g_iconTargetsMutex);
    g_iconTargets = icons;
}

}  // namespace pet
