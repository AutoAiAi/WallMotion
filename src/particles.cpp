#include "particles.h"

#include <cmath>
#include <algorithm>

static inline float Clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

// ---------------------------------------------------------------- 流场
// 三个谐波叠加的流函数 psi = A sin(kx*X + w1 t) cos(ky*Y + w2 t)
// 取其旋度 (d psi/dY, -d psi/dX) 得到一个近似无散的二维流场，粒子会自然汇成丝状磁力线。
static inline void FlowAt(float x, float y, float t, float& fx, float& fy)
{
    const float S = 430.0f;
    const float X = x / S;
    const float Y = y / S;

    struct Harm { float A, kx, ky, w1, w2; };
    static const Harm H[4] = {
        { 1.00f,  1.00f,  0.80f,  0.105f,  0.068f },
        { 0.56f, -1.60f,  2.10f, -0.070f,  0.128f },
        { 0.28f,  3.20f, -2.40f,  0.185f, -0.110f },
        { 0.13f,  5.10f,  4.35f,  0.330f,  0.260f },
    };

    float u = 0.0f, v = 0.0f;
    for (int i = 0; i < 4; ++i) {
        const Harm& h = H[i];
        const float a  = h.kx * X + h.w1 * t;
        const float b  = h.ky * Y + h.w2 * t;
        const float sa = sinf(a), ca = cosf(a);
        const float sb = sinf(b), cb = cosf(b);
        u += -h.A * h.ky * sa * sb;
        v += -h.A * h.kx * ca * cb;
    }

    // 整体极缓慢旋转：仍然无散，但磁场有了“转动”的观感
    const float th = t * 0.012f;
    const float ct = cosf(th), st2 = sinf(th);
    fx = u * ct - v * st2;
    fy = u * st2 + v * ct;
}

// ---------------------------------------------------------------- 基础
float ParticleSystem::Rand01()
{
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return (float)(m_rng & 0x00FFFFFFu) / 16777215.0f;
}

void ParticleSystem::Spawn(Particle& p, bool anywhere)
{
    const float m = 140.0f;
    if (anywhere) {
        p.x = -m + Rand01() * (m_w + 2.0f * m);
        p.y = -m + Rand01() * (m_h + 2.0f * m);
    } else {
        // 从随机边缘进入
        const int edge = (int)(Rand01() * 4.0f) & 3;
        if (edge == 0)      { p.x = -m;                       p.y = Rand01() * m_h; }
        else if (edge == 1) { p.x = m_w + m;                  p.y = Rand01() * m_h; }
        else if (edge == 2) { p.x = Rand01() * m_w;           p.y = -m; }
        else                { p.x = Rand01() * m_w;           p.y = m_h + m; }
    }
    p.vx   = (Rand01() - 0.5f) * 60.0f;
    p.vy   = (Rand01() - 0.5f) * 60.0f;
    p.seed = Rand01();
    p.size = 0.95f + 2.10f * Rand01() * Rand01();
    p.hue  = Rand01();
    p.bright = 0.55f + 0.75f * Rand01();
    if (Rand01() < 0.06f) {          // 少量大颗粒做柔光
        p.size *= 2.6f;
        p.bright *= 0.5f;
    }
}

// ---------------------------------------------------------------- 初始化
void ParticleSystem::Init(int count, int w, int h)
{
    m_w = std::max(1, w);
    m_h = std::max(1, h);
    m_rng = 0x9E3779B9u;
    m_p.clear();
    m_p.resize(std::max(0, count));
    for (auto& p : m_p) Spawn(p, true);

    // 静态星点：给星云一点纵深
    const int stars = (int)Clampf((float)(m_w * m_h) / 1500.0f, 400.0f, 3000.0f);
    m_stars.resize(stars);
    for (auto& s : m_stars) {
        s.nx    = Rand01();
        s.ny    = Rand01();
        s.size  = 0.55f + 1.15f * Rand01() * Rand01();
        s.phase = Rand01() * 6.2831853f;
        s.speed = 0.25f + Rand01() * 1.1f;
        s.base  = 0.10f + 0.42f * Rand01() * Rand01();
        s.hue   = 190 + (int)(Rand01() * 60.0f);
    }

    m_inst.assign((m_p.size() + m_stars.size() + 2) * 8, 0.0f);
    m_drawCount = 0;
}

void ParticleSystem::Resize(int w, int h)
{
    w = std::max(1, w);
    h = std::max(1, h);
    if (w == m_w && h == m_h) return;
    const float sx = (float)w / (float)m_w;
    const float sy = (float)h / (float)m_h;
    for (auto& p : m_p) { p.x *= sx; p.y *= sy; }
    m_w = w;
    m_h = h;
}

void ParticleSystem::SetCount(int count)
{
    count = std::max(0, count);
    const size_t old = m_p.size();
    m_p.resize(count);
    if (count > (int)old) {
        for (size_t i = old; i < m_p.size(); ++i) Spawn(m_p[i], true);
    }
    m_inst.assign((m_p.size() + m_stars.size() + 2) * 8, 0.0f);
    m_drawCount = 0;
}

// ---------------------------------------------------------------- 每帧模拟
void ParticleSystem::Update(float dt, float t, float mx, float my, bool inside,
                            bool pressed, float flowStrength, float pullStrength,
                            const float lut[256][3])
{
    if (dt <= 0.0f) return;
    if (dt > 0.05f) dt = 0.05f;       // 掉帧时不至于炸开

    // 点击脉冲：短暂增强吸力/旋涡（跟随吸引的自然延伸，不是爆炸）
    const float targetBoost = pressed ? 2.15f : 1.0f;
    m_clickBoost += (targetBoost - m_clickBoost) * (1.0f - expf(-dt * 6.0f));

    const float R      = 330.0f;      // 引力影响半径
    const float R2     = R * R;
    const float flowV  = 168.0f * flowStrength;
    const float resp   = 1.0f - expf(-dt * 3.4f);

    // ---- 先把流场算到粗网格上（每帧 2300 个格点，比逐粒子算三角函数便宜两个数量级）
    m_field.resize((size_t)(m_gw + 1) * (m_gh + 1) * 2);
    const float gsx = (float)m_w / (float)m_gw;
    const float gsy = (float)m_h / (float)m_gh;
    for (int gy = 0; gy <= m_gh; ++gy) {
        for (int gx = 0; gx <= m_gw; ++gx) {
            float fx, fy;
            FlowAt(gx * gsx, gy * gsy, t, fx, fy);
            float* slot = &m_field[((size_t)gy * (m_gw + 1) + gx) * 2];
            slot[0] = fx;
            slot[1] = fy;
        }
    }

    const float m = 130.0f;
    const float spanX = m_w + 2.0f * m;
    const float spanY = m_h + 2.0f * m;

    for (size_t i = 0; i < m_p.size(); ++i) {
        Particle& p = m_p[i];

        float fx, fy;
        // 双线性采样流场
        {
            float sx = p.x / gsx, sy = p.y / gsy;
            if (sx < 0.0f) sx = 0.0f; else if (sx > (float)m_gw - 0.001f) sx = (float)m_gw - 0.001f;
            if (sy < 0.0f) sy = 0.0f; else if (sy > (float)m_gh - 0.001f) sy = (float)m_gh - 0.001f;
            const int ix = (int)sx, iy = (int)sy;
            const float tx = sx - (float)ix, ty = sy - (float)iy;
            const float* a = &m_field[((size_t)iy * (m_gw + 1) + ix) * 2];
            const float* b = a + 2;
            const float* c = a + (size_t)(m_gw + 1) * 2;
            const float* d = c + 2;
            fx = (a[0] + (b[0] - a[0]) * tx) * (1.0f - ty) + (c[0] + (d[0] - c[0]) * tx) * ty;
            fy = (a[1] + (b[1] - a[1]) * tx) * (1.0f - ty) + (c[1] + (d[1] - c[1]) * tx) * ty;
        }
        float tx = fx * flowV;
        float ty = fy * flowV;

        if (inside) {
            const float dx = mx - p.x;
            const float dy = my - p.y;
            const float r2 = dx * dx + dy * dy;
            if (r2 < R2) {
                const float r  = sqrtf(r2) + 0.001f;
                const float nx = dx / r;
                const float ny = dy / r;
                float f = 1.0f - r / R;
                f *= f;                                   // 平滑衰减
                const float g = f * pullStrength * m_clickBoost;
                const float pullG  = 610.0f * g;
                const float swirlG = 1180.0f * g * (0.75f + 0.5f * p.seed);
                tx += nx * pullG - ny * swirlG;
                ty += ny * pullG + nx * swirlG;
                if (r < 24.0f) {                          // 核心处轻推，避免堆成死点
                    const float q = (24.0f - r) / 24.0f;
                    tx -= nx * 950.0f * q;
                    ty -= ny * 950.0f * q;
                }
            }
        }

        p.vx += (tx - p.vx) * resp;
        p.vy += (ty - p.vy) * resp;
        p.x  += p.vx * dt;
        p.y  += p.vy * dt;

        // 环绕出界 → 从另一侧回来（无缝）
        if (p.x < -m)          p.x += spanX;
        else if (p.x > m_w + m) p.x -= spanX;
        if (p.y < -m)          p.y += spanY;
        else if (p.y > m_h + m) p.y -= spanY;

        // ------- 填写实例数据
        const float speed = sqrtf(p.vx * p.vx + p.vy * p.vy);

        float fadeV = Clampf((p.x + m) / m, 0.0f, 1.0f)
                    * Clampf((m_w + m - p.x) / m, 0.0f, 1.0f)
                    * Clampf((p.y + m) / m, 0.0f, 1.0f)
                    * Clampf((m_h + m - p.y) / m, 0.0f, 1.0f);

        // 微微闪烁，让星云有“呼吸”
        const float twinkle = 0.72f + 0.28f * sinf(t * (0.6f + p.seed * 1.9f) + p.seed * 37.0f);

        float idxF = p.hue * 0.80f + Clampf(speed / 620.0f, 0.0f, 1.0f) * 0.20f;
        int idx = (int)(Clampf(idxF, 0.0f, 0.999f) * 255.0f);

        const float s = p.bright * fadeV * twinkle;
        const float halfWid = p.size * 0.95f;
        const float halfLen = halfWid * (1.0f + Clampf(speed / 700.0f, 0.0f, 1.0f) * 3.6f);

        float* d = &m_inst[i * 8];
        d[0] = p.x;
        d[1] = p.y;
        d[2] = halfLen;
        d[3] = halfWid;
        d[4] = lut[idx][0] * s;
        d[5] = lut[idx][1] * s;
        d[6] = lut[idx][2] * s;
        d[7] = atan2f(p.vy, p.vx);
    }

    m_drawCount = (int)m_p.size();

    // ---- 星点层（不动，只闪烁）
    for (size_t i = 0; i < m_stars.size(); ++i) {
        const Star& s = m_stars[i];
        const float b = s.base * (0.55f + 0.45f * sinf(t * s.speed + s.phase));
        int idx = (int)Clampf((float)s.hue, 0.0f, 255.0f);

        float* d = &m_inst[(m_p.size() + i) * 8];
        d[0] = s.nx * m_w;
        d[1] = s.ny * m_h;
        d[2] = s.size;
        d[3] = s.size;
        d[4] = lut[idx][0] * b;
        d[5] = lut[idx][1] * b;
        d[6] = lut[idx][2] * b;
        d[7] = 0.0f;
    }
    m_drawCount += (int)m_stars.size();

    // ---- 光标光核（柔和光池，强化“磁场源”的存在感）
    if (inside) {
        int idx = 255;
        const float puls = 0.85f + 0.15f * sinf(t * 2.1f) * m_clickBoost;
        float* d = &m_inst[(m_p.size() + m_stars.size()) * 8];
        d[0] = mx; d[1] = my;
        d[2] = 170.0f; d[3] = 170.0f;
        d[4] = lut[idx][0] * 0.030f * puls;
        d[5] = lut[idx][1] * 0.030f * puls;
        d[6] = lut[idx][2] * 0.030f * puls;
        d[7] = 0.0f;

        float* e = d + 8;
        e[0] = mx; e[1] = my;
        e[2] = 58.0f; e[3] = 58.0f;
        e[4] = lut[idx][0] * 0.075f * puls;
        e[5] = lut[idx][1] * 0.075f * puls;
        e[6] = lut[idx][2] * 0.075f * puls;
        e[7] = 0.0f;
        m_drawCount += 2;
    }
}