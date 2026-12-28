// macbar.h —— macOS 风格顶部菜单栏（置顶小窗口：苹果标 / 访达 / 显示 / 启动台 + 日期时间）
#pragma once
#include <windows.h>
#include <string>

namespace macbar {

enum Action {
    ACTION_NONE = 0,
    ACTION_MENU = 1,        // 打开托盘菜单（相当于应用菜单）
    ACTION_LAUNCHPAD = 2,   // 打开 Launchpad
    ACTION_QUIT = 10,       // 退出程序
    ACTION_HELP = 11,       // 帮助
    ACTION_SEARCH = 12,     // 本地搜索（聚焦）
    ACTION_RESCAN = 13,     // 重新扫描桌面图标
    ACTION_TIDY = 14,       // 整理桌面
    ACTION_TOGGLE_DOCK = 15,// 显示/隐藏 Dock
    ACTION_WALLPAPER = 16,  // 更换壁纸（弹出壁纸选择菜单）
    ACTION_ABOUT = 17,      // 关于（软件更新 / 官网 / 交流群）
};

typedef void (*Callback)(int action);

bool Init(HINSTANCE inst, Callback cb);     // 创建菜单栏窗口（默认按上次保存的开关决定是否显示）
void Shutdown();                            // 销毁窗口并恢复 Windows 任务栏
void SetVisible(bool on);
bool Visible();
bool PersistedVisible();                    // 启动早期读 macbar.ini 判断上次是否为 macOS 桌面
void Refresh();                             // 屏幕尺寸变化后重新贴合顶部
void SetTaskbarAutoHide(bool on);           // 自动隐藏 / 恢复 Windows 任务栏
bool TaskbarHidden();                       // 当前是否把 Windows 任务栏藏起来了
bool HideTaskbarOn();                       // 用户的偏好：是否「隐藏 Windows 任务栏」
bool TrayIconsOn();                         // 菜单栏右上角是否显示「通知区（运行中软件）」图标
void SetTrayIconsOn(bool on);                // 默认开；改了会写 macbar.ini 并立即重画
int  WorkAreaTop();                         // 当前系统工作区顶部（诊断用：菜单栏开着时应为 24）
int  NudgedCount();                         // 启动后修正过多少个「原本盖住菜单栏」的最大化窗口（诊断用）
void ShotNextPaint(const wchar_t* path);    // 调试：下一次重画时把菜单栏存成 BMP（自检 UI 用）
int  TrayCount();                           // 当前菜单栏上有几个「通知区」图标（诊断用）
std::wstring TrayDebugList();               // 诊断：当前识别到的程序（exe 列表）
void ForceForeground(HWND h);               // 把一个已在运行的程序窗口叫到最前（Dock/图标共用）

} // namespace macbar
