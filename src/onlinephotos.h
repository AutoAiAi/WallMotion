// onlinephotos.h —— 自动壁纸的联网美图来源（必应每日壁纸，后台下载并缓存）
#pragma once
#include <string>
#include <vector>

namespace onlinephotos {

// 初始化：设置缓存目录（exe 同目录 online_cache），读取上次索引
void Init(const std::wstring& cacheDir);

// 触发后台抓取列表 + 下载缺失的图片（不会阻塞调用方）。
// force=false 时：刚失败过（60 秒内）或缓存齐全且 6 小时内成功过会直接跳过。
void Prefetch(bool force = false);

bool IsFetching();
bool RecentFailure();          // 最近一次抓取失败且仍在冷却期内（可立即回退内置壁纸）
int  ReadyCount();             // 缓存中已存在、可立即显示的图片数量

// 轮换取下一张已就绪、且不同于 currentPath 的在线图片
bool NextReady(const std::wstring& currentPath, std::wstring& outPath);

// 路径是否位于在线缓存目录
bool IsOnlinePath(const std::wstring& path);
// 取在线图片的中文标题（如「黑森林中的璀璨灯火」），没有则返回空
std::wstring TitleFor(const std::wstring& path);

// ---------------------------------------------------------------- 在线壁纸库（壁纸选择器用）
// 从必应每日壁纸历史（idx=0..7 去重，最多 15 张）抓取列表并后台下载缩略图到 online_cache\thumbs\
// 缩略图 URL 用必应图片服务的 &w=480&h=270 缩放参数，每张约 20~30KB
struct GalleryItem {
    std::wstring file;       // 缓存文件名（如 bing_OHR.Hamnoy_zh-CN.jpg）
    std::wstring title;      // 中文标题（可能为空）
    bool cached = false;     // 原图（online_cache\file）已下载
    bool thumb  = false;     // 缩略图（online_cache\thumbs\file）已下载
};

void GalleryPrefetch(bool force = false);        // 后台抓历史列表 + 下载缩略图（不阻塞）
bool GalleryFetching();                          // 是否正在抓取 / 下载缩略图
bool GalleryFailed();                            // 最近一次抓取失败且当前空闲
std::vector<GalleryItem> GalleryList();          // 当前列表快照（含实时下载状态）
std::wstring GalleryDir();                       // 在线缓存目录
std::wstring ThumbPathFor(const std::wstring& file);   // 缩略图完整路径

void RequestGalleryFull(const std::wstring& file);     // 后台下载原图（按需“下载更多壁纸”）
bool GalleryDownloading();                             // 原图下载中
bool TakeGalleryDownloaded(std::wstring& outPath);     // 取回刚下载好的原图路径（取走即清空）

} // namespace onlinephotos
