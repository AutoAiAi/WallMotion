// navbrowser.h —— 网址导航内嵌浏览器（基于系统自带 Edge WebView2）
#pragma once
#include <windows.h>
#include <string>

namespace navbrowser {

// 发送给 owner 窗口的消息：内置浏览器已关闭（wParam=1 表示 WebView2 初始化失败已回退系统浏览器）
const UINT kMsgClosed = WM_APP + 8;

// 打开内嵌浏览器覆盖在 owner 的 (x,y,w,h) 区域上；返回 false 表示本机无 WebView2 运行时
bool Open(HWND owner, bool docked, int x, int y, int w, int h, const std::wstring& url, const std::wstring& userDataDir);
void Close();
bool IsOpen();
void SetRect(int x, int y, int w, int h);
void SetDocked(bool docked);
void Shutdown();

} // namespace navbrowser