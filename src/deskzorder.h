#pragma once
#include <windows.h>

// 常驻桌面窗口（小组件 / 网址导航）的桌面层 z 序锚点：
// 目标层级是「桌面壳/壁纸之上、普通应用窗口之下」。不再盲目用 HWND_BOTTOM ——
// 在 Win10 上 HWND_BOTTOM 会沉到 Progman 下面导致窗口被桌面盖住（点击/刷新后像隐藏、重启）。
// 返回值可直接传给 SetWindowPos 的 hwndInsertAfter；返回窗口自身表示当前已在正确层级、无需调整。
HWND DesktopLayerAnchor(HWND h);

// 把窗口放回桌面层（保留位置和大小，不激活）。适合创建后、点击激活后、桌面刷新/自愈后调用。
void PlaceDesktopLayerWindow(HWND h);