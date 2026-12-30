#pragma once
// 内置桌面宠物（电脑桌前的小橘猫 / 鲸鱼娘，和用户打字 / 鼠标 / 看视频同步）
// 由主程序 3A Wall Motion.exe 进程内启动，不再依赖单独的 DesktopPet.exe。
#include <vector>

namespace pet {

// 鲸鱼娘的动画参数（保存在 pet.ini 的 anim_* 键，宠物进程实时生效）
struct AnimCfg {
    float speed = 1.0f;       // 动画速度 0.3 ～ 2.5
    float amp = 1.0f;         // 动作幅度 0.3 ～ 2.0
    bool paused = false;      // 暂停动画（定格）
    bool autoAct = true;      // 待机自动表演（转圈跳 / 摇摆舞）
    bool hair = true;         // 头发飘动
    bool tail = true;         // 尾巴摆动
    bool blink = true;        // 自动眨眼
    bool fin = true;          // 鱼鳍扇动
    bool steam = true;        // 咖啡热气 / 海洋气泡
    bool prank = true;        // 鲸鱼娘：没人陪她玩时会去飞踢桌面图标（只踢她走到面前的那一个）
    bool roam = true;         // 鲸鱼娘：平时在屏幕里全屏溜达
};

// 启动桌面宠物（已在运行则前置窗口）；成功启动或已运行返回 true。
bool Start();

// 退出桌面宠物并等待其线程结束（不改变「开机随主程序启动」的开关）。
void Stop();

// 主程序轮询：用户在桌宠右键菜单点了「退出」时返回一次 true，用于把主程序「桌面宠物」开关同步关闭
bool ConsumeExitRequest();

// 桌面宠物当前是否在运行。
bool IsRunning();

// 前置宠物窗口（不抢焦点）。
void Show();

// 桌面刷新 / 桌面壳被抬起时，立刻把宠物重新同步到桌面层（置顶时维持置顶，非置顶时保持在桌面壳与壁纸之上、应用窗口之下）。
void KeepOnDesktop();

// 主程序启动时是否自动带出桌面宠物（保存在 pet.ini 的 enabled，默认开启）。
bool Enabled();
void SetEnabled(bool on);

// 宠物形象：0 = 小橘猫（默认），1 = 鲸鱼娘（纯代码矢量绘制）。
int Skin();
void SetSkin(int skin);

// 鲸鱼娘动画参数：读取 / 保存（写入 pet.ini 并通知宠物进程立刻生效）。
AnimCfg Anim();
void SetAnim(const AnimCfg& cfg);

// ---- 鲸鱼娘「溜达 & 踢图标」：平时全屏溜达；没人陪她玩时她会走到某个图标面前飞踢它，
// 只有被踢的那一个图标会腾空旋转飞出去。喂小鱼干或摸摸头后，被踢飞的图标全部摆回原位。
// 主循环定期把可踢的图标位置喂给宠物线程（SetIconTargets），每帧轮询 PrankPoll 取走动作。
struct PrankIconInfo {
    int   index = -1;     // DesktopIcons 下标
    float cx = 0, cy = 0; // 图标小图案中心的屏幕坐标
    bool  kicked = false; // 已经被踢飞过
};
void SetIconTargets(const std::vector<PrankIconInfo>& icons);

struct PrankCommand {
    int   action = 0;     // PrankAction
    int   index = -1;     // PRANK_KICK_AT：要踢飞的图标下标
    float dirX = 0, dirY = 0; // PRANK_KICK_AT：从她脚边指向图标的方向
};
enum PrankAction {
    PRANK_NONE = 0,
    PRANK_KICK_AT = 2,   // 飞踢指定图标
    PRANK_RESTORE = 3,   // 把被踢飞的图标全部恢复原位
    PRANK_RESTORE_ONE = 4, // 把指定下标的一个被踢飞图标摆回原位（小鲸鱼逐个整理）
};
PrankCommand PrankPoll();

}  // namespace pet