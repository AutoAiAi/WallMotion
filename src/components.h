// components.h —— 内置屏幕录像启动（已直接集成进主程序，无需单独下载）
#pragma once
#include <windows.h>
#include <string>

namespace components {

// 打开屏幕录像：以 `--recorder` 参数启动主程序自身（录像功能集成在同一 exe 内）；
// saveDir 非空时把保存目录传给录像界面
void OpenScreenRecorder(HWND owner, const std::wstring& saveDir);

// 小组件工具：软件卸载（已安装软件扫描 / 搜索 / 卸载 / 清理登记）
void OpenUninstaller(HWND owner);

// 小组件工具：驱动安装（设备驱动扫描 / Windows Update 驱动更新 / 本地 inf 安装）
void OpenDriverInstaller(HWND owner);

// 小组件工具：定时关机（延时或指定时刻自动关机 / 取消定时）
void OpenShutdownScheduler(HWND owner);

// 电脑工具（内嵌模式）：把工具窗口嵌入到指定屏幕区域，tool = 0 软件卸载 / 1 驱动安装 / 2 定时关机
// owner 传主界面 Chrome 窗口句柄，嵌入窗口作为其 owned window 显示在面板内容区，不显示标题栏和任务栏按钮
void ShowEmbeddedTool(HWND owner, int tool, const RECT& screenRect);
void HideEmbeddedTools();

// 电脑工具独立进程：以 `--tool-<name>` 启动主程序自身的独立实例（软件卸载 / 驱动安装 / 定时关机）
bool LaunchToolProcess(const wchar_t* tool);
int RunStandaloneTool(const std::wstring& tool);

// 为电脑工具创建专属桌面快捷方式：tool = 0 新建便签 / 1 截图 / 2 屏幕录像 / 3 软件卸载 / 4 驱动安装 / 5 定时关机 / 6 保险箱
// 每个工具使用独立的快捷方式名称（3A+工具名）与专属图标
bool CreateToolDesktopShortcut(int tool);

// 在电脑工具子窗口内附加自绘「发送到桌面快捷方式」按钮；anchorRight/anchorBottom 决定定位锚点
// mx/my 为距右/底边或左/顶边的边距。父窗口 WM_SIZE 时调用 LayoutToolShortcutButton 保持贴边。
HWND AttachToolShortcutButton(HWND parent, int tool, bool anchorRight, int mx, bool anchorBottom, int my,
                              int w = 168, int h = 30);
void LayoutToolShortcutButton(HWND parent);

// 标题栏统一「发送到桌面」胶囊按钮：各工具窗口过程开头调用；命中时返回 true 并由 out 返回结果
bool CaptionShortcutProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, int tool, LRESULT& out);

// 提权隐藏执行的内部辅助入口：主程序以 `--elev-run <退出结果文件> <exe> [args...]` 启动自身后调用，
// 用 CREATE_NO_WINDOW 运行控制台程序（PowerShell / cmd / pnputil）并把退出码写入结果文件，全程不显示黑色控制台窗口
int RunElevatedHelper(const std::wstring& cmdLine);

} // namespace components