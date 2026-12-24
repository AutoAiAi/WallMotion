#pragma once
// 内置桌面宠物（电脑桌前的小橘猫，和用户打字 / 鼠标 / 看视频同步）
// 由主程序 3A Wall Motion.exe 进程内启动，不再依赖单独的 DesktopPet.exe。
namespace pet {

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

// 宠物形象：0 = 小橘猫（默认），1 = 蓝发鲸鱼女仆。
int Skin();
void SetSkin(int skin);

}  // namespace pet
