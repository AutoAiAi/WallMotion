// navbrowser.h —— 网址导航内嵌浏览器（基于系统自带 Edge WebView2）
#pragma once
#include <windows.h>
#include <string>

namespace navbrowser {

// 发送给 owner 窗口的消息：内置浏览器已关闭（wParam=1 表示 WebView2 初始化失败已回退系统浏览器）
const UINT kMsgClosed = WM_APP + 8;

// 打开内嵌浏览器覆盖在 owner 的 (x,y,w,h) 区域上；startMaximized=true 时直接以最大化打开
bool Open(HWND owner, bool docked, int x, int y, int w, int h, const std::wstring& url, const std::wstring& userDataDir,
          bool startMaximized = false);
// 注册最大化状态变化回调：用户点最大化/还原按钮时触发（用于记住选择，下次打开沿用）
void SetMaximizeCallback(void (*cb)(bool maximized));
void Close();
bool IsOpen();
void SetRect(int x, int y, int w, int h);
void SetDocked(bool docked);
void Shutdown();

} // namespace navbrowser