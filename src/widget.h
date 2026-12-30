// widget.h —— 桌面小组件（天气 / 日历 / 换算器 / 待办 / 截图 / 倒计时 / 网址导航）
// 由主程序托盘菜单「桌面宠物 ▸」下方的「小组件 ▸」分类开关；每个小组件是一个独立的无边框桌面弹窗。
// 天气 / 日历 / 换算器 / 待办 / 倒计时 / 网址导航 采用「小 / 中 / 大 / 展开」四级排列，双击展开。
#pragma once

#include <windows.h>
#include <string>
#include <vector>
#include <functional>

namespace widgets {

enum WidgetId {
    kWeather    = 0,
    kCalendar   = 1,
    kCalculator = 2,   // 换算器（计算器 + 房贷 + 个税 + 单位换算）
    kNote       = 3,   // 待办（To do）
    kShot       = 4,   // 截图
    kCountdown  = 5,   // 倒计时
    kNav        = 6,   // 网址导航（展开 = 弹出主程序的网址导航面板）
    kTranslate  = 7,   // AI 翻译
    kChecklist  = 8,   // 代办清单
    kStatus     = 9,   // 系统状态（CPU / 内存 / 电池）
    kAnni       = 10,  // 纪念日
    kFestival   = 11,  // 节日
    kStock      = 12,  // 股票
    kForex      = 13,  // 汇率
    kHabit      = 14,  // 习惯养成
    kMuyu       = 15,  // 赛博木鱼
    kBook       = 16,  // 家庭记账
    kPomo       = 17,  // 番茄时钟
    kMusic      = 18,  // 音乐播放（本地音频：列表 / 播放控制 / 进度 / 音量）
    kWidgetCount = 19,
};

// 在主线程调用：注册窗口类、初始化 GDI+、读取当前桌面配置档（Windows = widgets.ini / macOS = widgets_mac.ini）
// 并恢复该桌面上次开启的小组件。SetDesktopMode 可在 Init 之前调用以选定启动档位。
void Init(HINSTANCE inst, const std::wstring& cfgDir);
void SetDesktopMode(bool mac);     // 切换桌面：保存当前桌面小组件配置，载入另一套并显示/隐藏对应小组件
void Shutdown();

bool IsEnabled(int id);
void SetEnabled(int id, bool on);
inline void Toggle(int id) { SetEnabled(id, !IsEnabled(id)); }

// 小组件尺寸级别：0 = 小，1 = 中，2 = 大（展开面板在面板里按「大」显示）。
// 主程序「小组件面板」用它们直接切换尺寸，不用再右键桌面上的小组件。
int GetLevel(int id);
void SetLevel(int id, int level);   // 立即套用当前尺寸并保存；小组件关闭时只记住尺寸，下次开启生效

// 弹出面板里的「小组件样式」预览：取当前实时数据用于绘制缩略卡片
struct Preview {
    bool weatherOk = false;
    std::wstring city;
    std::wstring cond;
    int temp = 0;
    int code = 0;
    int hum = 0;
    double wind = 0.0;
    std::wstring calcExpr, calcResult;
};
void GetPreview(int id, Preview& out);

// 新建一个便签（编号顺延，内容存到 note2.txt / note3.txt ...）
void AddNote();

// 桌面层 z 序守护：把打开着的小组件保持/拉回「桌面壳之上、普通应用窗口之下」
void EnsureLayer();
// 全屏面板（Launchpad / 壁纸选择器）打开时临时隐藏所有小组件，关闭后原样恢复（避免小组件盖住全屏面板）
void SetPanelHidden(bool hidden);

// 主程序切换界面语言（中文 / English）后调用：刷新网址导航小组件的站点推荐与文案
void OnLanguageChanged();

// 桌面小组件整体不透明度（20~100，100 = 完全不透明）；修改后立即重绘并保存到当前桌面配置
int Opacity();
void SetOpacity(int percent);
// 触发区域截图（供全局快捷键调用；不要求截图小组件处于开启状态）
void TriggerScreenshot();
// 更新截图卡片上显示的快捷键文案（主程序注册热键后调用）
void SetShotHotkey(const std::wstring& label);
// 当前生效的截图快捷键文案（供托盘菜单在「截图」后显示，如 Alt+A / Ctrl+Alt+A）
std::wstring ShotHotkey();
// 截图保存目录（空 = 默认 图片\Screenshots）；由主程序按配置调用，立即生效
void SetShotSaveDir(const std::wstring& dir);
// 主程序注入：用户在截图「另存为」里换了目录时回调（用于记住该目录）
void SetShotDirSaver(void (*cb)(const std::wstring&));

// 桌面整理「格子」矩形（屏幕坐标）：供小组件吸附到格子边上，并在格子移动/缩放时联动跟随
struct FenceSnapRect {
    int id = -1;
    std::wstring name;
    int left = 0, top = 0, right = 0, bottom = 0;
};
void SetFenceSnapProvider(std::function<void(std::vector<FenceSnapRect>&)> fn);
// 桌面层每帧调用：同步与格子贴边的小组件位置（格子移动/缩放/折叠时一起联动）
void SyncFenceAttachments();

} // namespace widgets