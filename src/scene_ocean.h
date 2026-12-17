// scene_ocean.h —— 海底世界：鱼群（boid）+ 水草 + 气泡 + 投食互动
#pragma once
#include "scene.h"
#include <vector>

class Renderer;

class OceanScene : public Scene {
public:
    const wchar_t* Name() const override { return L"海底世界"; }
    const wchar_t* Hint() const override { return L"鼠标靠近鱼会躲开 · 左键投放鱼食，小鱼会游来吃"; }

    void Resize(Renderer& r, int w, int h) override;
    void Update(const SceneInput& in) override;
    void Render(Renderer& r, const SceneInput& in) override;
    void SetDensity(float d) override;

private:
    struct Fish {
        float x, y, vx, vy;
        float size, phase, fed;
        float homeY;          // 习惯水层
        int   species;
    };
    struct Bubble { float x, y, r, vy, phase; };
    struct Food   { float x, y, life; };
    struct Weed   { float x, y, h, w, phase; float r, g, b; };
    struct Decor  { float x, y, hw, hh, ang, phase; int kind; float flag; float r, g, b; };
    struct Jelly  { float x, y, phase, speed; float hw, hh; float r, g, b; };

    void  Reset(int w, int h);
    float FloorY() const { return (float)m_h * 0.80f; }
    float Rand01();

    std::vector<Fish>   m_fish;
    std::vector<Bubble> m_bubble;
    std::vector<Food>   m_food;
    std::vector<Weed>   m_weed;
    std::vector<Weed>   m_weedFront;    // 前景高海草（更暗、更大，最后绘制）
    std::vector<Decor>  m_decor;        // 海床装饰：礁石 / 海扇珊瑚 / 海星 / 贝壳
    std::vector<Jelly>  m_jelly;        // 水母（半透明漂浮）
    std::vector<float>  m_inst;

    int      m_w = 1920, m_h = 1080;
    float    m_density = 1.0f;
    unsigned m_rng = 0x1234567u;
};