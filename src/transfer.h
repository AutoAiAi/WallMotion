#pragma once
// transfer.h —— 局域网「文件互传」：内置 HTTP 服务 + 手机扫码浏览器页面
// 点击入口 → 启动本机 HTTP 服务 → 打开默认浏览器显示二维码 → 手机扫码在同一 Wi-Fi 下互传文件。
#include <string>

namespace transfer {

// 打开互传面板：首次调用启动本地 HTTP 服务（之后复用同一端口），
// 并用默认浏览器打开展示二维码的电脑端页面。失败返回 false 并写入 err。
bool OpenPanel(std::wstring* err = nullptr);

// 服务是否已启动；未启动时 Port() 返回 0。
bool Running();
int Port();

// 手机扫码打开的地址（仅用于日志 / 诊断）
std::wstring PhoneUrl();

// 停止监听（程序退出时可选调用；进程结束也会自动回收）
void Shutdown();

}  // namespace transfer
