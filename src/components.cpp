// components.cpp —— 内置屏幕录像启动：屏幕录像已集成在主程序内（同一 exe 带 --recorder 运行）
#include "components.h"
#include <vector>

namespace components {
namespace {

std::wstring SelfExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return buf;
}

bool LaunchSelf(const std::wstring& args) {
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return false;
    std::wstring cmd = L"\"" + exe + L"\"";
    if (!args.empty()) cmd += L" " + args;
    std::vector<wchar_t> buf(cmd.begin(), cmd.end());
    buf.push_back(0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi = {};
    const BOOL ok = CreateProcessW(exe.c_str(), buf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok != FALSE;
}

} // namespace

void OpenScreenRecorder(HWND owner, const std::wstring& saveDir) {
    std::wstring args = L"--recorder";
    if (!saveDir.empty()) args += L" --dir \"" + saveDir + L"\"";
    if (!LaunchSelf(args)) {
        MessageBoxW(owner, L"启动屏幕录像失败，请重新运行 3A动态桌面 后再试。",
                    L"3A动态桌面 · 屏幕录像", MB_OK | MB_ICONWARNING);
    }
}

} // namespace components