// casting.h —— 电脑工具：3A屏幕投屏（局域网实时投屏，发送端可选屏幕 / 窗口 / 区域，接收端只显示所投内容）
#pragma once
#include <windows.h>

namespace casting {

// 内嵌模式：把投屏控制窗口嵌入主界面电脑工具页内容区
void ShowEmbedded(HWND owner, const RECT& screenRect);
void HideEmbedded();

// 独立工具进程：--tool-cast
int RunStandalone();

// 接收端全屏查看窗口：--cast-viewer "<ip>" <port>
int RunViewerFromCommandLine();

} // namespace casting
