// components.h —— 内置屏幕录像启动（已直接集成进主程序，无需单独下载）
#pragma once
#include <windows.h>
#include <string>

namespace components {

// 打开屏幕录像：以 `--recorder` 参数启动主程序自身（录像功能集成在同一 exe 内）；
// saveDir 非空时把保存目录传给录像界面
void OpenScreenRecorder(HWND owner, const std::wstring& saveDir);

} // namespace components