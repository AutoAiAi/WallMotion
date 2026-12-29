// overlay.h —— Chrome 层：桌面之上的一层叠加窗口（置顶/桌面级、点击穿透、预乘 alpha）
//
// 架构（见 docs/桌面架构改造方案.md）：
//   壁纸层（挂进 WorkerW，真图标之下） → 真桌面图标 → Chrome 层（本文件）
// Dock / 菜单栏 / 桌面搜索框 / 启动台这些"桌面之上"的 UI 都画在这里，
// 除热区外的点击靠 WM_NCHITTEST 返回 HTTRANSPARENT 原样穿透给真桌面。
#pragma once
#include <windows.h>

class Renderer;

// 主程序里注册的自定义 OLE 拖放目标（支持 CF_HDROP + Shell IDList Array / 回收站还原）
bool WallDropTargetRegister(HWND h, bool acceptDefault);
void WallDropTargetSetAccept(HWND h, bool on);

namespace chrome {

bool Init(HINSTANCE inst, Renderer* r, int screenW, int screenH);
void Shutdown();
void Resize(int screenW, int screenH);
void SetVisible(bool on);
bool Visible();
HWND Hwnd();
void ReapplyZOrder();      // explorer 重启换了图标宿主后，把 Chrome 层重新贴回它下面
void SetFloating(bool on); // 弹窗打开时抬到普通窗口最前（不置顶），关闭后回桌面层

// 热区：鼠标落在这些矩形里才由 Chrome 层接收，其余一律穿透给真桌面。
// 每帧由主循环喂进来（Dock 面板、菜单栏、搜索框胶囊、启动台），喂完必须调 CommitHotRects()：
// 它把热区并集设成窗口区域（SetWindowRgn），区域外不参与命中测试 → 跨进程也能真正穿透。
void SetHotRect(const RECT& r, bool on);
// 热区里要挖掉的“洞”：这些矩形不归 Chrome 层接收（例如盖在桌面上的小组件/便签/网址导航窗口）
void SetHotExcludeRect(const RECT& r);
void ClearHotRects();
void CommitHotRects();
bool HitTest(int x, int y);

// 自检：画一个半透明胶囊，用来验证"透明合成 + 不挡桌面"这条链路
void SetTestBadge(bool on) ;
bool TestBadge();
// 每帧往 Chrome 层画内容（Dock / 菜单栏 / 搜索框 / 启动台）
typedef void (*DrawHook)(Renderer& r, int screenW, int screenH);
void SetDrawHook(DrawHook h);

// 文件拖入桌面：关闭壁纸后桌面由 Chrome 透明层整屏接管，资源管理器拖放的落点在本层，
// 由主程序注入的钩子按与壁纸窗口相同的逻辑处理（桌面目录 / 整理框 / 图标 / 回收站）。
typedef void (*DropHook)(HWND hwnd, HDROP hd);
void SetDropHook(DropHook h);
// 是否接受文件拖放：只在 Chrome 层代表桌面本身时开启，弹窗 / 启动台 / 交互壁纸等叠层状态不接收
void SetDropAccept(bool on);
void Draw(Renderer& r, int screenW, int screenH, float time);

} // namespace chrome
