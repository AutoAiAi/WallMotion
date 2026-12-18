// icons.h —— 桌面图标层：栅栏式分类（收纳盒）、拖拽、整理、双击打开
#pragma once
#include <d3d11.h>
#include <string>
#include <vector>
#include "textlayer.h"

class Renderer;

struct DeskIcon {
    std::wstring name;      // 显示名
    std::wstring path;      // 解析路径
    std::wstring cat;       // 自动分类键
    int   imgW = 0, imgH = 0;
    ID3D11Texture2D*          tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    TextLayer label;
    TextLayer labelShadow;  // macOS：白色标签后的柔和暗影，保证在浅色壁纸上可读
    int   group = 0;        // 所属栅栏
    int   slot  = 0;        // 栅栏内序号
    float x = 0, y = 0;     // 图标左上角（像素）
    bool  manual  = false;   // 用户手工归类的项，整理时不动
    bool  dragging = false;
    bool  selected = false;  // 多选 / 框选选中
    float dragDX = 0, dragDY = 0;
    long long sortSize = 0;            // 文件大小（排序用）
    unsigned long long sortTime = 0;   // 修改时间（排序用）
    std::wstring sortType;             // 项目类型（排序用）
    bool  isFolder = false;
    bool  hasPos = false;              // 散放坐标已确定（保持原有排列不再自动挪动）
};

struct IconFence {
    std::wstring name;
    TextLayer    title;
    std::vector<int> items;
    float x = 0, y = 0, w = 0, h = 0;
    bool  custom = false;          // 用户拖过/改过大小，使用手工位置
    bool  locked = false;          // 锁定位置与大小（不能拖动 / 缩放）
    bool  collapsed = false;       // 缩小（折叠）：只显示标题条
    int   viewMode = 0;            // 显示方式：0 大图标网格  1 紧凑列表
    int   scroll = 0;              // 固定大小的格子内容滚动偏移（像素，向下为正）
};

class DesktopIcons {
public:
    bool Refresh(ID3D11Device* dev, int screenW, int screenH);
    // 启动时用：RefreshBegin 只枚举+布局（毫秒级），位图交给 TextureStep 每帧补几张，
    // 避免一次卡住半秒导致「壁纸出来了但桌面半天不动」。
    bool RefreshBegin(ID3D11Device* dev, int screenW, int screenH);
    void TextureStep(ID3D11Device* dev, int budgetMs);
    bool Pending() const { return m_texCursor < (int)m_items.size() + (int)m_apps.size(); }
    void Release();

    void Organize();                       // 自动分类 + 排布
    void SetExplorerSort(int key, bool desc); // 跟随系统桌面排序：0 名称 1 大小 2 类型 3 日期
    void LayoutFences();
    void Draw(Renderer& r, int screenW, int screenH);

    int  Count() const { return (int)m_items.size(); }
    int  HitTest(float px, float py) const;
    int  FenceAt(float px, float py) const;        // 点在本框内（含标题、空白处）
    void TidyFence(int idx);                       // 只整理这一个框
    int  FenceTitleAt(float px, float py) const;   // 点在标题条上 → 可拖动整个框
    int  FenceCornerAt(float px, float py) const;  // 点右下角 → 可改大小
    int  FenceButtonAt(float px, float py) const;  // 标题条按钮：高 4 位 = 框索引，低 4 位 1=缩小 2=锁定；-1 无
    bool FenceLocked(int idx) const { return idx >= 0 && idx < (int)m_fences.size() && m_fences[idx].locked; }
    bool FenceCollapsed(int idx) const { return idx >= 0 && idx < (int)m_fences.size() && m_fences[idx].collapsed; }
    int  FenceViewMode(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].viewMode : 0; }
    std::wstring FenceName(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].name : std::wstring(); }
    void ToggleFenceLock(int idx);
    void ToggleFenceCollapse(int idx);
    void SetFenceViewMode(int idx, int mode);
    void RenameFence(int idx, const std::wstring& newName);
    void DissolveFence(int idx);      // 解散格子：里面的图标散放回桌面，格子本身删除
    void BeginFenceMove(int idx, float px, float py);
    void FenceMoveTo(float px, float py);
    void BeginFenceResize(int idx, float px, float py);
    void FenceResizeTo(float px, float py);
    void EndFenceDrag();
    void ResetLayout();                            // 恢复默认网格（清掉手工位置）
    void Dbg(const char* msg) const;               // 调试记录
    void RaiseFence(int idx);                      // 把某栅栏提到最上层
    void BeginDrag(int idx, float px, float py);
    void DragTo(float px, float py);
    int  EndDrag(float px, float py);      // 松手吸附（可跨栅栏换分类）
    void Launch(int idx) const;
    std::wstring ItemPath(int idx) const;
    void ShowItemMenu(int idx);            // 右键菜单：移动分类 / 打开
    void ShowShellMenu(int idx, HWND owner);   // 右键：系统原生文件菜单
    void DetachIcon(int idx, float px, float py);   // 放到桌面上（不属于任何框）
    // ---- 多选 / 框选 / 删除 / 新建 / 同步 / 滚动
    void ClearSelection();
    void SelectOnly(int idx);
    void ToggleSelection(int idx);
    bool IsSelected(int idx) const;
    int  SelectedCount() const;
    int  FirstSelected() const;
    bool AnySelected() const { return FirstSelected() >= 0; }
    bool BeginMarquee(float px, float py);
    void MarqueeTo(float px, float py);
    bool EndMarquee(bool add);                 // 松手：选中与矩形相交的图标
    bool MarqueeActive() const { return m_mqActive; }
    void MarqueeRect(float& x, float& y, float& w, float& h) const;
    int  DeleteSelected();                     // 移到回收站（可撤销），返回删除数量
    bool DeleteAt(int idx);
    bool IsRecycleAt(float px, float py);       // 该位置是不是回收站（Dock 回收站 / 桌面回收站图标）
    bool IsRecycleItem(int idx) const;
    bool NewDesktopItem(int kind);              // 0=文件夹 1=文本文档
    bool AddFenceAt(float px, float py);        // 在指定位置新建一个整理格子
    bool WheelAt(float px, float py, int delta); // 鼠标滚轮在格子上滚动内容，返回是否已处理
    void SyncCheck();                           // 桌面文件变化时自动重新同步（主循环周期调用）
    void OnResize(int screenW, int screenH);
    void ArrangeLoose();                            // 桌面散放图标自动排列（列优先填空）
    bool AutoLoose() const { return m_autoLoose; }
    void SetAutoLoose(bool on);                     // 开关：桌面图标自动排列
    int  Style() const { return m_style; }          // 0 栅栏收纳（Windows）  1 macOS 桌面
    void SetStyle(int s);
    void ArrangeMacAll();                           // macOS 布局：贴右侧成列

    // ---- 底部 Dock 栏 / Launchpad 全屏面板
    void DrawDock(Renderer& r, int screenW, int screenH);
    int  DockHitTest(float px, float py);           // >=0 图标索引；-2 Launchpad；-100-i 运行程序；-1000-k 本机软件；-1 不在 Dock
    bool DockArea(float px, float py);
    void LaunchApp(int appIdx) const;               // 打开「本机软件」列表里的一项
    int  AppCount() const { return (int)m_apps.size(); }

    // ---- Dock 可编辑：拖动排序 / 拖出移除 / 拖入添加（顺序存 icons.ini）
    int  DockSlotHit(float px, float py);           // >=0 收藏槽位；-2 Launchpad；-3 运行中；-4 回收站；-1 无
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
    void SetTopInset(float px);                     // 顶部让出的高度（macOS 菜单栏）
    // ---- 桌面搜索框
    bool SearchBoxOn() const { return m_searchBox; }
    void SetSearchBoxOn(bool on);
    bool SearchBoxHitTest(float px, float py) const;
    void DrawSearchBox(Renderer& r, int screenW, int screenH);
    // 搜索框拖动：按住胶囊拖到任意位置（松手后写进 icons.ini，按屏幕比例保存）；轻点仍打开搜索窗
    bool SearchBoxDragActive() const { return m_sbDrag; }
    void BeginSearchBoxDrag(float px, float py);
    void MoveSearchBoxDrag(float px, float py);
    void EndSearchBoxDrag(bool commit);
    void ResetSearchBoxPos();                       // 复位回默认位置（顶部/底部居中）
    void Relayout();                                // 工作区变化后重新排布图标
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
    bool LaunchpadLaunch(int viewIdx) const;        // 启动当前视图（热门 / 搜索结果）里的一项
    int  LaunchpadViewCount() const { return (int)m_lpView.size(); }

    int  LastSeen() const { return m_seen; }
    int  LastTextured() const { return m_textured; }
    void LoadMap(ID3D11Device* dev);       // 读取 icons.ini 的分类归属
    void SaveMap() const;

private:
    void EnsureGroups();
    int  GroupByName(const std::wstring& n) const;
    void AssignByType();
    void MoveItemToGroup(int idx, int group);
    std::wstring IniPath() const;
    void GetWorkArea(float& L, float& T, float& W, float& H) const;
    void PlaceLooseAt(int idx, float px, float py);   // 散放图标吸附到最近的空格子
    void DrawMacIcons(Renderer& r);                   // macOS 风格图标（大图标 + 居中名字，无框）
    void DrawMarqueeOverlay(Renderer& r);

        struct DockCell { int idx; float x, y, w, h; };
    void LayoutDock(int W, int H, std::vector<DockCell>& out);
    void LayoutLaunchpad(int W, int H, float& gx, float& gy, float& cw, float& ch) const;
    void ScanApps();                              // 扫描本机已安装软件（开始菜单快捷方式）
    std::wstring CellPath(int id) const;          // Dock 单元格 → 解析路径
    std::wstring AppPath(int appIdx) const;
    int  AppByPath(const std::wstring& p) const;
    ID3D11ShaderResourceView* CellSrv(int id) const;

    std::vector<DeskIcon>  m_items;
    std::vector<DeskIcon>  m_apps;       // 本机已安装软件（开始菜单里的快捷方式）
    std::vector<IconFence> m_fences;
    int m_screenW = 1920, m_screenH = 1080;
    int m_cellW = 96, m_cellH = 104;
    int m_perRow = 4;
    int m_pad = 12, m_titleH = 32, m_gap = 14, m_marginX = 18, m_marginY = 16;
    int m_seen = 0, m_textured = 0;
    int m_texCursor = 0;           // 增量提取进度（已处理的图标数）
    std::vector<int> m_order;      // 栅栏叠放顺序（最后画的在最上）
    float m_workL = 0, m_workT = 0, m_workW = 0, m_workH = 0;   // 可用桌面区（不含任务栏）

    int   m_dragFence = -1;
    int   m_dragMode  = 0;        // 1 移动  2 改大小
    float m_grabDX = 0, m_grabDY = 0;
    bool  m_autoLoose = true;     // 桌面散放图标是否自动整齐排列
    int   m_sortKey = -1;         // 跟随系统桌面的排序字段（-1=默认按名称）
    bool  m_sortDesc = false;
    float m_hoverX = 0, m_hoverY = 0;   // 最近一次鼠标位置（新建格子定位用）
    bool  m_mqActive = false;      // 框选中
    bool  m_mqAdd = false;
    float m_mqX0 = 0, m_mqY0 = 0, m_mqX1 = 0, m_mqY1 = 0;
    unsigned long long m_deskSig = 0;   // 桌面目录签名（检测桌面文件变化）
    static unsigned long long CalcDeskSig();
    bool  m_searchBox = true;     // 桌面右下角搜索框
    int   m_style = 0;            // 0 栅栏收纳  1 macOS 桌面
    ID3D11Device* m_dev = nullptr;   // 最近一次刷新时的 D3D 设备（改名重建标题贴图用）
    float m_topInset = 0.0f;      // 顶部预留（macOS 菜单栏高度）

    // Dock
    std::vector<int> m_dock;      // Dock 上的单元格（>=0 桌面项索引；-1000-k 本机软件）
    int   m_trash = -1;           // 回收站索引（固定在 Dock 最右）
    bool  m_dockOn = true;
    float m_dockX = 0, m_dockY = 0, m_dockW = 0, m_dockH = 0;
    float m_dockIconSz = 56.0f;   // 当前 Dock 图标尺寸（软件多时整体缩小 / 折行）
    float m_dockCell   = 66.0f, m_dockGap = 6.0f, m_dockPadX = 14.0f;
    float m_dockScale[160] = {};    // 每个 Dock 图标当前放大倍率（弹簧缓动到目标）
    float m_dockScaleVel[160] = {}; // 放大弹簧速度（帧率无关）
    bool  m_dockAnimInit = false;   // 首帧把倍率置 1，避免启动时从 0 弹出
    long long m_dockAnimQpc = 0;    // 上次动画时刻（QueryPerformanceCounter）

    // Dock 编辑（拖动排序 / 拖出移除 / 拖入添加）
    bool m_dockCustom = false;            // 用户改过：按 m_dockSaved 显示，不再自动补满
    bool m_dockWasCustom = false;         // 拖动开始前是否已经是自定义顺序（点击则还原）
    std::vector<std::wstring> m_dockSaved;    // 自定义顺序（解析路径）
    std::vector<std::wstring> m_dockBackup;   // 拖动开始时的顺序（点击未拖动则还原）
    std::wstring m_dockDragPath;          // 正在拖动的项（空 = 没在拖）
    int   m_dockDragIdx = -1;             // 正在拖动的图标索引
    bool  m_dockOut = false;              // 已拖离 Dock（松手即移除）
    int   ItemByPath(const std::wstring& p) const;
    void  SnapshotDock();                 // 把当前 Dock 内容冻结成自定义顺序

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
    void  RebuildLaunchpadView();
    float SearchBoxX(int screenW) const;
    float SearchBoxY(int screenH) const;
    bool  m_sbPosSet = false;      // 用户拖过搜索框（自定义位置生效）
    float m_sbX = 0.0f, m_sbY = 0.0f;   // 搜索框胶囊左上角（像素）
    bool  m_sbDrag = false;        // 正在拖动
    float m_sbDragOffX = 0.0f, m_sbDragOffY = 0.0f;   // 按住点相对胶囊左上角的偏移
    bool  m_sbBackSet = false;     // 拖动开始前的状态（轻点还原用）
    float m_sbBackX = 0.0f, m_sbBackY = 0.0f;
};
