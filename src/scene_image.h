// scene_image.h —— 图片壁纸（本地图片等比铺满屏幕，超出部分裁掉不拉伸）
#pragma once
#include "scene.h"
#include <string>

class Renderer;

class PictureScene : public Scene {
public:
    const wchar_t* Name() const override { return L"图片壁纸"; }
    const wchar_t* Hint() const override { return L"本地图片 · 等比铺满屏幕"; }

    void Resize(Renderer& r, int w, int h) override { (void)r; (void)w; (void)h; }
    void Update(const SceneInput& in) override { (void)in; }
    void Render(Renderer& r, const SceneInput& in) override;
    bool IsAnimated() const override { return false; }

    bool Open(Renderer& r, const std::wstring& path);   // 加载图片；失败保留上一张
    bool IsOpen() const { return m_open; }
    const std::wstring& File() const { return m_path; }

private:
    bool         m_open = false;
    std::wstring m_path;
};
