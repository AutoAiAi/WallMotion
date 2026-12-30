// icons.h —— 桌面图标层：栅栏式分类（收纳盒）、拖拽、整理、双击打开
#pragma once
#include <d3d11.h>
#include <set>
#include <map>
#include <string>
#include <vector>
#include "textlayer.h"

class Renderer;

// 真桌面（explorer 图标格网）下栅栏的垂直留白：标题条 → 第一排格子、最后一排格子 → 框底。
// 非 native 时这两个值由 m_pad 推出（pad/2 与 pad/2+4），保持旧版自绘布局不变。
constexpr float kFenceGridTopGap = 8.0f;
constexpr float kFenceGridBotGap = 10.0f;

// 用指定软件打开一组文件（后台线程执行 ShellExecute，不阻塞桌面渲染）
void EnqueueOpenFilesAsync(const std::wstring& app, const std::vector<std::wstring>& files);
// 把外部拖进桌面回收站的一组文件移入回收站（可还原），返回实际处理的文件数
int SendFilesToRecycleBin(const std::vector<std::wstring>& paths);
// 把一组文件路径写入剪贴板（CF_HDROP + Preferred DropEffect + Shell IDList Array），与资源管理器复制/剪切对齐；
// cut=true 表示剪切（DROPEFFECT_MOVE）。返回是否写成功。
bool DesktopClipboardWritePaths(const std::vector<std::wstring>& paths, bool cut);
// 文本输入框（EDIT）右键菜单：撤销/剪切/复制/粘贴/全选，在 screenPt（屏幕坐标）弹出
void WmShowTextEditMenu(HWND edit, POINT screenPt);
// 清空回收站后调用：作废回收站空/满状态缓存，让下一次 SyncCheck 立即按「空」重建回收站图标
void DesktopIcons_InvalidateRecycleBinCache();

// 自绘桌面：系统右键菜单里点了「重命名」（在自绘桌面下 shell 的重命名指向被隐藏的 explorer 列表视图），
// 由 shell 菜单线程回调主线程弹出本程序的内联重命名框（main.cpp 实现）
void DesktopUiRequestRename(int idx);

// 图标右键系统菜单独立子进程入口（wWinMain 见到 --icon-menu 时直接转入；见 icons.cpp）
int DesktopIcons_RunMenuChild(const wchar_t* args);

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
    bool  dragLift = false;  // 按住后真的拖动超过阈值才置位：只有这时才用「提起」样式画（放大+阴影），单击/双击按下瞬间图标保持原样不跳
    bool  selected = false;  // 多选 / 框选选中
    float dragDX = 0, dragDY = 0;
    float dragOrigX = 0, dragOrigY = 0;   // 起拖前的位置（拖到外部软件打开后取消拖拽要还原）
    long long sortSize = 0;            // 文件大小（排序用）
    unsigned long long sortTime = 0;   // 修改时间（排序用）
    std::wstring sortType;             // 项目类型（排序用）
    bool  isFolder = false;
    bool  hasPos = false;              // 散放坐标已确定（保持原有排列不再自动挪动）
    DWORD texRetryAt = 0;              // 图标纹理提取失败后的下次重试时刻（GetTickCount）
    bool  portal = false;              // 文件夹门户里显示的项目（真实路径在源目录，不属于桌面）
    int   nameGroup = 1;               // 「按名称排序」分组：0 系统命名空间项 1 用户桌面 2 公共桌面（与 Windows 桌面一致）
    int   nameOrder = 0;               // 命名空间项的枚举顺序（Windows 桌面把它们固定排在文件前面）
    // ---- 鲸鱼娘捣蛋：只是视觉 / 真桌面位置的临时偏移，不写回模型坐标和 icons.ini，复原即清零
    float prankDX = 0.0f, prankDY = 0.0f, prankRot = 0.0f; // 目标偏移(px) / 落点旋转角(度)
    float prankX0 = 0.0f, prankY0 = 0.0f, prankR0 = 0.0f;  // 本段动画起点
    long long prankStart = 0;      // 动画起始 QPC tick
    long long prankDurTicks = 0;   // 动画时长 QPC tick（0 = 立即到目标）
    int   prankAnimKind = 0;       // 0 无 1 回弹(保留) 3 复原(缓出) 4 飞踢(抛物线腾空)
    float prankLift = 0.0f;        // 飞踢弧线的腾空高度(px)
    float prankSpinDeg = 0.0f;     // 飞踢途中额外空翻的整圈角度（360 的倍数，落地视觉等同于 prankRot）
    bool  prankKicked = false;     // 已被踢飞过（再踢时优先挑没踢过的）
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
    int   sortKey = -1;            // 本格自己的排序：-1 跟随系统桌面  0 名称 1 大小 2 类型 3 修改时间
    bool  sortDesc = false;        // 本格排序是否降序
    std::wstring portalPath;      // 文件夹门户：映射的源文件夹（空 = 普通格子）
    std::wstring portalView;      // 文件夹门户：当前浏览的子文件夹（空 = portalPath 根）
};

// 自动归类规则：新出现在桌面上的图标（没在 icons.ini 里记录归属的）按这些规则归入指定格子。
// 规则只决定显示归属，磁盘上的文件本身一个字节都不动。
struct AutoRule {
    std::wstring target;      // 目标整理框名
    std::wstring exts;        // 分号分隔扩展名（不带点），空 = 不限
    std::wstring keywords;    // 分号分隔文件名关键词（不区分大小写），空 = 不限
    long long    minBytes = 0;   // 最小大小（字节），0 = 不限
    int          maxAgeDays = 0; // 最近 N 天内修改过，0 = 不限
};

class DesktopIcons {
public:
    bool Refresh(ID3D11Device* dev, int screenW, int screenH);
    // 启动时用：RefreshBegin 只枚举+布局（毫秒级），位图交给 TextureStep 每帧补几张，
    // 避免一次卡住半秒导致「壁纸出来了但桌面半天不动」。
    bool RefreshBegin(ID3D11Device* dev, int screenW, int screenH);
    void TextureStep(ID3D11Device* dev, int budgetMs);
    // Dock 关闭时不必启动就预加载 147 个开始菜单图标：等 Dock / Launchpad 真正打开再补（对齐 RDI 仅加载可见页）
    bool Pending() const { return m_texCursor < (int)m_items.size() + ((m_dockOn || m_launchpad) ? (int)m_apps.size() : 0); }
    // 还有桌面图标没拿到纹理（新出现/上次提取失败）：主循环要继续调 TextureStep 重试，否则该项永远画不出来
    bool HasMissingTextures() const {
        for (const auto& it : m_items) if (!it.srv) return true;
        return false;
    }
    void Release();

    void Organize();                       // 自动分类 + 排布
    // 桌面分层（真桌面图标）：置 true 后本类只画栅栏/装饰，不再画图标、不再接管图标的点击与拖拽
    void SetNativeDesktop(bool on) { m_native = on; }
    // 「隐藏桌面图标」（右键菜单切换）：由 main 统一隐藏 explorer 的图标列表与本层画的框，
    // 这里只负责隐藏期间不再画框（真图标由 main 里 ShowWindow(lv, SW_HIDE) 负责）
    void SetIconsHidden(bool on) { m_iconsHidden = on; m_hidden = on; }
    bool IconsHidden() const { return m_iconsHidden; }
    // 「桌面整理」功能开关：关闭后不画整理框/Dock/搜索框，也不响应任何鼠标命中（恢复原生 Windows 桌面）
    void SetTidyOn(bool on) { m_tidyOn = on; }
    bool TidyOn() const { return m_tidyOn; }
    // 真图标拖动中，光标悬停在某个格子上：画高亮描边提示“松手归入此格”
    void SetDropHighlight(int idx) { m_dropHi = idx; }
    int  DropHighlight() const { return m_dropHi; }
    // 模型网格对齐 explorer 的真实图标格（LVM_GETITEMSPACING，本机 76x98）；不一致会被 explorer 吸附得错位
    void SetCellMetrics(int w, int h) { if (w >= 48 && h >= 48 && w <= 240 && h <= 260) { m_cellW = w; m_cellH = h; } }
    // 真桌面格网完整参数：间距 (gw,gh) + 原点 (ox,oy) = 图标坐标对格距的余数。
    // explorer 手动摆放时会把坐标吸附到 ox + gw*k / oy + gh*r，框和图标必须都摆在这套格点上，
    // 否则每个图标都会被 explorer 再吸偏一次（框内左右留白不对称、甚至两列吸进同一格）。
    void SetExplorerGrid(int ox, int oy, int gw, int gh);
    // 自绘桌面的紧凑格网（栅栏格子）：比 explorer 默认格距更密，图标在整理框里排得紧凑不松散。
    // 格距版本升级时会把旧格子里按旧尺寸存下的锁定框重算尺寸，并整体重排一次。
    void EnsureCompactGrid(int gw, int gh);
    bool ExplorerGridValid() const { return m_gridValid; }
    int  GridOriginX() const { return m_gridOX; }
    int  GridOriginY() const { return m_gridOY; }
    int  GridW() const { return m_cellW; }
    int  GridH() const { return m_cellH; }
    float GridSnapX(float x) const;    // 把像素坐标吸附到 explorer 格线
    float GridSnapY(float y) const;
    // 布局（框/散放图标坐标）变化后置位：native 模式下主循环据此补一次 Tidy，避免模型变了真桌面没跟上
    bool LayoutDirty() const { return m_layoutDirty; }
    void ClearLayoutDirty() { m_layoutDirty = false; }
    bool NativeDesktop() const { return m_native; }
    // 给「把真图标摆进栅栏」用：只暴露位置与路径，不动内部结构
    bool  ItemInFence(int idx) const { return idx >= 0 && idx < (int)m_items.size() && m_items[idx].group >= 0; }
    float ItemX(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].x : 0.0f; }
    float ItemY(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].y : 0.0f; }
    // ---- 鲸鱼娘·捣蛋（打乱 / 踢歪 / 复原桌面图标）----
    // 偏移只保存在内存里，模型坐标与 icons.ini 不变；复原后图标回到原位置（重启也不会留下乱局）
    // 只有被鲸鱼娘走到面前飞踢的那一个图标会腾空旋转飞出去，其余图标保持原位
    bool  PrankKickAt(int idx, float dirX, float dirY);  // 踢飞第 idx 个图标（dir：从她脚边指向图标的方向向量）；成功返回 true
    bool  PrankRestore();               // 把被踢飞的图标动画摆回原位置；成功返回 true
    bool  PrankRestoreAt(int idx);      // 只把第 idx 个被踢飞的图标动画摆回原位（逐个复原用）
    void  PrankClear();                 // 立即清零所有捣蛋偏移（真桌面模式复原用）
    bool  PrankHasAny() const;          // 当前有图标被弄乱（还没复原）
    bool  PrankAnimating();             // 捣蛋 / 复原动画进行中（主循环据此保持出帧）
    bool  PrankIconKickable(int idx) const;   // 可被踢的图标（非门户、没在拖）
    float PrankIconCenterX(int idx) const;    // 图标小图案中心的屏幕 X（含已被踢飞的偏移）
    float PrankIconCenterY(int idx) const;
    bool  PrankItemKicked(int idx) const;
    float PrankOffX(int idx) const;     // 当前视觉偏移（动画中为实时值）
    float PrankOffY(int idx) const;
    float PrankRotDeg(int idx) const;
    float PrankTargetX(int idx) const;  // 最终落点偏移（真桌面同步用）
    float PrankTargetY(int idx) const;
    int   ItemGroup(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].group : -1; }
    bool  ItemPortal(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].portal : false; }
    void SetExplorerSort(int key, bool desc); // 跟随系统桌面排序：0 名称 1 大小 2 类型 3 日期
    void LayoutFences();
    void Draw(Renderer& r, int screenW, int screenH);

    int  Count() const { return (int)m_items.size(); }
    int  RealCount() const { int n = 0; for (const auto& it : m_items) if (!it.portal) ++n; return n; }
    int  HitTest(float px, float py, bool skipDragging = false) const;   // skipDragging：找投放目标时排除正在拖的图标
    int  HitVisualAt(float px, float py) const;   // 右键命中：只认图标本体+名称，不含格子空白留白
    int  FenceAt(float px, float py) const;        // 点在本框内（含标题、空白处）
    void TidyFence(int idx);                       // 只整理这一个框
    int  FenceTitleAt(float px, float py) const;   // 点在标题条上 → 可拖动整个框
    int  FenceCornerAt(float px, float py) const;  // 点右下角 → 可改大小
    int  FenceButtonAt(float px, float py) const;  // 标题条按钮：高 4 位 = 框索引，低 4 位 1=缩小 2=锁定；-1 无
    bool FenceLocked(int idx) const { return idx >= 0 && idx < (int)m_fences.size() && m_fences[idx].locked; }
    int  FenceCount() const { return (int)m_fences.size(); }
    // 标题条矩形（屏幕坐标）：给 Chrome 层设热区用，让"拖框 / 框上右键"的点击不再落到真桌面上
    void FenceTitleRect(int idx, RECT& out) const;
    void FenceRect(int idx, RECT& out) const;      // 整个框（含标题、内容区）
    // 这个框是不是"看得见"的：有图标或有手工尺寸（默认分类里没内容的框是隐形的，不能当投放目标）
    bool FenceVisible(int idx) const {
        if (idx < 0 || idx >= (int)m_fences.size()) return false;
        const IconFence& fn = m_fences[idx];
        return fn.w > 0.0f && (!fn.items.empty() || fn.custom);
    }
    // 外部（真桌面同步）用：按路径找图标、把它归入/移出某个框
    int  ItemIndexByPath(const std::wstring& p) const { return ItemByPath(p); }
    void SetItemFence(int idx, int fenceIdx, float px, float py);  // fenceIdx < 0：从框里拿出来，散放在 px,py
    bool FenceCollapsed(int idx) const { return idx >= 0 && idx < (int)m_fences.size() && m_fences[idx].collapsed; }
    int  FenceViewMode(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].viewMode : 0; }
    std::wstring FenceName(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].name : std::wstring(); }
    void ToggleFenceLock(int idx);
    void ToggleFenceCollapse(int idx);
    void SetFenceViewMode(int idx, int mode);
    int  FenceSortKey(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].sortKey : -1; }
    bool FenceSortDesc(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) && m_fences[idx].sortDesc; }
    void SetFenceSort(int idx, int key, int descMode);   // key -1=跟随系统；descMode 0=升序(同键再点切换) 1=显式切换升降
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
    void CancelDrag(bool relayout = true); // 取消拖拽：图标回到起拖前位置（relayout=false：单击/双击不触发任何重排）
    std::vector<std::wstring> DraggedPaths() const;   // 正在拖拽的真实桌面文件路径（门户项 / 系统命名空间项排除）
    std::vector<std::wstring> SelectedPaths() const;  // 当前选中的真实桌面文件路径（供 Ctrl+C/X 剪贴板用）
    void Launch(int idx);
    std::wstring ItemPath(int idx) const;
    std::wstring ItemName(int idx) const { return (idx >= 0 && idx < (int)m_items.size()) ? m_items[idx].name : std::wstring(); }
    void ShowItemMenu(int idx);            // 右键菜单：移动分类 / 打开
    void ShowShellMenu(int idx, HWND owner);   // 右键：系统原生文件菜单（多选时对整个选区生效）
    void ShowShellMenuAt(int idx, HWND owner, POINT screenPt);   // 键盘呼出右键菜单：在指定屏幕坐标弹出
    void ShowPropertiesSelected();         // Alt+Enter：打开选中项属性
    bool LabelHitAt(int idx, float px, float py) const;   // 点是否落在图标名称文字上（已选中图标单击名称 → 重命名）
    int  SelectedOrFocused() const;        // 当前键盘焦点项（焦点项被选中时），否则首个选中项
    void DetachIcon(int idx, float px, float py);   // 放到桌面上（不属于任何框）
    // ---- 桌面图标重命名（F2）：自绘桌面模式下由本程序完成文件改名
    bool ItemIsFolder(int idx) const { return idx >= 0 && idx < (int)m_items.size() && m_items[idx].isFolder; }
    bool ItemIsShortcut(int idx) const;                // .lnk 快捷方式（显示名不带 .lnk，改名时补回后缀）
    bool CanRenameItem(int idx) const;                 // 系统命名空间项（此电脑 / 回收站…）不可重命名
    bool RenameItem(int idx, const std::wstring& newName, std::wstring& errOut);   // 改名成功返回 true
    // 原桌面式重命名：输入框直接盖在图标名称文字上（文字所在矩形，图层坐标系）
    bool ItemLabelRect(int idx, RECT& out) const;
    void SetRenaming(int idx) { m_renamingIdx = idx; }   // 重命名期间跳过绘制该图标原标签，-1 恢复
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
    // ---- 键盘导航（对齐 Windows 原生桌面：方向键/Ctrl+A/Enter/首字母跳转/Shift 连选）
    int  KeyboardFocus() const { return m_keyFocus; }        // 当前键盘焦点项（-1 无）
    void SetKeyboardFocus(int idx) { m_keyFocus = idx; }      // 点击/选中时由 main 同步
    int  NavNext(int dir, bool shiftHeld);   // 方向键移动焦点：dir 0=左 1=右 2=上 3=下；shiftHeld=扩展选区
    int  NavEdge(bool end, bool shiftHeld);  // Home / End：跳到首个 / 最后一个可见图标
    void NavSelectAll();                      // Ctrl+A：按视觉顺序全选所有可见图标
    int  NavByInitial(wchar_t ch, bool shiftHeld);  // 首字母跳转：跳到名称拼音/字母首字母匹配的项
    int  NavRangeTo(int idx);                 // Shift+点击：从上一个锚点到 idx 的区间连选（按视觉顺序）
    void SetNavAnchor(int idx) { m_navAnchor = idx; }
    int  NavAnchor() const { return m_navAnchor; }
    int  NavOpenFocus();                      // Enter：打开当前键盘焦点/选中项（多选时打开全部选中项）
    int  DeleteSelected(bool permanent = false);   // 移到回收站（可撤销）；permanent=Shift+Delete 永久删除（带系统确认）
    bool DeleteAt(int idx, bool permanent = false);
    bool IsRecycleAt(float px, float py);       // 该位置是不是回收站（Dock 回收站 / 桌面回收站图标）
    bool IsRecycleItem(int idx) const;
    bool ItemIsNamespace(int idx) const;        // 此电脑 / 回收站 / 网络等 Shell 命名空间项（不是真实文件）
    bool NewDesktopItem(int kind);              // 0=文件夹 1=文本文档
    bool AddFenceAt(float px, float py);        // 在指定位置新建一个整理格子
    bool AddFenceRect(float x, float y, float w, float h);  // 按给定矩形新建整理框（自定义尺寸，手动调用）
    // ---- 文件夹门户（映射任意文件夹到桌面格子，实时同步内容，不改动源文件位置）
    bool AddPortalFence(const std::wstring& path, float px, float py);
    bool FenceIsPortal(int idx) const { return idx >= 0 && idx < (int)m_fences.size() && !m_fences[idx].portalPath.empty(); }
    std::wstring PortalPath(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].portalPath : std::wstring(); }
    std::wstring PortalView(int idx) const { return (idx >= 0 && idx < (int)m_fences.size()) ? m_fences[idx].portalView : std::wstring(); }
    bool PortalBack(int idx);
    void PortalOpenRoot(int idx) const;
    bool SetFencePortal(int idx, const std::wstring& path);   // 把已有格子变成文件夹门户（映射一个源文件夹）
    void ClearFencePortal(int idx);                            // 取消文件夹映射，恢复普通格子
    // ---- 真实文件夹抽屉（DeskBox 风格）：把整理框变成绑定真实文件夹的抽屉
    int  FenceMoveableFileCount(int idx) const;                  // 本格内可移入抽屉的普通文件数（不含子文件夹/门户项）
    bool CreateDrawer(int fenceIdx, const std::wstring& folderName, bool moveItems,
                      std::wstring& outDir, int& movedCount);    // 新建抽屉文件夹（文档\3A桌面抽屉），可选把本格文件复制校验后移入（原文件进回收站）
    bool ItemIsPortal(int idx) const { return idx >= 0 && idx < (int)m_items.size() && m_items[idx].portal; }
    // ---- 整理撤销（Ctrl+Z）：规则变更 / 整理框整理之前自动快照归属（仅内存，会话内有效）
    void PushUndo();
    bool UndoLast();
    bool CanUndo() const { return !m_undo.empty(); }
    // 规则命中预览（只读）：当前桌面项会被哪些规则、归入哪个目标格
    std::wstring PreviewRules() const;
    // ---- 自动归类规则
    bool AddRule(const std::wstring& target, const std::wstring& exts, const std::wstring& keywords,
                 long long minBytes, int maxAgeDays);
    int  RuleCount() const { return (int)m_rules.size(); }
    void ApplyRules();                              // 按规则重新归类未手工摆放的新图标
    const std::vector<AutoRule>& Rules() const { return m_rules; }
    bool SetRule(int idx, const AutoRule& r);       // 修改第 idx 条规则并立即重新匹配
    bool RemoveRule(int idx);                       // 删除第 idx 条规则（已归类的图标保持现状）
    bool MoveRule(int from, int to);                // 调整规则优先级（列表顺序即匹配优先级）
    bool WheelAt(float px, float py, int delta); // 鼠标滚轮在格子上滚动内容，返回是否已处理
    void SyncCheck();                           // 桌面文件变化时自动重新同步（主循环周期调用）
    void OnResize(int screenW, int screenH);
    void ArrangeLoose();                            // 桌面散放图标自动排列（列优先填空）
    void ReflowLoose();                             // 散放图标强制重排：全部收进空网格（绕开整理框），用于「整理」/ native 启动
    // 真桌面模式：剔除模型里 explorer 实际上没有的散放项（如 Win11 默认隐藏的「网络 / 用户文件夹」），
    // 它们占着 icons.ini 的 @new 坐标会在桌面留下空洞。返回是否删除了项（删后已紧凑回填 + 保存）。
    bool PruneGhostLoose(const std::vector<std::wstring>& liveNames);
    bool AutoLoose() const { return m_autoLoose; }
    void SetAutoLoose(bool on);                     // 开关：桌面图标自动排列
    // 镜像 Windows 桌面右键「查看 → 自动排列图标」：开启后每个格子 + 桌面散放图标都自动排序排齐
    void SetAutoArrange(bool on) { m_autoArrange = on; }
    bool AutoArrange() const { return m_autoArrange; }
    void AutoArrangeAll();                          // 立刻按当前排序键把所有格子与散放图标排齐
    int  Style() const { return m_style; }          // 0 栅栏收纳（Windows）  1 macOS 桌面
    void SetStyle(int s);
    void SetStartupStyle(int s) { m_style = (s == 1) ? 1 : 0; }   // 启动读配置前选定桌面配置档（不落盘）
    void ArrangeMacAll(bool useSaved = false);      // macOS 布局：贴右侧成列（useSaved 尽量沿用上次 macOS 位置）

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
    bool SearchBoxRect(RECT& out) const;            // 搜索框胶囊的屏幕矩形（给 Chrome 层热区用）
    void DrawSearchBox(Renderer& r, int screenW, int screenH);
    // 搜索框拖动：按住胶囊拖到任意位置（松手后写进 icons.ini，按屏幕比例保存）；轻点仍打开搜索窗
    bool SearchBoxDragActive() const { return m_sbDrag; }
    void BeginSearchBoxDrag(float px, float py);
    void MoveSearchBoxDrag(float px, float py);
    void EndSearchBoxDrag(bool commit);
    void ResetSearchBoxPos();                       // 复位回默认位置（顶部/底部居中）
    // 搜索框缩放：拖右边缘 / 下边缘 / 右下角改大小（写进 icons.ini）
    bool SearchBoxResizeHitTest(float px, float py, int* mode) const;   // 1 宽 / 2 高 / 3 右下角
    void BeginSearchBoxResize(float px, float py, int mode);
    bool SearchBoxResizeActive() const { return m_sbResize; }
    int  SearchBoxResizeMode() const { return m_sbResizeMode; }
    void MoveSearchBoxResize(float px, float py);
    void EndSearchBoxResize(bool commit);
    void NudgeSearchBoxSize(float dw, float dh);    // 菜单：搜索框放大 / 缩小
    // 搜索框内联输入：直接在桌面上的搜索框里打字（不走独立弹窗）
    bool SearchBoxFocused() const { return m_sbFocused; }
    void SetSearchBoxFocus(bool on);                // 聚焦 / 失焦（失焦清空已输入文字）
    void SearchBoxType(wchar_t ch);
    void SearchBoxBackspace();
    void SearchBoxPaste(const wchar_t* txt);
    std::wstring SearchBoxTakeQuery();              // 回车提交：取走文字并退出编辑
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
    bool LaunchpadLaunch(int viewIdx);        // 启动当前视图（热门 / 搜索结果）里的一项
    int  LaunchpadViewCount() const { return (int)m_lpView.size(); }

    // 新文件自动归类：本次刷新时桌面上新出现、icons.ini 里还没有记录、已按类型自动归入分类框的图标名
    int NewAutoCount() const { return (int)m_newAuto.size(); }
    std::wstring NewAutoName(int i) const { return (i >= 0 && i < (int)m_newAuto.size()) ? m_newAuto[i] : std::wstring(); }
    void ClearNewAuto() { m_newAuto.clear(); }
    int  LastSeen() const { return m_seen; }
    int  LastTextured() const { return m_textured; }
    void LoadMap(ID3D11Device* dev);       // 读取 icons.ini 的分类归属
    void SaveMap() const;

private:
    void EnsureGroups();
    int  GroupByName(const std::wstring& n) const;
    void AssignByType();
    void LoadRulesFromIni();
    void ScanPortals();
    void ClearPortalItems();
    static void ReleaseItem(DeskIcon& it);
    int  GroupByNameCreate(const std::wstring& n);
    void MoveItemToGroup(int idx, int group);
    std::wstring IniPath() const;
    void GetWorkArea(float& L, float& T, float& W, float& H) const;
    // 内容区上下留白：native 用固定格网留白，非 native 沿用 m_pad 推出的旧值
    float CellTopGap() const { return m_native ? kFenceGridTopGap : (float)m_pad * 0.5f; }
    float CellBotGap() const { return m_native ? kFenceGridBotGap : (float)m_pad * 0.5f + 4.0f; }
    // 桌面散放格网：起点与行列数（native 时对齐 explorer 吸附格网）
    void LooseGrid(float L, float T, float W, float H, float& baseX, float& baseY, int& cols, int& rows) const;
    void PlaceLooseAt(int idx, float px, float py, bool allowSwap = false);   // 散放图标吸附到最近的格子（落在别的散放图标上时交换位置）
    void AppendNewLoose();                            // 新出现的散放图标追加到桌面图标最后一个位置（不挪已有图标）
    void DrawMacIcons(Renderer& r);                   // macOS 风格图标（大图标 + 居中名字，无框）
    void DrawMarqueeOverlay(Renderer& r);
    void PrankCur(int idx, float& dx, float& dy, float& rot) const;
    void DrawPrankOverlay(Renderer& r);               // 被捣蛋的图标：脱离格子裁剪，带旋转画在最上层
    bool m_prankRestoring = false;
    long long m_prankRestoreEnd = 0;
    std::vector<int> BuildNavOrder() const;   // 可见图标的视觉顺序（按行 band→x 排序），供键盘导航用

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
    int m_cellW = 76, m_cellH = 90;      // 紧凑格子：48px 图标 + 两行标签，横向/纵向都收紧（旧 104×104 太松散）
    int m_gridOX = 0, m_gridOY = 0;      // explorer 图标吸附格网原点（对格距的余数，实测本机 (14,2)）
    bool m_gridValid = false;            // 是否已从 explorer 实测到格网（未实测前按 0 原点、不吸附框）
    int m_gridVer = 0;                   // 0/1 = 旧 76×101；2 = RDI 104×104；3 = explorer 格网；4 = 自绘紧凑格网 76×90
    int m_savedGridW = 0, m_savedGridH = 0;   // 上次存盘时的格网间距（@grid|3|w|h），用来发现 DPI/任务栏变化导致的间距改变
    int m_perRow = 4;
    // 对标腾讯桌面整理：框允许贴到屏幕最右/最上（留 4px 边），不再强制内缩 18/16
    int m_pad = 24, m_titleH = 32, m_gap = 14, m_marginX = 24, m_marginY = 14;
    int m_seen = 0, m_textured = 0;
    int m_texCursor = 0;           // 增量提取进度（已处理的图标数）
    std::vector<int> m_order;      // 栅栏叠放顺序（最后画的在最上）
    float m_workL = 0, m_workT = 0, m_workW = 0, m_workH = 0;   // 可用桌面区（不含任务栏）

    int   m_dragFence = -1;
    int   m_dragMode  = 0;        // 1 移动  2 改大小
    float m_grabDX = 0, m_grabDY = 0;
    bool  m_autoLoose = true;     // 桌面散放图标是否自动整齐排列
    bool  m_autoArrange = false;  // Windows「自动排列图标」镜像：每个格子/散放图标都自动排序排齐
    bool  m_appendNewLayout = false;   // 同步刷新时：新图标只追加到末尾，不重排已有布局
    bool  m_dropLayout = false;        // EndDrag 摆放落点：本次 LayoutFences 不把刚拖的散放图标自动重排回去
    bool  m_layoutDirty = false;       // 布局变化待同步真桌面（native Tidy）
    bool  m_native = false;       // 桌面分层：图标交还 explorer，本类只画栅栏
    bool  m_iconsHidden = false;  // 隐藏桌面图标：隐藏期间不画栅栏与图标（保留 Dock / 搜索框 / 菜单栏）
    int   m_dropHi = -1;           // 拖动投放高亮：光标下的格子索引（-1 无）
    bool  m_hidden = false;       // Draw() 用的简化标志（与 m_iconsHidden 同步）
    bool  m_tidyOn = true;        // 桌面整理功能开关（false = 本类不绘制、不命中）
    int   m_sortKey = -1;         // 跟随系统桌面的排序字段（-1=默认按名称）
    bool  m_sortDesc = false;
    float m_hoverX = 0, m_hoverY = 0;   // 最近一次鼠标位置（新建格子定位用）
    bool  m_mqActive = false;      // 框选中
    bool  m_mqAdd = false;
    float m_mqX0 = 0, m_mqY0 = 0, m_mqX1 = 0, m_mqY1 = 0;
    int   m_keyFocus = -1;         // 键盘导航焦点项
    int   m_navAnchor = -1;        // Shift 连选锚点（上一次点击/导航的起点）
    int   m_renamingIdx = -1;      // 正在原地重命名的图标（跳过绘制原标签，由输入框盖住文字位置）
    unsigned long long m_deskSig = 0;   // 桌面目录签名（检测桌面文件变化）
    unsigned long long m_pendingSig = 0;   // 稳定签名防抖：复制大文件时签名连续变化不刷新
    DWORD m_pendingSigTick = 0;            // 待确认签名首次出现时刻
    std::vector<std::wstring> m_newAuto;   // 新文件自动归类：待摆进框的新图标名
    std::set<std::wstring> m_ghostNames;   // 真桌面模式下已确认 explorer 不显示的 Shell 项（如网络/用户文件夹），刷新时跳过，避免反复补回占位
    std::vector<AutoRule> m_rules;         // 用户自动归类规则（icons.ini @rule）
    int   m_roll = -1;             // 悬停临时展开的折叠框（-1 无）
    float m_guideX = -1.0f, m_guideY = -1.0f;   // 拖动/缩放框时的对齐参考线（<0 无）
    struct UndoItem { std::wstring path; int group; bool manual; };
    std::vector<std::vector<UndoItem>> m_undo;  // 整理撤销栈（最多 20 步）
    unsigned long long CalcDeskSig();
    bool  m_searchBox = true;     // 桌面右下角搜索框
    int   m_style = 0;            // 0 栅栏收纳  1 macOS 桌面
    // 两套模式各自保存图标位置：Windows 栅栏/散放布局与 macOS 右侧成列互不覆盖
    mutable std::map<std::wstring, std::pair<float, float>> m_winSavedPos;
    mutable std::map<std::wstring, std::pair<float, float>> m_macSavedPos;
    int   m_macGridVer = 0;       // macOS 图标格距版本（>=2 才沿用旧 @macpos；旧版过挤的坐标自动重排）
    void CaptureWinPositions();
    void RestoreWinPositions();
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
    TextLayer m_sbQueryText;   // 桌面搜索框内联输入的文字
    std::wstring m_sbQuery;    // 搜索框里当前输入的内容
    bool  m_sbFocused = false; // 搜索框是否处于编辑状态
    bool  m_sbQueryDirty = false;
    void  RebuildLaunchpadView();
    float SearchBoxX(int screenW) const;
    float SearchBoxY(int screenH) const;
    float SearchBoxW(int screenW) const;
    float SearchBoxH() const;
    bool  m_sbPosSet = false;      // 用户拖过搜索框（自定义位置生效）
    float m_sbX = 0.0f, m_sbY = 0.0f;   // 搜索框胶囊左上角（像素）
    bool  m_sbDrag = false;        // 正在拖动
    float m_sbDragOffX = 0.0f, m_sbDragOffY = 0.0f;   // 按住点相对胶囊左上角的偏移
    bool  m_sbBackSet = false;     // 拖动开始前的状态（轻点还原用）
    float m_sbBackX = 0.0f, m_sbBackY = 0.0f;
    // 搜索框尺寸（0 = 默认 256x42）与缩放状态
    float m_sbW = 0.0f, m_sbH = 0.0f;
    bool  m_sbResize = false;
    int   m_sbResizeMode = 0;      // 1 宽 / 2 高 / 3 右下角
    float m_sbResizeStartW = 0.0f, m_sbResizeStartH = 0.0f;
    float m_sbResizeStartX = 0.0f, m_sbResizeStartY = 0.0f;
    float m_sbResizeStartPx = 0.0f, m_sbResizeStartPy = 0.0f;
    float m_sbResizeBackW = 0.0f, m_sbResizeBackH = 0.0f;
};
