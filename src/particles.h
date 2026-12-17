// particles.h —— CPU 粒子模拟：无散流场（磁场流） + 鼠标引力旋涡
#pragma once
#include <vector>

struct Particle {
    float x, y;
    float vx, vy;
    float seed;
    float size;
    float hue;
    float bright;
};

class ParticleSystem {
public:
    void  Init(int count, int w, int h);
    void  Resize(int w, int h);
    void  SetCount(int count);
    int   Count() const { return m_drawCount; }

    // dt: 秒；t: 累积时间；mx,my: 光标（客户区像素）；inside: 光标是否在本窗口内
    void Update(float dt, float t, float mx, float my, bool inside,
                bool pressed, float flowStrength, float pullStrength,
                const float lut[256][3]);

    const float* Instances() const { return m_inst.data(); }  // 每实例 8 float

private:
    struct Star { float nx, ny, size, phase, speed, base; int hue; };

    void  Spawn(Particle& p, bool anywhere);
    float Rand01();

    std::vector<Particle> m_p;
    std::vector<Star>     m_stars;
    std::vector<float>    m_inst;
    std::vector<float>    m_field;      // 流场网格 (gw+1)*(gh+1)*2
    int   m_gw = 64, m_gh = 36;
    int   m_w = 1920, m_h = 1080;
    int   m_drawCount = 0;
    float m_clickBoost = 1.0f;
    unsigned m_rng = 0x9E3779B9u;
};