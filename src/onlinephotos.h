// onlinephotos.h —— 自动壁纸的联网美图来源（必应每日壁纸，后台下载并缓存）
#pragma once
#include <string>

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

} // namespace onlinephotos
