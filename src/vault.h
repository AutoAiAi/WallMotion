// vault.h —— 电脑工具：保险箱（文件 / 文件夹 AES-256 加密，生成 .wmlock 保险箱文件）
#pragma once
#include <windows.h>

namespace vault {

// 独立窗口打开（--tool-vault 或非内嵌模式）
void Open(HWND owner);
// 嵌入电脑工具面板右侧内容区
void ShowEmbedded(HWND owner, const RECT& screenRect);
void HideEmbedded();
// 独立进程入口：创建窗口并跑消息循环
int RunStandalone();

} // namespace vault