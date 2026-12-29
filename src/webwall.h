// webwall.h —— 交互壁纸：用 WebView2 在桌面壁纸层运行本地 HTML / Wallpaper Engine Web 工程
#pragma once
#include <windows.h>
#include <string>

class Scene;

namespace webwall {

// 解析用户选择的文件：支持 .html/.htm，或包含 project.json / index.html 的目录，
// 也支持直接选择 Wallpaper Engine 工程里的 project.json（读取其中的 file 字段）。
bool ResolveEntry(const std::wstring& path, std::wstring& htmlOut, std::wstring* errOut = nullptr);

// 创建/复用 WebView2 并加载交互壁纸（htmlOut 必须是 ResolveEntry 的结果）
bool Show(const std::wstring& htmlPath, int screenW, int screenH);
void Hide();
bool IsActive();
bool IsReady();
bool HasError();

// 让交互壁纸窗口紧贴在 Chrome 透明层正下方并铺满屏幕
void KeepBelowChrome(HWND chromeHwnd);
void Resize(int screenW, int screenH);

// 主循环喂入鼠标状态：坐标是屏幕物理像素；overInteractive 为 false 时只同步位置不派发点击
void PumpMouse(float x, float y, bool down, bool clicked, bool overInteractive);
void Wheel(int delta);

void Shutdown();
Scene* CreatePlaceholderScene();

} // namespace webwall