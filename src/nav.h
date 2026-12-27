// nav.h —— 桌面「导航」：全屏毛玻璃网址导航页（托盘菜单「小组件」下方「导航」打开）
#pragma once

#include <windows.h>
#include <string>

namespace nav {

// 主线程调用：注册窗口类、初始化 GDI+、读取自定义快捷方式 nav.ini
void Init(HINSTANCE inst, const std::wstring& cfgDir);
void Shutdown();

void Toggle();          // 打开 / 关闭导航页
void Open();
void Close();
bool IsOpen();
bool IsPinned();        // 是否已固定（固定后常驻桌面且不置顶；启动时不自动弹出）
void EnsureLayer();     // 桌面刷新/点击后把固定的导航面板拉回桌面层（桌面壳之上、普通窗口之下）
void SetModalOpen(bool modal);  // 桌面弹窗打开/关闭时隐藏或恢复桌面搜索框
void OnLanguageChanged();       // 主程序切换界面语言（中文 / English）：切换推荐站点、搜索引擎与文案

} // namespace nav