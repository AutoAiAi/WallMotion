// update.h —— 「关于」里的软件更新：检查官网版本 + 多线程分段下载（断点续传） + 自替换重启
#pragma once
#include <windows.h>
#include <string>

namespace wmupd {

struct RemoteInfo {
    bool ok = false;            // 请求成功
    bool newer = false;         // 官网的 exe 比本机 exe 新（Last-Modified 比较）
    long long total = 0;        // 官网 exe 大小（字节）
    bool ranges = false;        // 服务器支持 Range 分段
    SYSTEMTIME remoteTime = {}; // 官网 Last-Modified（UTC）
    std::wstring finalUrl;      // 跟随重定向后的最终地址（GitHub Release 会 302 到 CDN）
    std::wstring remoteTag;     // 从 GitHub Release 跳转地址里解析出的版本标签（如 v1.0.1），没有则为空
    std::wstring err;
};

// 同步请求（调用方放后台线程）：GET Range 0-0 探测大小 / 是否支持分段 / 最后修改时间
RemoteInfo CheckRemote(const std::wstring& url);

std::wstring UpdatesDir();      // %LOCALAPPDATA%\3A WallMotion\updates
std::wstring NewExePath();      // UpdatesDir()\3A-WallMotion.exe

// 多线程分块（Range）下载 + 断点续传（.part + .part.state）。同步，调用方放后台线程。
//   pct/done/total 可为空（进度用）；cancel 置非 0 中止并保留进度，下次接着下。
//   服务器不支持 Range 时退回单连接顺序续传。
//   resumeKey 非空时用它（而不是实际 URL）作为断点状态指纹：多线路镜像切换时仍能接着上次的进度续传。
bool Download(const std::wstring& url, const std::wstring& path, volatile LONG* pct,
              volatile LONG64* done, volatile LONG64* total, volatile LONG* cancel,
              std::wstring* err, int threads = 8, const std::wstring& resumeKey = L"");

// 处理命令行 --apply-update "<目标 exe>" <旧进程 pid>：等旧进程退出 → 覆盖 → 重启
int RunApplyUpdate(const std::wstring& args);

}  // namespace wmupd