#pragma once
#include <windows.h>

// 常驻桌面窗口（小组件 / 网址导航）的桌面层 z 序锚点：
// 目标层级是「桌面壳/壁纸之上、普通应用窗口之下」。不再盲目用 HWND_BOTTOM ——
// 在 Win10 上 HWND_BOTTOM 会沉到 Progman 下面导致窗口被桌面盖住（点击/刷新后像隐藏、重启）。
// 返回值可直接传给 SetWindowPos 的 hwndInsertAfter；返回窗口自身表示当前已在正确层级、无需调整。
HWND DesktopLayerAnchor(HWND h);

// 把窗口放回桌面层（保留位置和大小，不激活）。适合创建后、点击激活后、桌面刷新/自愈后调用。
void PlaceDesktopLayerWindow(HWND h);

// 把窗口抬到桌面层最上方：盖在其他桌面小组件/壁纸/导航之上，但仍低于普通应用窗口（不抢前台）。
// 用于双击展开后的详情面板（展开后必须在所有桌面小组件上层）。
void RaiseDesktopLayerWindow(HWND h);

// 是否正在执行 RaiseDesktopLayerWindow 的置顶排序（小组件窗口的 WM_WINDOWPOSCHANGING 守卫据此放行）
bool DesktopLayerRaiseActive();