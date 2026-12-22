// icons.h —— 桌面壳 UI 层（Dock / Launchpad / 桌面搜索框）
// 桌面整理（栅栏 / 规则 / 抽屉 / 图标布局）已整体交给开源引擎 Rust Desktop Icons，
// 本类只保留与桌面整理无关的桌面壳组件，并负责枚举桌面图标与本机软件供 Dock / Launchpad 使用。
#pragma once
#include <d3d11.h>
#include <string>
#include <vector>
#include "textlayer.h"

class Renderer;

// 用指定软件打开一组文件（后台线程执行 ShellExecute，不阻塞桌面渲染）
void EnqueueOpenFilesAsync(const std::wstring& app, const std::vector<std::wstring>& files);

struct DeskIcon {
    std::wstring name;      // 显示名
    std::wstring path;      // 解析路径
    std::wstring cat;       // 预留分类键
    int   imgW = 0, imgH = 0;
    ID3D11Texture2D*          tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    TextLayer label;
    TextLayer labelShadow;  // 名字柔和暗影（Launchpad / Dock 文本可读性）
};

class DesktopIcons {
public:
    bool Refresh(ID3D11Device* dev, int screenW, int screenH);
    // 启动时用：RefreshBegin 只枚举+建文字（毫秒级），位图交给 TextureStep 每帧补几张
    bool RefreshBegin(ID3D11Device* dev, int screenW, int screenH);
    void TextureStep(ID3D11Device* dev, int budgetMs);
    bool Pending() const { return m_texCursor < (int)m_items.size() + (int)m_apps.size(); }
    void Release();

    // ---- 底部 Dock 栏 / Launchpad 全屏面板
    void DrawDock(Renderer& r, int screenW, int screenH);
    int  DockHitTest(float px, float py);           // >=0 图标索引；-2 Launchpad；-100-i 运行程序；-1000-k 本机软件；-1 不在 Dock
    bool DockArea(float px, float py);
    void DockRect(RECT& out) const;                 // Dock 面板屏幕矩形（给 Chrome 层热区用）
    void LaunchApp(int appIdx) const;               // 打开「本机软件」列表里的一项
    int  AppCount() const { return (int)m_apps.size(); }

    // ---- Dock 可编辑：拖动排序 / 拖出移除 / 拖入添加（顺序存 icons.ini）
    int  DockSlotHit(float px, float py);           // >=0 收藏槽位；-2 Launchpad；-3 运行中；-4 回收站；-5 文件互传；-1 无
    void BeginDockDrag(int slot, float px, float py);
    void DockDragTo(float px, float py);
    bool EndDockDrag(float px, float py);           // true = 松手位置在 Dock 外，已移除
    void CancelDockDrag();                          // 只是点了一下：还原并准备启动
    bool DockDragActive() const { return !m_dockDragPath.empty(); }
    int  DockDragItem() const { return m_dockDragIdx; }
    bool AddToDock(int itemIdx, float px, float py);   // 桌面图标拖进 Dock
    bool DockCustom() const { return m_dockCustom; }
    void ResetDock();                               // 恢复默认收藏（清掉自定义顺序）
    void RefreshRunningApps(ID3D11Device* dev);     // 枚举运行中的软件并生成图标（内部 2 秒节流）
    bool ActivateRunning(int slot);                 // 点击运行项：前置/最小化
    void ReleaseRunning();
    bool DockOn() const { return m_dockOn; }
    void SetDockOn(bool on);
    void SetTopInset(float px) { m_topInset = px; }

    // ---- 桌面搜索框
    bool SearchBoxOn() const { return m_searchBox; }
    void SetSearchBoxOn(bool on);
    bool SearchBoxHitTest(float px, float py) const;
    bool SearchBoxRect(RECT& out) const;            // 搜索框胶囊的屏幕矩形（给 Chrome 层热区用）
    void DrawSearchBox(Renderer& r, int screenW, int screenH);
    // 搜索框拖动：按住胶囊拖到任意位置（松手后写进 icons.ini，按屏幕比例保存）；轻点仍打开搜索窗
    bool SearchBoxDragActive() const { return m_sbDrag; }
    void BeginSearchBoxDrag(float px, float py);
    void MoveSearchBoxDrag(float px, float py);
    void EndSearchBoxDrag(bool commit);
    void ResetSearchBoxPos();                       // 复位回默认位置（底部居中）
    // 搜索框缩放：拖边缘 / 角落改大小（写进 icons.ini）
    bool SearchBoxResizeHitTest(float px, float py, int* mode) const;   // 位掩码：1 右 2 左 4 下 8 上
    void BeginSearchBoxResize(float px, float py, int mode);
    bool SearchBoxResizeActive() const { return m_sbResize; }
    int  SearchBoxResizeMode() const { return m_sbResizeMode; }
    void MoveSearchBoxResize(float px, float py);
    void EndSearchBoxResize(bool commit);
    void NudgeSearchBoxSize(float dw, float dh);

    // ---- Launchpad 全屏面板
    void OpenLaunchpad();
    void CloseLaunchpad();
    bool LaunchpadOpen() const { return m_launchpad; }
    void LaunchpadPage(int d);
    void DrawLaunchpad(Renderer& r, int screenW, int screenH);
    int  LaunchpadHitTest(float px, float py);      // >=0 当前视图下标；-2 上一页；-3 下一页；-1 空白
    // Launchpad 搜索：默认一屏「热门应用」，输入关键词检索本机全部软件
    void LaunchpadType(wchar_t ch);
    void LaunchpadBackspace();
    void LaunchpadClearQuery();
    void LaunchpadSubmit() { m_lpSubmit = true; }
    bool LaunchpadTakeSubmit() { const bool v = m_lpSubmit; m_lpSubmit = false; return v; }
    bool LaunchpadLaunch(int viewIdx);        // 启动当前视图（热门 / 搜索结果）里的一项
    int  LaunchpadViewCount() const { return (int)m_lpView.size(); }

    // ---- 桌面项枚举结果（供 Dock / Launchpad 使用）
    int  Count() const { return (int)m_items.size(); }
    std::wstring ItemPath(int idx) const;
    std::wstring ItemName(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].name : std::wstring(); }
    bool IsRecycleItem(int idx) const;
    bool IsRecycleAt(float px, float py);
    void Launch(int idx);

    void LoadMap(ID3D11Device* dev);       // 读取 icons.ini 的 Dock / 搜索框设置
    void SaveMap() const;

private:
    static void ReleaseItem(DeskIcon& it);
    std::wstring IniPath() const;
    void GetWorkArea(float& L, float& T, float& W, float& H) const;
    void ScanApps();                              // 扫描本机已安装软件（开始菜单快捷方式）
    int  ItemByPath(const std::wstring& p) const;
    std::wstring CellPath(int id) const;          // Dock 单元格 → 解析路径
    std::wstring AppPath(int appIdx) const;
    int  AppByPath(const std::wstring& p) const;
    ID3D11ShaderResourceView* CellSrv(int id) const;
    void SnapshotDock();                          // 把当前 Dock 内容冻结成自定义顺序
    struct DockCell { int idx; float x, y, w, h; };
    void LayoutDock(int W, int H, std::vector<DockCell>& out);
    void LayoutLaunchpad(int W, int H, float& gx, float& gy, float& cw, float& ch) const;
    void RebuildLaunchpadView();
    float SearchBoxX(int screenW) const;
    float SearchBoxY(int screenH) const;
    float SearchBoxW(int screenW) const;
    float SearchBoxH() const;
    int  ItemIndexByPath(const std::wstring& p) const { return ItemByPath(p); }

    std::vector<DeskIcon>  m_items;
    std::vector<DeskIcon>  m_apps;       // 本机已安装软件（开始菜单里的快捷方式）
    int   m_screenW = 1920, m_screenH = 1080;
    int   m_cellW = 76, m_cellH = 101;
    int   m_seen = 0, m_textured = 0;
    int   m_texCursor = 0;           // 增量提取进度（已处理的图标数）
    ID3D11Device* m_dev = nullptr;   // 最近一次刷新时的 D3D 设备
    float m_topInset = 0.0f;         // 顶部预留（macOS 菜单栏高度）

    // Dock
    std::vector<int> m_dock;      // Dock 上的单元格（>=0 桌面项索引；-1000-k 本机软件）
    int   m_trash = -1;           // 回收站索引（固定在 Dock 最右）
    bool  m_dockOn = false;
    float m_dockX = 0, m_dockY = 0, m_dockW = 0, m_dockH = 0;
    float m_dockIconSz = 56.0f;
    float m_dockCell   = 66.0f, m_dockGap = 6.0f, m_dockPadX = 14.0f;
    float m_dockScale[160] = {};    // 每个 Dock 图标当前放大倍率（弹簧缓动到目标）
    float m_dockScaleVel[160] = {}; // 放大弹簧速度（帧率无关）
    bool  m_dockAnimInit = false;   // 首帧把倍率置 1，避免启动时从 0 弹出
    long long m_dockAnimQpc = 0;    // 上次动画时刻（QueryPerformanceCounter）

    // Dock 编辑（拖动排序 / 拖出移除 / 拖入添加）
    bool m_dockCustom = false;
    bool m_dockWasCustom = false;
    std::vector<std::wstring> m_dockSaved;    // 自定义顺序（解析路径）
    std::vector<std::wstring> m_dockBackup;   // 拖动开始时的顺序（点击未拖动则还原）
    std::wstring m_dockDragPath;          // 正在拖动的项（空 = 没在拖）
    int   m_dockDragIdx = -1;             // 正在拖动的图标索引
    bool  m_dockOut = false;              // 已拖离 Dock（松手即移除）

    struct RunningApp {
        HWND hwnd = nullptr;
        std::wstring name;
        ID3D11Texture2D*          tex = nullptr;
        ID3D11ShaderResourceView* srv = nullptr;
    };
    std::vector<RunningApp> m_running;   // 实时运行中的软件（窗口程序）
    DWORD m_lastRunScan = 0;             // 上次刷新时刻（节流）

    // Launchpad
    struct LpEntry { bool app; int idx; };   // app=true → m_apps[idx]，否则 m_items[idx]
    bool  m_launchpad = false;
    int   m_lpPage = 0;
    int   m_lpCols = 8, m_lpRows = 4;
    std::vector<LpEntry> m_lpView;   // 当前显示列表（热门应用 / 搜索结果）
    std::wstring m_lpQuery;          // 搜索关键词
    bool  m_lpSubmit = false;        // 回车提交（由主循环启动第一个结果）
    bool  m_lpTextDirty = false;
    TextLayer m_lpSearch;      // 搜索框占位文字
    TextLayer m_lpQueryText;   // 当前输入的关键词
    TextLayer m_lpEmpty;       // 无匹配提示
    TextLayer m_sbText;        // 桌面搜索框占位文字
    TextLayer m_sbHint;        // 桌面搜索框快捷键提示

    // 搜索框位置/尺寸
    bool  m_sbPosSet = false;      // 用户拖过搜索框（自定义位置生效）
    float m_sbX = 0.0f, m_sbY = 0.0f;   // 搜索框胶囊左上角（像素）
    bool  m_sbDrag = false;        // 正在拖动
    float m_sbDragOffX = 0.0f, m_sbDragOffY = 0.0f;
    bool  m_sbBackSet = false;
    float m_sbBackX = 0.0f, m_sbBackY = 0.0f;
    float m_sbW = 0.0f, m_sbH = 0.0f;
    bool  m_sbResize = false;
    int   m_sbResizeMode = 0;
    float m_sbResizeStartW = 0.0f, m_sbResizeStartH = 0.0f;
    float m_sbResizeStartX = 0.0f, m_sbResizeStartY = 0.0f;
    float m_sbResizeStartPx = 0.0f, m_sbResizeStartPy = 0.0f;
    float m_sbResizeBackW = 0.0f, m_sbResizeBackH = 0.0f;
    bool  m_searchBox = true;     // 桌面搜索框
};
