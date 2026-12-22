// scene_desktop.cpp —— 本机壁纸：读取当前系统桌面壁纸并铺满屏幕
#include "scene_desktop.h"
#include "renderer.h"
#include "config.h"

#include <windows.h>
#include <winreg.h>
#include <cstdio>

static bool FileExistsW(const std::wstring& p)
{
    if (p.empty()) return false;
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static bool ReadRegString(HKEY root, const wchar_t* sub, const wchar_t* name, std::wstring& out)
{
    out.clear();
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, sub, 0, KEY_READ, &hk) != ERROR_SUCCESS) return false;
    DWORD type = 0, bytes = 0;
    bool ok = false;
    if (RegQueryValueExW(hk, name, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && bytes > 0) {
        std::wstring buf(bytes / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(hk, name, nullptr, &type, (LPBYTE)&buf[0], &bytes) == ERROR_SUCCESS) {
            while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
            out = buf;
            ok = !out.empty();
        }
    }
    RegCloseKey(hk);
    return ok;
}

static ULONGLONG StampOf(const std::wstring& p)
{
    WIN32_FILE_ATTRIBUTE_DATA fad = {};
    if (!GetFileAttributesExW(p.c_str(), GetFileExInfoStandard, &fad)) return 0;
    const ULONGLONG wt = ((ULONGLONG)fad.ftLastWriteTime.dwHighDateTime << 32) |
                         (ULONGLONG)fad.ftLastWriteTime.dwLowDateTime;
    const ULONGLONG sz = ((ULONGLONG)fad.nFileSizeHigh << 32) | (ULONGLONG)fad.nFileSizeLow;
    return wt ^ (sz * 1099511628211ULL);
}

// 当前画面用的壁纸文件：
//   1. 普通图片 / 幻灯片 → SPI_GETDESKWALLPAPER 直接给出文件路径
//   2. Windows 聚焦（Spotlight）→ 系统把当前锁屏美图写到 TranscodedWallpaper
//   3. 注册表 WallPaper 兜底
static std::wstring FindWallpaperFile()
{
    wchar_t buf[MAX_PATH * 2] = {};
    if (SystemParametersInfoW(SPI_GETDESKWALLPAPER, (UINT)(sizeof(buf) / sizeof(buf[0])), buf, 0) &&
        buf[0]) {
        std::wstring p(buf);
        if (FileExistsW(p)) return p;
    }
    wchar_t appdata[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH)) {
        std::wstring p = std::wstring(appdata) + L"\\Microsoft\\Windows\\Themes\\TranscodedWallpaper";
        if (FileExistsW(p)) return p;
    }
    std::wstring rp;
    if (ReadRegString(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"WallPaper", rp) && FileExistsW(rp))
        return rp;
    return L"";
}

static bool ReadBackgroundColor(float& r, float& g, float& b)
{
    std::wstring s;
    if (!ReadRegString(HKEY_CURRENT_USER, L"Control Panel\\Colors", L"Background", s)) return false;
    int rr = 0, gg = 0, bb = 0;
    if (swscanf(s.c_str(), L"%d %d %d", &rr, &gg, &bb) != 3) return false;
    if (rr < 0) rr = 0;
    if (rr > 255) rr = 255;
    if (gg < 0) gg = 0;
    if (gg > 255) gg = 255;
    if (bb < 0) bb = 0;
    if (bb > 255) bb = 255;
    r = (float)rr / 255.0f;
    g = (float)gg / 255.0f;
    b = (float)bb / 255.0f;
    return true;
}

bool DesktopWallpaperScene::LoadFromSystem(Renderer& r)
{
    if (m_source.empty()) return false;
    if (r.LoadBackdrop(m_source.c_str())) {
        m_renderPath = m_source;
        return true;
    }
    // TranscodedWallpaper 没有扩展名，WIC 可能识别不了：拷一份带 .jpg 的快照再加载
    const std::wstring snap = JoinPath(ExeDir(), L"local_wallpaper_cache.jpg");
    if (CopyFileW(m_source.c_str(), snap.c_str(), FALSE) && r.LoadBackdrop(snap.c_str())) {
        m_renderPath = snap;
        return true;
    }
    return false;
}

void DesktopWallpaperScene::Render(Renderer& r, const SceneInput& in)
{
    (void)in;

    const DWORD now = GetTickCount();
    if (!m_checkedOnce || (DWORD)(now - m_lastCheck) >= 2000u) {
        m_lastCheck = now;
        m_checkedOnce = true;
        const std::wstring src = FindWallpaperFile();
        const ULONGLONG stamp = src.empty() ? 0 : StampOf(src);
        if (src != m_source || stamp != m_stamp) {
            m_source = src;
            m_stamp = stamp;
            m_dirty = true;
        }
    }

    if (m_dirty) {
        m_dirty = false;
        if (LoadFromSystem(r)) {
            m_loaded = true;
            m_solid = false;
        } else {
            m_loaded = false;
            m_solid = true;
            m_renderPath.clear();
            if (!ReadBackgroundColor(m_r, m_g, m_b)) {
                // 桌面是纯色且注册表读不到：退回深蓝灰兜底
                m_r = 0.03f; m_g = 0.04f; m_b = 0.07f;
            }
        }
    }

    // 其它位图场景（图片壁纸 / 自动壁纸）可能换掉了共享贴图：需要时重新载入本机壁纸
    if (m_loaded && m_renderPath == JoinPath(ExeDir(), L"local_wallpaper_cache.jpg")) {
        // 快照文件还在，直接重新加载即可
        if (!r.HasBackdrop() || r.BackdropPath() != m_renderPath) {
            if (!r.LoadBackdrop(m_renderPath.c_str())) { m_dirty = true; m_checkedOnce = false; }
        }
    } else if (m_loaded && (!r.HasBackdrop() || r.BackdropPath() != m_renderPath)) {
        if (!LoadFromSystem(r)) { m_dirty = true; m_checkedOnce = false; }
    }

    if (m_loaded && r.HasBackdrop() && r.BackdropPath() == m_renderPath) {
        r.DrawBackdrop();
    } else if (m_solid) {
        r.ClearBackRgb(m_r, m_g, m_b);
    } else {
        r.ClearBack();
    }
}
