#pragma once
// 内置桌面宠物（电脑桌前的小橘猫 / 蓝发鲸鱼女仆，和用户打字 / 鼠标 / 看视频同步）
// 由主程序 3A Wall Motion.exe 进程内启动，不再依赖单独的 DesktopPet.exe。
namespace pet {

// 蓝发鲸鱼女仆的动画参数（保存在 pet.ini 的 anim_* 键，宠物进程实时生效）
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
    bool prank = true;        // 蓝发鲸鱼女仆：没人陪她玩时会捣蛋（打乱 / 踢歪桌面图标）
};

// 启动桌面宠物（已在运行则前置窗口）；成功启动或已运行返回 true。
bool Start();

// 退出桌面宠物并等待其线程结束（不改变「开机随主程序启动」的开关）。
void Stop();

// 桌面宠物当前是否在运行。
bool IsRunning();

// 前置宠物窗口（不抢焦点）。
void Show();

// 主程序启动时是否自动带出桌面宠物（保存在 pet.ini 的 enabled，默认开启）。
bool Enabled();
void SetEnabled(bool on);

// 宠物形象：0 = 小橘猫（默认），1 = 蓝发鲸鱼女仆（纯代码矢量绘制）。
int Skin();
void SetSkin(int skin);

// 蓝发鲸鱼女仆动画参数：读取 / 保存（写入 pet.ini 并通知宠物进程立刻生效）。
AnimCfg Anim();
void SetAnim(const AnimCfg& cfg);

// ---- 蓝发鲸鱼女仆「捣蛋」：不陪她玩时她会打乱 / 踢歪桌面图标，喂小鱼干或摸摸头后去摆回原位。
// 主循环每帧调用一次 PrankPoll() 取走一个待执行动作，再交给 DesktopIcons 执行。
enum PrankAction {
    PRANK_NONE = 0,
    PRANK_SHUFFLE = 1,   // 把图标随机打乱
    PRANK_KICK = 2,      // 随机挑几个图标踢歪
    PRANK_RESTORE = 3,   // 把图标恢复原位
};
int PrankPoll();

}  // namespace pet