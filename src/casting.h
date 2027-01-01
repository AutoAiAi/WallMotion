// casting.h —— 电脑工具：3A播控台（媒体播控台，支持导入图片/视频/PPT 并在本机与投屏端播出）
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
