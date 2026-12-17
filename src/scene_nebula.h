// scene_nebula.h —— 星云磁场壁纸（程序化：紫色星云团 / 暗尘带 / 星云核心辉光 / 稀疏星点与漂浮星尘）
#pragma once
#include "scene.h"

class NebulaScene : public Scene {
public:
    const wchar_t* Name() const override { return L"星云磁场"; }
    const wchar_t* Hint() const override { return L"紫色星云 · 静谧星尘"; }

    void Resize(Renderer& r, int w, int h) override { (void)r; m_w = w; m_h = h; }
    void Update(const SceneInput& in) override { (void)in; }
    void Render(Renderer& r, const SceneInput& in) override;
    void SetDensity(float d) override { m_density = d; }

private:
    int   m_w = 1920, m_h = 1080;
    float m_density = 1.0f;
};
