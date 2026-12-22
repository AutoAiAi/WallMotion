// config.h —— 极简 ini 配置读写（纯 ASCII key=value）
#pragma once
#include <string>

struct Config {
    // 只有一种运行模式：覆盖层（铺满桌面、点击穿透、压在桌面之上所有应用之下）
    int   scene       = 0;      // 当前壁纸：0=海底世界 1=星云磁场 2=视频 3=图片 4=极光雪原 5=樱色黄昏 6=赛博霓虹 7=萤火森林 8=本机壁纸
    std::string video;          // 视频壁纸文件路径（UTF-8）
    std::string image;          // 图片壁纸文件路径（UTF-8）
    std::string autoPhoto;      // 自动壁纸：当前显示的在线美图路径（UTF-8）
    int   palette     = 0;      // 配色索引
    float density     = 1.0f;   // 粒子密度系数 0.25 ~ 2.5
    float fade        = 0.945f; // 拖尾衰减，越接近 1 轨迹越长
    float flow        = 1.0f;   // 流场强度
    float pull        = 1.0f;   // 鼠标吸引强度
    bool  showHud     = true;
    bool  autoQuality = true;   // 帧率不足时自动降粒子密度
    bool  autoWallpaper = false; // 自动壁纸：每 30 秒自动切换一张联网精选美图（离线回退内置壁纸）
    int   fps         = 30;      // 壁纸目标帧率（24/30/60），只在桌面可见时才按这个跑
    int   bgScale     = 2;       // 程序化背景按 1/N 分辨率渲染再放大（1=全分辨率最高画质，2=默认半分辨率）
    bool  nativeDesk  = false;   // 桌面分层：壁纸压到真图标之下，图标交还 explorer，自己只画栅栏/装饰
    bool  rdiOrganizer = true;   // 桌面整理交给 Rust Desktop Icons（同目录 rust-desktop-icons.exe）；找不到时回退内置整理
};

std::wstring ExeDir();
// 用户配置目录：%LOCALAPPDATA%\3A Wall Motion\config
// 配置放这里而不是 exe 同目录——升级 / 换版本 / 重新下载 exe 到别的目录时，已经设置好的
// 桌面模式、壁纸、图标布局、macbar 开关都保留，不用每次重新设置。
std::wstring UserCfgFile(const wchar_t* name);   // 返回配置目录下文件；首次自动从 exe 同目录迁移旧文件
std::wstring JoinPath(const std::wstring& dir, const std::wstring& name);
std::wstring Utf8ToWide(const std::string& s);
std::string  WideToUtf8(const std::wstring& s);

bool LoadConfig(const std::wstring& path, Config& c);
void SaveConfig(const std::wstring& path, const Config& c);