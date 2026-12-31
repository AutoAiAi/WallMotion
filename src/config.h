// config.h —— 极简 ini 配置读写（纯 ASCII key=value）
#pragma once
#include <string>

struct Config {
    // 只有一种运行模式：覆盖层（铺满桌面、点击穿透、压在桌面之上所有应用之下）
    int   scene       = 0;      // 当前壁纸：0=海底世界 1=星云磁场 2=视频 3=图片 4=极光雪原 5=樱色黄昏 6=赛博霓虹 7=萤火森林 8=本机壁纸
    std::string video;          // 视频壁纸文件路径（UTF-8）
    std::string image;          // 图片壁纸文件路径（UTF-8）
std::string interactive;    // 交互壁纸入口 HTML 路径（UTF-8，scene=11）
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
    bool  nativeDesk  = false;   // true = 真桌面（图标交还 explorer）；默认 false = RDI 架构：隐藏 explorer 图标，自绘图标/缩略图/排版
    bool  rdiOverlay  = true;    // 新配置标记：已迁移到 RDI 自绘桌面，避免旧 native_desktop=1 把默认覆盖回真桌面
    // 壁纸 Logo（显示在壁纸上的文字 / 图片标记；文字和图片可单独或同时设置，全空 = 不显示）
    std::string logoText;        // Logo 文字（UTF-8）
    std::string logoImage;       // Logo 图片路径（UTF-8，建议 PNG 透明底）
    int   logoPos     = 8;       // 九宫格位置：0 左上 1 上中 2 右上 3 左中 4 居中 5 右中 6 左下 7 下中 8 右下
    int   logoSize    = 100;     // Logo 大小百分比 50 ~ 200
    float logoX       = -1.0f;   // 手动摆放：Logo 中心在屏幕上的归一化坐标 0~1；<0 = 使用九宫格 logoPos
    float logoY       = -1.0f;
    // 截图保存位置（空 = 默认 图片\Screenshots）
    std::string shotDir;
    // 功能开关：每个功能独立，开启才激活，关闭即停用（托盘「功能开关」）
    bool  featWallpaper = true;   // 壁纸
    bool  featTransfer  = true;   // 文件互传
    bool  featTidy      = true;   // 桌面整理
    bool  featPet       = true;   // 桌面宠物
    bool  featWidgets   = true;   // 小组件
    bool  featNav       = true;   // 网址导航
    int   widgetsMask   = 0x1F;   // 小组件功能关闭前各小组件的开启状态（位图）
    int   lang          = 0;      // 界面语言：0 = 简体中文，1 = English（导航推荐站点同步切换）
};

// 全局界面语言（0 中文 / 1 English）：主程序读入配置后设置，各模块用 UiIsEN()/Tr() 取当前语言文案
extern volatile int g_uiLang;
inline bool UiIsEN() { return g_uiLang == 1; }
inline const wchar_t* Tr(const wchar_t* zh, const wchar_t* en) { return g_uiLang == 1 ? en : zh; }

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
