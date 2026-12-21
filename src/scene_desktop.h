// scene_desktop.h —— 本机壁纸：直接显示当前 Windows 桌面壁纸（并跟随系统壁纸变化）
#pragma once
#include "scene.h"
#include <windows.h>
#include <string>

class Renderer;

class DesktopWallpaperScene : public Scene {
public:
    const wchar_t* Name() const override { return L"本机壁纸"; }
    const wchar_t* Hint() const override { return L"使用当前 Windows 桌面壁纸"; }

    void Resize(Renderer& r, int w, int h) override { (void)r; (void)w; (void)h; }
    void Update(const SceneInput& in) override { (void)in; }
    void Render(Renderer& r, const SceneInput& in) override;
    bool IsAnimated() const override { return false; }   // 静态本机壁纸：缓存一帧，2 秒复查一次是否变化

private:
    bool LoadFromSystem(Renderer& r);

    std::wstring m_source;        // 当前系统壁纸文件
    std::wstring m_renderPath;    // 实际交给 WIC 的文件（可能是快照）
    ULONGLONG    m_stamp = 0;     // 源文件修改时间 + 大小
    DWORD        m_lastCheck = 0;
    bool         m_checkedOnce = false;
    bool         m_dirty = true;
    bool         m_loaded = false;
    bool         m_solid = false;
    float        m_r = 0.03f, m_g = 0.04f, m_b = 0.07f;
};
