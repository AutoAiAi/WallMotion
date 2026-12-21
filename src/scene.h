// scene.h —— 壁纸场景接口（加一款新壁纸 = 实现一个 Scene + 在注册表加一行）
#pragma once

class Renderer;

struct SceneInput {
    float dt = 0.0f;
    float time = 0.0f;
    float mx = 0.0f, my = 0.0f;
    bool  inside = false;
    bool  held = false;       // 左键按住
    bool  clicked = false;    // 本帧刚按下
    int   width = 1920, height = 1080;
};

class Scene {
public:
    virtual ~Scene() {}
    virtual const wchar_t* Name() const = 0;      // 壁纸名
    virtual const wchar_t* Hint() const = 0;      // 交互提示（一行）
    virtual void Resize(Renderer& r, int w, int h) = 0;
    virtual void Update(const SceneInput& in) = 0;
    virtual void Render(Renderer& r, const SceneInput& in) = 0;
    virtual void SetDensity(float d) {}           // 0.25 ~ 2.5
    virtual void SetPalette(int idx) {}
    // 画面是否每帧变化：静态壁纸（图片 / 本机壁纸图）可以只渲染一次并缓存，
    // 动态壁纸（海底 / 星云 / 风格 / 视频）按场景帧率更新
    virtual bool IsAnimated() const { return true; }
};