// kantu.h —— 「全能看图王」(ApexPix) 下载提示与内置多线路加速下载
#pragma once
#include <string>

namespace kantu {

// 弹出下载提示窗（独立窗口线程，不阻塞调用方；可在任意线程调用）。
// path：打不开的图片路径（用于在提示窗里显示文件名）。
void ShowPrompt(const std::wstring& path);

}  // namespace kantu
