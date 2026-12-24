// components.h —— 内置屏幕录像启动（已直接集成进主程序，无需单独下载）
#pragma once
#include <windows.h>
#include <string>

namespace components {

// 打开屏幕录像：以 `--recorder` 参数启动主程序自身（录像功能集成在同一 exe 内）；
// saveDir 非空时把保存目录传给录像界面
void OpenScreenRecorder(HWND owner, const std::wstring& saveDir);

// 小组件工具：卸载插件（已安装软件扫描 / 搜索 / 卸载 / 清理登记）
void OpenUninstaller(HWND owner);

// 小组件工具：驱动安装（设备驱动扫描 / Windows Update 驱动更新 / 本地 inf 安装）
void OpenDriverInstaller(HWND owner);

// 小组件工具：定时关机（延时或指定时刻自动关机 / 取消定时）
void OpenShutdownScheduler(HWND owner);

} // namespace components