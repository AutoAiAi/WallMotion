#include "scene_ocean.h"
#include "renderer.h"

#include <cmath>
#include <algorithm>

static inline float Clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

namespace {

struct Species {
    int   count;
    float sizeMin, sizeMax;
    float speedMin, speedMax;
    float r, g, b;
    float flag;        // 1 = 小丑鱼（带白条纹）
};

const Species kSpecies[4] = {
    { 12, 58.0f, 80.0f,  60.0f, 100.0f, 0.16f, 0.52f, 0.96f, 0.0f },   // 蓝吊
    { 10, 40.0f, 54.0f,  48.0f,  84.0f, 1.00f, 0.42f, 0.10f, 1.0f },   // 小丑鱼
    { 54, 17.0f, 26.0f,  95.0f, 158.0f, 0.78f, 0.90f, 0.98f, 0.0f },   // 银鱼群
    {  9, 42.0f, 60.0f,  42.0f,  72.0f, 1.00f, 0.78f, 0.18f, 3.0f },   // 黄金蝶鱼
};
const int kSpeciesCount = 4;

// 各鱼种偏好的水层（0~1 之间，相对于海床高度）
static const float kBandLo[4] = { 0.16f, 0.60f, 0.22f, 0.18f };
static const float kBandHi[4] = { 0.56f, 0.78f, 0.58f, 0.55f };

inline void PushProp(float*& p, float x, float y, float hw, float hh,
                     float r, float g, float b, float ang,
                     float kind, float phase, float alpha, float flag)
{
    p[0] = x;  p[1] = y;  p[2] = hw; p[3] = hh;
    p[4] = r;  p[5] = g;  p[6] = b;  p[7] = ang;
    p[8] = kind; p[9] = phase; p[10] = alpha; p[11] = flag;
    p += 12;
}

// 海草色调（深绿 / 青绿 / 橄榄 / 墨绿）
const float kWeedPalette[6][3] = {
    { 0.14f, 0.44f, 0.28f }, { 0.20f, 0.53f, 0.30f }, { 0.10f, 0.36f, 0.34f },
    { 0.28f, 0.55f, 0.22f }, { 0.16f, 0.49f, 0.39f }, { 0.33f, 0.52f, 0.26f },
};
const float kCoralPalette[6][3] = {
    { 0.96f, 0.37f, 0.52f }, { 1.00f, 0.56f, 0.26f }, { 0.72f, 0.43f, 0.95f },
    { 0.26f, 0.78f, 0.74f }, { 0.95f, 0.78f, 0.33f }, { 0.92f, 0.29f, 0.33f },
};
const float kJellyPalette[5][3] = {
    { 0.55f, 0.85f, 1.00f }, { 0.80f, 0.65f, 1.00f }, { 1.00f, 0.68f, 0.86f },
    { 0.45f, 0.92f, 0.88f }, { 0.76f, 0.78f, 1.00f },
};

} // namespace

float OceanScene::Rand01()
{
    m_rng ^= m_rng << 13;
    m_rng ^= m_rng >> 17;
    m_rng ^= m_rng << 5;
    return (float)(m_rng & 0x00FFFFFFu) / 16777215.0f;
}

void OceanScene::SetDensity(float d)
{
    m_density = Clampf(d, 0.25f, 2.5f);
}

void OceanScene::Resize(Renderer& r, int w, int h)
{
    (void)r;
    if (w == m_w && h == m_h) return;
    m_w = std::max(1, w);
    m_h = std::max(1, h);
    Reset(m_w, m_h);
}

void OceanScene::Reset(int w, int h)
{
    m_rng = 0x1234567u;
    m_fish.clear();
    m_bubble.clear();
    m_food.clear();
    m_weed.clear();
    m_weedFront.clear();
    m_decor.clear();
    m_jelly.clear();

    const float floorY = FloorY();

    // ---- 海床装饰：礁石（先铺在最后面）
    for (int i = 0; i < 16; ++i) {
        Decor d;
        d.kind = 4;
        d.hw = 34.0f + Rand01() * 76.0f;
        d.hh = 22.0f + Rand01() * 36.0f;
        d.x  = -20.0f + Rand01() * (float)(w + 40);
        d.y  = floorY + 8.0f + Rand01() * 14.0f - 0.78f * d.hh;
        d.ang = 0.0f;
        d.phase = Rand01() * 6.2831853f;
        d.flag = Rand01();
        const float g = 0.22f + Rand01() * 0.10f;
        d.r = g * 0.92f; d.g = g * 0.98f; d.b = g * 1.10f;
        m_decor.push_back(d);
    }
    // ---- 海扇珊瑚（颜色鲜艳，长在海床上）
    for (int i = 0; i < 18; ++i) {
        Decor d;
        d.kind = 5;
        d.hw = 22.0f + Rand01() * 32.0f;
        d.hh = 34.0f + Rand01() * 46.0f;
        d.x  = 20.0f + Rand01() * (float)std::max(20, w - 40);
        d.y  = floorY + 6.0f + Rand01() * 10.0f - 0.92f * d.hh;
        d.ang = 0.0f;
        d.phase = Rand01() * 6.2831853f;
        d.flag = Rand01();
        const float* c = kCoralPalette[(int)(Rand01() * 5.999f)];
        d.r = c[0]; d.g = c[1]; d.b = c[2];
        m_decor.push_back(d);
    }
    // ---- 海星（沙面上）
    for (int i = 0; i < 8; ++i) {
        Decor d;
        d.kind = 6;
        d.hw = d.hh = 13.0f + Rand01() * 10.0f;
        d.x = 30.0f + Rand01() * (float)std::max(20, w - 60);
        d.y = floorY + 26.0f + Rand01() * std::max(10.0f, (float)h - floorY - 52.0f);
        d.ang = Rand01() * 6.2831853f;
        d.phase = Rand01() * 6.2831853f;
        d.flag = Rand01();
        static const float kStar[3][3] = {
            { 1.00f, 0.52f, 0.34f }, { 0.95f, 0.40f, 0.52f }, { 0.98f, 0.66f, 0.30f }
        };
        const float* c = kStar[(int)(Rand01() * 2.999f)];
        d.r = c[0]; d.g = c[1]; d.b = c[2];
        m_decor.push_back(d);
    }
    // ---- 贝壳（沙面上）
    for (int i = 0; i < 10; ++i) {
        Decor d;
        d.kind = 7;
        d.hw = 9.0f + Rand01() * 5.0f;
        d.hh = 8.0f + Rand01() * 5.0f;
        d.x = 20.0f + Rand01() * (float)std::max(20, w - 40);
        d.y = floorY + 22.0f + Rand01() * std::max(10.0f, (float)h - floorY - 44.0f);
        d.ang = (Rand01() - 0.5f) * 0.7f;
        d.phase = Rand01() * 6.2831853f;
        d.flag = Rand01();
        static const float kShell[3][3] = {
            { 0.94f, 0.84f, 0.72f }, { 0.95f, 0.78f, 0.82f }, { 0.78f, 0.86f, 0.95f }
        };
        const float* c = kShell[(int)(Rand01() * 2.999f)];
        d.r = c[0]; d.g = c[1]; d.b = c[2];
        m_decor.push_back(d);
    }

    // ---- 水草（成簇分布，颜色 / 高度有变化）
    const int weeds = 64;
    for (int i = 0; i < weeds; ++i) {
        Weed wd;
        wd.x     = 10.0f + Rand01() * (float)(w - 20);
        wd.h     = 70.0f + Rand01() * 240.0f;
        wd.w     = 7.0f + Rand01() * 11.0f;
        wd.y     = floorY + 8.0f;
        wd.phase = Rand01() * 6.2831853f;
        const float* c = kWeedPalette[(int)(Rand01() * 5.999f)];
        wd.r = c[0]; wd.g = c[1]; wd.b = c[2];
        m_weed.push_back(wd);
    }
    // ---- 前景高海草：立在屏幕最下方两侧，颜色更暗、虚一点，增加纵深
    for (int i = 0; i < 10; ++i) {
        Weed wd;
        const bool left = (i % 2 == 0);
        wd.x = left ? (10.0f + Rand01() * (float)w * 0.20f)
                    : ((float)w * 0.80f + Rand01() * (float)w * 0.20f);
        wd.h = 130.0f + Rand01() * 150.0f;
        wd.w = 9.0f + Rand01() * 8.0f;
        wd.y = (float)h + 18.0f;
        wd.phase = Rand01() * 6.2831853f;
        wd.r = 0.05f + Rand01() * 0.04f;
        wd.g = 0.22f + Rand01() * 0.10f;
        wd.b = 0.20f + Rand01() * 0.08f;
        m_weedFront.push_back(wd);
    }

    // ---- 气泡（大小混杂，从沙面冒出）
    for (int i = 0; i < 100; ++i) {
        Bubble b;
        b.x     = Rand01() * (float)w;
        b.y     = Rand01() * (float)h;
        b.r     = 1.6f + Rand01() * Rand01() * 8.5f;
        b.vy    = 20.0f + Rand01() * 50.0f;
        b.phase = Rand01() * 6.2831853f;
        m_bubble.push_back(b);
    }

    // ---- 水母（半透明漂浮）
    for (int i = 0; i < 6; ++i) {
        Jelly j;
        j.x = 80.0f + Rand01() * std::max(40.0f, (float)w - 160.0f);
        j.y = 100.0f + Rand01() * std::max(40.0f, floorY - 260.0f);
        j.phase = Rand01() * 6.2831853f;
        j.speed = 4.0f + Rand01() * 7.0f;
        j.hw = 18.0f + Rand01() * 14.0f;
        j.hh = 30.0f + Rand01() * 18.0f;
        const float* c = kJellyPalette[(int)(Rand01() * 4.999f)];
        j.r = c[0]; j.g = c[1]; j.b = c[2];
        m_jelly.push_back(j);
    }

    // ---- 鱼群
    for (int s = 0; s < kSpeciesCount; ++s) {
        const Species& sp = kSpecies[s];
        int n = (int)((float)sp.count * m_density + 0.5f);
        for (int i = 0; i < n; ++i) {
            Fish f;
            f.x = 60.0f + Rand01() * (float)(w - 120);
            f.y = 70.0f + Rand01() * std::max(40.0f, floorY - 150.0f);
            f.homeY = floorY * (kBandLo[s] + Rand01() * (kBandHi[s] - kBandLo[s]));
            const float ang = Rand01() * 6.2831853f;
            const float spd = sp.speedMin + Rand01() * (sp.speedMax - sp.speedMin);
            f.vx = cosf(ang) * spd;
            f.vy = sinf(ang) * spd * 0.4f;
            f.size  = sp.sizeMin + Rand01() * (sp.sizeMax - sp.sizeMin);
            f.phase = Rand01() * 6.2831853f;
            f.fed   = 0.0f;
            f.species = s;
            m_fish.push_back(f);
        }
    }

    m_inst.reserve(4096 * 12);
}

void OceanScene::Update(const SceneInput& in)
{
    if (m_fish.empty() && m_weed.empty()) Reset(m_w, m_h);

    float dt = Clampf(in.dt, 0.0f, 0.05f);
    if (dt <= 0.0f) return;
    const float t = in.time;
    const float floorY = FloorY();

    // ---- 投食：左键在画面内按下 → 在该点撒一颗鱼食
    if (in.clicked && in.inside && (int)m_food.size() < 16) {
        Food fd;
        fd.x = Clampf(in.mx, 10.0f, (float)m_w - 10.0f);
        fd.y = Clampf(in.my, 10.0f, floorY - 20.0f);
        fd.life = 16.0f;
        m_food.push_back(fd);
    }

    for (size_t i = 0; i < m_food.size();) {
        m_food[i].y    += 13.0f * dt;
        m_food[i].life -= dt;
        if (m_food[i].life <= 0.0f || m_food[i].y > floorY - 6.0f) {
            m_food.erase(m_food.begin() + i);
        } else {
            ++i;
        }
    }

    // ---- 气泡上浮
    for (auto& b : m_bubble) {
        b.y -= b.vy * dt;
        b.x += sinf(t * 1.1f + b.phase) * 9.0f * dt;
        if (b.y < -30.0f) {
            b.y = floorY + rand() % 40;                 // 从沙面冒出
            b.x = Rand01() * (float)m_w;
            b.vy = 20.0f + Rand01() * 50.0f;
            b.r  = 1.6f + Rand01() * Rand01() * 8.5f;
        }
        if (b.x < 0.0f) b.x += (float)m_w;
        if (b.x > (float)m_w) b.x -= (float)m_w;
    }

    // ---- 水母缓慢上浮 + 横向漂移
    for (auto& j : m_jelly) {
        j.y -= j.speed * dt;
        j.x += sinf(t * 0.32f + j.phase) * 8.0f * dt;
        if (j.y < -90.0f) {
            j.y = floorY - 30.0f - Rand01() * 120.0f;
            j.x = 60.0f + Rand01() * std::max(40.0f, (float)m_w - 120.0f);
        }
        if (j.x < -70.0f)  j.x = (float)m_w + 60.0f;
        if (j.x > (float)m_w + 70.0f) j.x = -60.0f;
    }

    // ---- 鱼群 boid
    const float R_MOUSE = 168.0f;
    const float M = 110.0f;

    for (size_t i = 0; i < m_fish.size(); ++i) {
        Fish& f = m_fish[i];
        const Species& sp = kSpecies[f.species];
        float ax = 0.0f, ay = 0.0f;

        float sepX = 0.0f, sepY = 0.0f, aliX = 0.0f, aliY = 0.0f, cohX = 0.0f, cohY = 0.0f;
        int cnt = 0;

        for (size_t j = 0; j < m_fish.size(); ++j) {
            if (i == j) continue;
            const Fish& o = m_fish[j];
            if (o.species != f.species) continue;          // 只和同种鱼成群
            const float dx = o.x - f.x;
            const float dy = o.y - f.y;
            const float d2 = dx * dx + dy * dy;
            if (d2 > 150.0f * 150.0f) continue;
            const float d = sqrtf(d2) + 0.001f;
            if (d < 46.0f) { sepX -= dx / d; sepY -= dy / d; }
            if (d < 105.0f) {
                aliX += o.vx; aliY += o.vy;
                cohX += o.x;  cohY += o.y;
                ++cnt;
            }
        }
        ax += sepX * 420.0f;
        ay += sepY * 420.0f;
        if (cnt > 0) {
            const float inv = 1.0f / (float)cnt;
            ax += (aliX * inv - f.vx) * 1.9f;
            ay += (aliY * inv - f.vy) * 1.9f;
            ax += (cohX * inv - f.x) * 0.10f;
            ay += (cohY * inv - f.y) * 0.10f;
        }

        // 回到自己的水层（避免所有鱼挤成一团）
        ay += (f.homeY - f.y) * 1.1f;
        ay -= f.vy * 1.4f;                                // 抑制竖着游，鱼以横向游动为主

        // 躲避鼠标
        if (in.inside) {
            const float dx = f.x - in.mx;
            const float dy = f.y - in.my;
            const float d2 = dx * dx + dy * dy;
            if (d2 < R_MOUSE * R_MOUSE) {
                const float d = sqrtf(d2) + 0.001f;
                float k = 1.0f - d / R_MOUSE;
                k *= k;
                ax += dx / d * 1250.0f * k;
                ay += dy / d * 1250.0f * k;
            }
        }

        // 追鱼食
        if (!m_food.empty()) {
            int best = -1;
            float bestD2 = 560.0f * 560.0f;
            for (size_t k = 0; k < m_food.size(); ++k) {
                const float dx = m_food[k].x - f.x;
                const float dy = m_food[k].y - f.y;
                const float d2 = dx * dx + dy * dy;
                if (d2 < bestD2) { bestD2 = d2; best = (int)k; }
            }
            if (best >= 0) {
                const float dx = m_food[best].x - f.x;
                const float dy = m_food[best].y - f.y;
                const float d = sqrtf(bestD2) + 0.001f;
                ax += dx / d * 520.0f;
                ay += dy / d * 520.0f;
                const float eat = f.size * 0.35f + 15.0f;
                if (bestD2 < eat * eat) {
                    m_food.erase(m_food.begin() + best);
                    f.fed = 1.0f;
                }
            }
        }

        // 只约束上下（水面 / 海床），左右不设墙：鱼可以自由游出画面
        if (f.y < M * 0.65f)      ay += (M * 0.65f - f.y) * 6.0f;
        if (f.y > floorY - 70.0f) ay -= (f.y - (floorY - 70.0f)) * 7.5f;
        // 极弱的左右回中，避免长时间全部漂在同一侧
        ax += (m_w * 0.5f - f.x) * 0.06f;

        // 随机游动
        ax += sinf(t * 0.9f + f.phase) * 24.0f;
        ay += cosf(t * 0.73f + f.phase * 1.7f) * 16.0f;

        f.vx += ax * dt;
        f.vy += ay * dt;

        float s = sqrtf(f.vx * f.vx + f.vy * f.vy);
        const float sMin = sp.speedMin * 0.8f;
        const float sMax = sp.speedMax * (1.0f + 0.6f * f.fed);
        if (s < 1e-3f) { f.vx = sMin; f.vy = 0.0f; s = sMin; }
        if (s > sMax) { f.vx *= sMax / s; f.vy *= sMax / s; s = sMax; }
        else if (s < sMin) { f.vx *= sMin / s; f.vy *= sMin / s; s = sMin; }

        // 竖直方向最多 35% 速度，保证鱼是“横着游”的姿态
        const float vCap = s * 0.35f;
        if (f.vy > vCap)  f.vy = vCap;
        if (f.vy < -vCap) f.vy = -vCap;

        f.x += f.vx * dt;
        f.y += f.vy * dt;

        // 游出画面后从另一侧游回来（方向翻转，看起来是无缝的）
        const float exitX = 120.0f;
        if (f.x < -exitX) {
            f.x = (float)m_w + exitX * 0.5f;
            if (f.vx < 0.0f) f.vx = -f.vx;
        } else if (f.x > (float)m_w + exitX) {
            f.x = -exitX * 0.5f;
            if (f.vx > 0.0f) f.vx = -f.vx;
        }

        f.y = Clampf(f.y, 14.0f, floorY - 24.0f);

        if (f.fed > 0.0f) f.fed = std::max(0.0f, f.fed - dt * 0.7f);
    }

    // ---- 组装实例数据（绘制顺序 = 由远到近）
    m_inst.clear();
    float* p = nullptr;
    const size_t total = m_decor.size() + m_weed.size() + m_bubble.size() + m_jelly.size() +
                         m_fish.size() + m_food.size() + m_weedFront.size();
    m_inst.assign(total * 12, 0.0f);
    p = m_inst.data();

    // 海床装饰（礁石 / 海扇 / 海星 / 贝壳）
    for (const auto& d : m_decor) {
        PushProp(p, d.x, d.y, d.hw, d.hh, d.r, d.g, d.b, d.ang,
                 (float)d.kind, d.phase, 0.97f, d.flag);
    }

    // 水草
    for (const auto& wd : m_weed) {
        PushProp(p, wd.x, wd.y - wd.h * 0.5f, wd.w, wd.h * 0.5f, wd.r, wd.g, wd.b, 0.0f,
                 2.0f, wd.phase, 0.95f, 0.0f);
    }

    // 气泡（最远的水层粒子）
    for (const auto& b : m_bubble) {
        const float wob = 0.85f + 0.15f * sinf(t * 2.0f + b.phase);
        PushProp(p, b.x, b.y, b.r * wob, b.r * wob, 0.55f, 0.88f, 1.0f, 0.0f,
                 1.0f, b.phase, 0.55f, 0.0f);
    }

    // 水母
    for (const auto& j : m_jelly) {
        PushProp(p, j.x, j.y, j.hw, j.hh, j.r, j.g, j.b, 0.0f,
                 8.0f, j.phase, 0.85f, 0.0f);
    }

    // 鱼
    for (const auto& f : m_fish) {
        const Species& sp = kSpecies[f.species];
        const float ang = atan2f(f.vy, f.vx);
        const float halfW = f.size * 0.5f;
        const float halfH = f.size * 0.36f;
        PushProp(p, f.x, f.y, halfW, halfH, sp.r, sp.g, sp.b, ang,
                 0.0f, f.phase, 1.0f, (float)f.species);
    }

    // 鱼食
    for (const auto& fd : m_food) {
        const float a = Clampf(fd.life / 3.0f, 0.0f, 1.0f);
        PushProp(p, fd.x, fd.y, 6.5f, 6.5f, 1.0f, 0.80f, 0.40f, 0.0f,
                 3.0f, fd.life, a, 0.0f);
    }

    // 前景高海草（最后画）
    for (const auto& wd : m_weedFront) {
        PushProp(p, wd.x, wd.y - wd.h * 0.5f, wd.w, wd.h * 0.5f, wd.r, wd.g, wd.b, 0.0f,
                 2.0f, wd.phase, 0.86f, 0.0f);
    }
}

void OceanScene::Render(Renderer& r, const SceneInput& in)
{
    r.BeginOceanBg(in.time);
    r.DrawProps(m_inst.data(), (int)(m_inst.size() / 12), in.time);
}
