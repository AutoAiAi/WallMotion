#pragma once
#include <windows.h>
#include <string>
#include <vector>

// 本地文件搜索：后台索引常用位置，前台一个搜索窗（独立线程，不阻塞壁纸渲染）
namespace dwsearch {

struct Entry {
    std::wstring name;
    std::wstring path;
    bool  isDir = false;
    bool  onDesktop = false;
    int   cat = 8;          // 0所有 1桌面 2文档 3程序 4图片 5音视频 6压缩 7文件夹 8其他
};

void EnsureIndex();                       // 启动后台索引（有缓存直接加载，没有才全盘扫）
void RebuildIndex();                      // 丢弃缓存重新全盘扫描（F5）
bool IndexReady();
bool IndexBusy();                          // 正在建立索引
int  ScannedCount();                       // 已扫描条目数（状态栏显示）
int  IndexCount();

// filter: 0 全部 · 1 桌面 · 2 文档 · 3 程序 · 4 图片 · 5 音视频 · 6 压缩 · 7 文件夹 · 8 其他
std::vector<Entry> Query(const std::wstring& q, int filter, int maxN);

void OpenWindow(HINSTANCE inst, const wchar_t* initial);   // 打开/聚焦搜索窗

} // namespace dwsearch
