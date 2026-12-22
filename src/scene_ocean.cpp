#include "scene_ocean.h"
#include "renderer.h"

#include <cmath>
#include <cstdio>
#include <algorithm>

static inline float Clampf(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

namespace {

struct Species {
    int   count;
    float sizeMin, sizeMax;
    float speedMin, speedMax;
    float r, g, b;
    float flag;        // 对应着色器里的鱼种编号
    int   value;       // 捕获金币
};

const Species kSpecies[6] = {
    { 12, 58.0f, 80.0f,  60.0f, 100.0f, 0.16f, 0.52f, 0.96f, 0.0f,  10 },   // 蓝吊
    { 10, 40.0f, 54.0f,  48.0f,  84.0f, 1.00f, 0.42f, 0.10f, 1.0f,  15 },   // 小丑鱼
    { 46, 17.0f, 26.0f,  95.0f, 158.0f, 0.78f, 0.90f, 0.98f, 2.0f,   3 },   // 银鱼群
    {  8, 42.0f, 60.0f,  42.0f,  72.0f, 1.00f, 0.78f, 0.18f, 3.0f,  30 },   // 黄金蝶鱼
    {  2, 150.0f, 190.0f, 62.0f,  92.0f, 0.36f, 0.46f, 0.56f, 4.0f, 100 },  // 鲨鱼
    {  3, 88.0f, 112.0f, 52.0f,  78.0f, 1.00f, 0.72f, 0.16f, 5.0f,  60 },   // 金龙鱼
};
const int kSpeciesCount = 6;

// 各鱼种偏好的水层（0~1 之间，相对于海床高度）
static const float kBandLo[6] = { 0.16f, 0.60f, 0.22f, 0.18f, 0.30f, 0.20f };
static const float kBandHi[6] = { 0.56f, 0.78f, 0.58f, 0.55f, 0.72f, 0.62f };

inline void PushProp(float*& p, float x, float y, float hw, float hh,
                     float r, float g, float b, float ang,
                     float kind, float phase, float alpha, float flag)
{
    p[0] = x;  p[1] = y;  p[2] = hw; p[3] = hh;
    p[4] = r;  p[5] = g;  p[6] = b;  p[7] = ang;
    p[8] = kind; p[9] = phase; p[10] = alpha; p[11] = flag;
    p += 12;
}

// 点到线段的距离（渔网飞行命中检测，防止高速穿过小鱼）
inline float DistPointSeg(float px, float py, float ax, float ay, float bx, float by)
{
    const float abx = bx - ax, aby = by - ay;
    const float apx = px - ax, apy = py - ay;
    const float len2 = abx * abx + aby * aby;
    const float t = len2 > 1e-6f ? Clampf((apx * abx + apy * aby) / len2, 0.0f, 1.0f) : 0.0f;
    const float cx = ax + abx * t, cy = ay + aby * t;
    const float dx = px - cx, dy = py - cy;
    return sqrtf(dx * dx + dy * dy);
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

OceanScene::~OceanScene()
{
    ClearTextCaches();
}

void OceanScene::ClearTextCaches()
{
    m_lblCoin.Release();
    m_lblScore.Release();
    m_numCoin.Release();
    m_numScore.Release();
    m_comboLayer.Release();
    m_coinKey.clear();
    m_scoreKey.clear();
    m_comboKey.clear();
    for (auto& e : m_textCache) e->layer.Release();
    m_textCache.clear();
}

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

void OceanScene::SpawnFish(int species, int side, bool anywhere)
{
    const Species& sp = kSpecies[species];
    const float floorY = FloorY();
    Fish f;
    f.species = species;
    f.size    = sp.sizeMin + Rand01() * (sp.sizeMax - sp.sizeMin);
    f.homeY   = floorY * (kBandLo[species] + Rand01() * (kBandHi[species] - kBandLo[species]));
    f.phase   = Rand01() * 6.2831853f;

    const float topM = 24.0f + f.size * 0.22f;
    const float botM = floorY - 26.0f - f.size * 0.30f;
    if (botM < topM + 40.0f) { /* 极小窗口兜底 */ }
    const float spd = sp.speedMin + Rand01() * (sp.speedMax - sp.speedMin);

    if (anywhere) {
        f.x = f.size + 24.0f + Rand01() * std::max(40.0f, (float)m_w - 2.0f * f.size - 48.0f);
        f.y = Clampf(f.homeY + (Rand01() - 0.5f) * 120.0f, topM, std::max(topM, botM));
        f.vx = (Rand01() < 0.5f ? -1.0f : 1.0f) * spd;
        f.vy = (Rand01() - 0.5f) * spd * 0.16f;
    } else {
        if (side == 0) side = (Rand01() < 0.5f) ? -1 : 1;
        f.x = (side < 0) ? -(f.size * 0.75f + 24.0f) : ((float)m_w + f.size * 0.75f + 24.0f);
        f.y = Clampf(f.homeY + (Rand01() - 0.5f) * 130.0f, topM, std::max(topM, botM));
        f.vx = (side < 0 ? 1.0f : -1.0f) * spd;
        f.vy = (Rand01() - 0.5f) * spd * 0.18f;
    }
    m_fish.push_back(f);
}

void OceanScene::Reset(int w, int h)
{
    m_rng = 0x1234567u;
    m_fish.clear();
    m_bubble.clear();
    m_weed.clear();
    m_weedFront.clear();
    m_decor.clear();
    m_jelly.clear();
    m_net.clear();
    m_coins.clear();
    m_sparks.clear();
    m_floats.clear();
    m_aimRel = 0.0f;
    m_fireCd = 0.0f;
    m_recoil = 0.0f;
    m_muzzleLife = 0.0f;
    m_combo = 0;
    m_comboTimer = 0.0f;
    m_comboPulse = 0.0f;
    m_coinIconX = HudX() + 30.0f;
    m_coinIconY = kHudTop + kHudH * 0.5f;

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
        int n = (int)((float)kSpecies[s].count * m_density + 0.5f);
        if (n < 1) n = 1;
        for (int i = 0; i < n; ++i) SpawnFish(s, 0, true);
    }

    m_inst.reserve(4096 * 12);
}

void OceanScene::FireNet(float mx, float my)
{
    const float px = CannonX(), py = PivotY();
    float ang = atan2f(mx - px, -(my - py));       // 0 = 正上方，正 = 向右
    ang = Clampf(ang, -1.25f, 1.25f);
    const float dx = sinf(ang), dy = -cosf(ang);
    const float clickDist = sqrtf((mx - px) * (mx - px) + (my - py) * (my - py));
    const float dist = Clampf(clickDist, 150.0f, (float)m_h * 1.25f);

    const float muzzleX = px + dx * 80.0f, muzzleY = py + dy * 80.0f;
    // 目标点沿瞄准方向，并约束在屏幕内
    float tx = muzzleX + dx * dist;
    float ty = muzzleY + dy * dist;
    tx = Clampf(tx, 14.0f, (float)m_w - 14.0f);
    ty = Clampf(ty, 14.0f, (float)m_h - 130.0f);

    float ndx = tx - muzzleX, ndy = ty - muzzleY;
    const float tlen = sqrtf(ndx * ndx + ndy * ndy);
    if (tlen < 30.0f) return;

    Net n;
    n.x = muzzleX; n.y = muzzleY;
    n.vx = ndx / tlen * 1550.0f;
    n.vy = ndy / tlen * 1550.0f;
    n.dist = 0.0f; n.targetDist = tlen;
    n.r = 15.0f; n.maxR = 78.0f;
    n.spin = Rand01() * 6.2831853f;
    n.spinV = (Rand01() < 0.5f ? -1.0f : 1.0f) * 8.5f;
    n.life = 0.0f;
    n.state = 0;
    m_net.push_back(n);

    m_fireCd = 0.15f;
    m_recoil = 1.0f;
    m_muzzleLife = 1.0f;
    m_muzzleX = muzzleX;
    m_muzzleY = muzzleY;
    m_aimRel = ang;
}

void OceanScene::CatchFish(size_t idx)
{
    if (idx >= m_fish.size()) return;
    const Fish& f = m_fish[idx];
    const int s = f.species;
    const float px = f.x, py = f.y, sz = f.size;
    const int value = kSpecies[s].value;

    // 连击：3.2 秒内连续捕获不断连，每层 +10%（最多 +100%）
    if (m_comboTimer > 0.0f) m_combo++; else m_combo = 1;
    m_comboTimer = 3.2f;
    m_comboPulse = 1.0f;
    const int multSteps = std::min(m_combo - 1, 10);
    const int reward = (int)std::floor((double)value * (1.0 + 0.1 * multSteps) + 0.5);
    // 金币按连击每层 +10% 结算；得分按连击倍数（×1、×2、×3…）累加，连击越高分越高
    m_coinsGot += reward;
    m_score    += value * std::min(m_combo, 20);

    // 飘字
    FloatText ft;
    ft.x = px; ft.y = py - sz * 0.22f;
    ft.vy = 40.0f + Rand01() * 18.0f;
    ft.life = ft.life0 = 0.95f;
    ft.style = (value >= 60) ? 1 : 0;
    wchar_t buf[32];
    swprintf(buf, 32, L"+%d", reward);
    ft.text = buf;
    m_floats.push_back(ft);
    if (m_floats.size() > 48) m_floats.erase(m_floats.begin());

    // 金币飞向 HUD 金币图标
    const int nCoins = std::min(4, 1 + (value >= 60 ? 2 : (value >= 25 ? 1 : 0)));
    const float hudCoinX = (m_coinIconX > 0.0f) ? m_coinIconX : (HudX() + 30.0f);
    const float hudCoinY = (m_coinIconY > 0.0f) ? m_coinIconY : (kHudTop + kHudH * 0.5f);
    for (int i = 0; i < nCoins; ++i) {
        CoinFly cf;
        cf.x0 = px + (Rand01() - 0.5f) * sz * 0.28f;
        cf.y0 = py + (Rand01() - 0.5f) * sz * 0.18f;
        cf.x1 = hudCoinX; cf.y1 = hudCoinY;
        cf.t  = -0.06f * (float)i;
        cf.dur = 0.55f + 0.25f * Rand01();
        cf.phase = Rand01() * 6.2831853f;
        m_coins.push_back(cf);
    }

    // 捕获星芒
    const int nSparks = (value >= 60) ? 22 : 12;
    for (int i = 0; i < nSparks; ++i) {
        Spark sp;
        const float a = Rand01() * 6.2831853f;
        const float spd = 60.0f + Rand01() * (value >= 60 ? 240.0f : 150.0f);
        sp.x = px; sp.y = py;
        sp.vx = cosf(a) * spd;
        sp.vy = sinf(a) * spd - 30.0f;
        sp.life = sp.life0 = 0.45f + Rand01() * 0.35f;
        sp.size = 9.0f + Rand01() * 10.0f;
        if (s == 4)      { sp.r = 0.65f; sp.g = 0.88f; sp.b = 1.00f; }
        else if (s == 5) { sp.r = 1.00f; sp.g = 0.86f; sp.b = 0.34f; }
        else             { sp.r = 1.00f; sp.g = 0.82f + 0.15f * Rand01(); sp.b = 0.35f + 0.30f * Rand01(); }
        m_sparks.push_back(sp);
    }

    // 原位置补一条同种鱼（从屏幕边缘游入），保持鱼群数量稳定
    SpawnFish(s, 0, false);
    m_fish[idx] = m_fish.back();
    m_fish.pop_back();
}

void OceanScene::ExplodeNet(Net& n)
{
    n.state = 1;
    n.life  = 0.0f;
    n.r     = 16.0f;
    n.spinV *= 1.6f;

    const float R = n.maxR;
    std::vector<size_t> caught;
    caught.reserve(8);
    for (size_t i = 0; i < m_fish.size(); ++i) {
        const Fish& f = m_fish[i];
        const float dx = f.x - n.x, dy = f.y - n.y;
        const float rr = R + f.size * 0.36f;
        if (dx * dx + dy * dy <= rr * rr) caught.push_back(i);
    }

    // 网外附近的鱼受惊散开
    const float range = R * 2.3f + 90.0f;
    for (size_t i = 0; i < m_fish.size(); ++i) {
        bool isCaught = false;
        for (size_t k : caught) if (k == i) { isCaught = true; break; }
        if (isCaught) continue;
        Fish& f = m_fish[i];
        const float dx = f.x - n.x, dy = f.y - n.y;
        const float d2 = dx * dx + dy * dy;
        if (d2 < range * range && d2 > 1.0f) {
            const float d = sqrtf(d2);
            float k = 1.0f - d / range;
            k *= k;
            f.vx += dx / d * 420.0f * k;
            f.vy += dy / d * 320.0f * k;
        }
    }

    for (size_t k = 0; k < caught.size(); ++k) CatchFish(caught[k]);

    // 爆破星点
    for (int i = 0; i < 10; ++i) {
        Spark sp;
        const float a = Rand01() * 6.2831853f;
        const float spd = 90.0f + Rand01() * 200.0f;
        sp.x = n.x + cosf(a) * 10.0f; sp.y = n.y + sinf(a) * 10.0f;
        sp.vx = cosf(a) * spd; sp.vy = sinf(a) * spd;
        sp.life = sp.life0 = 0.30f + Rand01() * 0.28f;
        sp.size = 8.0f + Rand01() * 9.0f;
        sp.r = 0.55f; sp.g = 0.92f; sp.b = 1.0f;
        m_sparks.push_back(sp);
    }
}

TextLayer* OceanScene::GetFloatLayer(Renderer& r, const std::wstring& text, int style)
{
    std::wstring key;
    key.reserve(text.size() + 2);
    key.push_back(style == 1 ? L'B' : L'N');
    key += text;
    for (auto& e : m_textCache)
        if (e->key == key) return &e->layer;
    if (!r.Device() || m_textCache.size() >= 160) return nullptr;

    std::unique_ptr<TextEntry> e(new TextEntry());
    e->key = key;
    const int fontPx = (style == 1) ? 30 : 22;
    const float cr = 1.0f;
    const float cg = (style == 1) ? 0.86f : 0.92f;
    const float cb = (style == 1) ? 0.34f : 0.48f;
    e->layer.Build(r.Device(), text.c_str(), fontPx, 420, 1, cr, cg, cb, true, false);
    TextLayer* out = &e->layer;
    m_textCache.push_back(std::move(e));
    return out;
}

void OceanScene::Update(const SceneInput& in)
{
    if (m_fish.empty() && m_weed.empty()) Reset(m_w, m_h);

    float dt = Clampf(in.dt, 0.0f, 0.05f);
    if (dt <= 0.0f) return;
    const float t = in.time;
    const float floorY = FloorY();

    const float pivotX = CannonX(), pivotY = PivotY();
    const float baseY  = BaseY();

    // ---- 炮管朝向：跟随鼠标平滑转动（限制在左右 ±72° 内）
    if (in.inside) {
        float ang = atan2f(in.mx - pivotX, -(in.my - pivotY));
        ang = Clampf(ang, -1.25f, 1.25f);
        m_aimRel += (ang - m_aimRel) * Clampf(dt * 17.0f, 0.0f, 1.0f);
    }

    m_fireCd = std::max(0.0f, m_fireCd - dt);
    m_recoil *= expf(-dt * 9.0f);
    if (m_recoil < 0.002f) m_recoil = 0.0f;
    m_muzzleLife = std::max(0.0f, m_muzzleLife - dt / 0.15f);

    // ---- 左键点击：朝点击位置发射渔网
    if (in.clicked && in.inside && m_fireCd <= 0.0f && m_net.size() < 12) {
        FireNet(in.mx, in.my);
    }

    // ---- 连击计时
    if (m_comboTimer > 0.0f) {
        m_comboTimer -= dt;
        if (m_comboTimer <= 0.0f) { m_comboTimer = 0.0f; m_combo = 0; }
    }
    m_comboPulse = std::max(0.0f, m_comboPulse - dt * 3.2f);

    // ---- 渔网：飞行 → 命中 / 到达目标 → 展开捕获
    for (size_t i = 0; i < m_net.size();) {
        Net& n = m_net[i];
        n.spin += n.spinV * dt;
        n.life += dt;
        bool dead = false;
        if (n.state == 0) {
            const float nx = n.x + n.vx * dt;
            const float ny = n.y + n.vy * dt;
            const float step = sqrtf((nx - n.x) * (nx - n.x) + (ny - n.y) * (ny - n.y));
            bool hit = false;
            for (const auto& f : m_fish) {
                const float rr = f.size * 0.38f + 17.0f;
                if (DistPointSeg(f.x, f.y, n.x, n.y, nx, ny) <= rr) { hit = true; break; }
            }
            n.x = nx; n.y = ny;
            n.dist += step;
            const bool out = n.x < -60.0f || n.x > (float)m_w + 60.0f ||
                             n.y < -60.0f || n.y > (float)m_h + 60.0f;
            if (hit || n.dist >= n.targetDist || n.life > 1.6f || out) {
                n.x = Clampf(n.x, 20.0f, (float)m_w - 20.0f);
                n.y = Clampf(n.y, 20.0f, floorY - 8.0f);
                ExplodeNet(n);
            }
        } else {
            const float k = Clampf(n.life / 0.26f, 0.0f, 1.0f);
            const float e = 1.0f - (1.0f - k) * (1.0f - k) * (1.0f - k);
            n.r = 16.0f + (n.maxR - 16.0f) * e;
            if (n.life >= 0.40f) dead = true;
        }
        if (dead) m_net.erase(m_net.begin() + i); else ++i;
    }

    // ---- 气泡上浮
    for (auto& b : m_bubble) {
        b.y -= b.vy * dt;
        b.x += sinf(t * 1.1f + b.phase) * 9.0f * dt;
        if (b.y < -30.0f) {
            b.y = floorY + (float)(rand() % 40);       // 从沙面冒出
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

        // 只约束上下（水面 / 海床），左右不设墙：鱼可以自由游出画面
        const float topM = 24.0f + f.size * 0.22f;
        const float botM = floorY - 26.0f - f.size * 0.30f;
        if (f.y < topM) ay += (topM - f.y) * 6.0f;
        if (f.y > botM) ay -= (f.y - botM) * 7.5f;
        // 极弱的左右回中，避免长时间全部漂在同一侧
        ax += (m_w * 0.5f - f.x) * 0.06f;

        // 随机游动
        ax += sinf(t * 0.9f + f.phase) * 24.0f;
        ay += cosf(t * 0.73f + f.phase * 1.7f) * 16.0f;

        f.vx += ax * dt;
        f.vy += ay * dt;

        float s = sqrtf(f.vx * f.vx + f.vy * f.vy);
        const float sMin = sp.speedMin * 0.8f;
        const float sMax = sp.speedMax;
        if (s < 1e-3f) { f.vx = sMin; f.vy = 0.0f; s = sMin; }
        if (s > sMax) { f.vx *= sMax / s; f.vy *= sMax / s; s = sMax; }
        else if (s < sMin) { f.vx *= sMin / s; f.vy *= sMin / s; s = sMin; }

        // 竖直方向最多 35% 速度，保证鱼是“横着游”的姿态
        const float vCap = s * 0.35f;
        if (f.vy > vCap)  f.vy = vCap;
        if (f.vy < -vCap) f.vy = -vCap;

        f.x += f.vx * dt;
        f.y += f.vy * dt;

        // 游出画面后从另一侧游回来
        const float exitX = 70.0f + f.size * 0.65f;
        if (f.x < -exitX) {
            f.x = (float)m_w + exitX * 0.65f;
            if (f.vx < 0.0f) f.vx = -f.vx;
        } else if (f.x > (float)m_w + exitX) {
            f.x = -exitX * 0.65f;
            if (f.vx > 0.0f) f.vx = -f.vx;
        }

        f.y = Clampf(f.y, topM, std::max(topM, botM));
    }

    // ---- 金币飞行
    for (size_t i = 0; i < m_coins.size();) {
        m_coins[i].t += dt;
        if (m_coins[i].t >= m_coins[i].dur) m_coins.erase(m_coins.begin() + i);
        else ++i;
    }
    // ---- 火花
    for (size_t i = 0; i < m_sparks.size();) {
        Spark& s = m_sparks[i];
        s.life -= dt;
        if (s.life <= 0.0f) { m_sparks.erase(m_sparks.begin() + i); continue; }
        s.x += s.vx * dt;
        s.y += s.vy * dt;
        s.vx *= expf(-dt * 2.4f);
        s.vy = s.vy * expf(-dt * 2.0f) + 55.0f * dt;
        ++i;
    }
    // ---- 飘字
    for (size_t i = 0; i < m_floats.size();) {
        FloatText& f = m_floats[i];
        f.life -= dt;
        if (f.life <= 0.0f) { m_floats.erase(m_floats.begin() + i); continue; }
        f.y -= f.vy * dt;
        f.vy *= expf(-dt * 1.1f);
        ++i;
    }

    // ---- 组装实例数据（绘制顺序 = 由远到近）
    m_inst.clear();
    float* p = nullptr;
    const size_t total = m_decor.size() + m_weed.size() + m_bubble.size() + m_jelly.size() +
                         m_fish.size() + m_net.size() + m_coins.size() + m_sparks.size() +
                         m_weedFront.size() + 5;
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

    // 渔网（飞行中的小网团 / 展开的大网）
    for (const auto& n : m_net) {
        float alpha = 1.0f;
        if (n.state == 1) alpha = Clampf(1.0f - (n.life - 0.24f) / 0.16f, 0.0f, 1.0f);
        PushProp(p, n.x, n.y, n.r, n.r, 0.72f, 0.95f, 1.0f, 0.0f,
                 11.0f, n.spin, alpha, n.state == 1 ? 1.0f : 0.0f);
    }

    // 飞向计分板的金币
    for (const auto& c : m_coins) {
        if (c.t < 0.0f) continue;
        const float u = Clampf(c.t / c.dur, 0.0f, 1.0f);
        const float e = u * u * (3.0f - 2.0f * u);
        const float mxp = (c.x0 + c.x1) * 0.5f;
        const float myp = std::min(c.y0, c.y1) - 70.0f;
        const float iu = 1.0f - e;
        const float x = iu * iu * c.x0 + 2.0f * iu * e * mxp + e * e * c.x1;
        const float y = iu * iu * c.y0 + 2.0f * iu * e * myp + e * e * c.y1;
        const float sz = 16.0f - 3.0f * e;
        PushProp(p, x, y, sz, sz, 1.0f, 0.86f, 0.40f, 0.0f,
                 13.0f, c.phase, 1.0f, 0.0f);
    }

    // 星芒
    for (const auto& s : m_sparks) {
        const float k = Clampf(s.life / s.life0, 0.0f, 1.0f);
        const float sz = s.size * (0.45f + 0.55f * k);
        PushProp(p, s.x, s.y, sz, sz, s.r, s.g, s.b, 0.0f,
                 14.0f, 0.0f, k, 0.0f);
    }

    // 前景高海草
    for (const auto& wd : m_weedFront) {
        PushProp(p, wd.x, wd.y - wd.h * 0.5f, wd.w, wd.h * 0.5f, wd.r, wd.g, wd.b, 0.0f,
                 2.0f, wd.phase, 0.86f, 0.0f);
    }

    // ---- 炮台（投影 / 能量光晕 → 底座 → 炮管压在底座上方，指向鼠标）
    {
        const float dx = sinf(m_aimRel), dy = -cosf(m_aimRel);
        // 落地柔影 + 底座外溢青色光晕（衬在底座后面）
        PushProp(p, pivotX, baseY + 40.0f, 108.0f, 21.0f, 0.01f, 0.04f, 0.08f, 0.0f,
                 15.0f, 0.0f, 1.0f, 0.0f);
        PushProp(p, pivotX, baseY - 8.0f, 140.0f, 94.0f, 0.16f, 0.58f, 0.95f, 0.0f,
                 16.0f, 0.0f, 1.0f, 0.0f);
        PushProp(p, pivotX, baseY - 6.0f, 88.0f, 50.0f, 0.22f, 0.52f, 0.90f, 0.0f,
                 10.0f, 0.0f, 1.0f, 0.0f);
        const float bLen = 56.0f;
        const float bx = pivotX + dx * (bLen * 0.42f - m_recoil * 12.0f);
        const float by = pivotY + dy * (bLen * 0.42f - m_recoil * 12.0f);
        PushProp(p, bx, by, bLen, 17.0f, 0.26f, 0.56f, 0.92f, m_aimRel - 1.5707963f,
                 9.0f, 0.0f, 1.0f, 0.0f);
        if (m_muzzleLife > 0.0f) {
            const float mf = Clampf(m_muzzleLife, 0.0f, 1.0f);
            const float sz = 22.0f + 20.0f * (1.0f - mf);
            PushProp(p, m_muzzleX, m_muzzleY, sz, sz, 0.55f, 0.92f, 1.0f, 0.0f,
                     14.0f, 0.0f, mf, 0.0f);
        }
    }

    // ---- 鼠标准星
    if (in.inside) {
        PushProp(p, in.mx, in.my, 24.0f, 24.0f, 0.62f, 0.94f, 1.0f, 0.0f,
                 12.0f, t * 0.8f, 0.85f, 0.0f);
    }
}

void OceanScene::Render(Renderer& r, const SceneInput& in)
{
    r.BeginOceanBg(in.time);
    r.DrawProps(m_inst.data(), (int)(m_inst.size() / 12), in.time);

    ID3D11Device* dev = r.Device();
    if (!dev) return;

    // ---- 顶部计分 HUD
    const float hx = HudX(), hy = kHudTop;
    r.DrawRoundRect(hx, hy, kHudW, kHudH, kHudH * 0.5f,
                    0.02f, 0.09f, 0.17f, 0.66f,
                    0.05f, 0.16f, 0.28f, 0.62f,
                    1.5f, 0.35f, 0.78f, 1.0f, 0.50f);

    // 标签：拆成独立文本层，避免测量误差导致末字被裁
    if (!m_lblCoin.srv) m_lblCoin.Build(dev, L"金币", 15, 120, 0, 0.70f, 0.86f, 1.00f, true, false);
    if (!m_lblScore.srv) m_lblScore.Build(dev, L"得分", 15, 120, 0, 0.70f, 0.86f, 1.00f, true, false);

    // 数值（变化时才重建贴图）
    wchar_t nb[32];
    swprintf(nb, 32, L"%d", m_coinsGot);
    if (m_coinKey != nb) {
        m_coinKey = nb;
        m_numCoin.Build(dev, nb, 22, 160, 0, 1.00f, 0.90f, 0.46f, true, false);
    }
    swprintf(nb, 32, L"%d", m_score);
    if (m_scoreKey != nb) {
        m_scoreKey = nb;
        m_numScore.Build(dev, nb, 22, 160, 0, 1.00f, 0.98f, 0.88f, true, false);
    }

    // 整行动态居中：金币图标 + 金币数值 | 得分数值
    const float gapIcon = 9.0f, gapLN = 6.0f, gapZone = 18.0f, divW = 1.5f;
    const float wCoinZone  = 26.0f + gapIcon + (float)m_lblCoin.w + gapLN + (float)m_numCoin.w;
    const float wScoreZone = (float)m_lblScore.w + gapLN + (float)m_numScore.w;
    const float total = wCoinZone + gapZone + divW + gapZone + wScoreZone;
    float cursor = hx + (kHudW - total) * 0.5f;
    if (cursor < hx + 12.0f) cursor = hx + 12.0f;
    const float cy = hy + kHudH * 0.5f;

    const float coinX = cursor + 13.0f, coinY = cy;
    m_coinIconX = coinX; m_coinIconY = coinY;
    r.DrawRoundRect(coinX - 13.0f, coinY - 13.0f, 26.0f, 26.0f, 13.0f,
                    1.00f, 0.86f, 0.36f, 1.0f, 0.96f, 0.64f, 0.12f, 1.0f,
                    1.6f, 1.0f, 0.95f, 0.62f, 0.90f);
    r.DrawRoundRect(coinX - 7.0f, coinY - 7.0f, 14.0f, 14.0f, 7.0f,
                    0.88f, 0.56f, 0.10f, 0.78f, 0.80f, 0.46f, 0.06f, 0.78f);
    cursor += 26.0f + gapIcon;

    if (m_lblCoin.srv) {
        r.DrawText(m_lblCoin, cursor, hy + (kHudH - (float)m_lblCoin.h) * 0.5f + 1.0f, 1.0f);
        cursor += (float)m_lblCoin.w + gapLN;
    }
    if (m_numCoin.srv) {
        r.DrawText(m_numCoin, cursor, hy + (kHudH - (float)m_numCoin.h) * 0.5f + 1.0f, 1.0f);
        cursor += (float)m_numCoin.w + gapZone;
    } else {
        cursor += gapZone;
    }
    r.DrawRoundRect(cursor, hy + 13.0f, divW, 20.0f, 0.75f, 0.55f, 0.78f, 0.95f, 0.28f);
    cursor += divW + gapZone;
    if (m_lblScore.srv) {
        r.DrawText(m_lblScore, cursor, hy + (kHudH - (float)m_lblScore.h) * 0.5f + 1.0f, 1.0f);
        cursor += (float)m_lblScore.w + gapLN;
    }
    if (m_numScore.srv) {
        r.DrawText(m_numScore, cursor, hy + (kHudH - (float)m_numScore.h) * 0.5f + 1.0f, 1.0f);
    }

    // 连击徽章
    if (m_combo >= 2 && m_comboTimer > 0.0f) {
        wchar_t cb[64];
        swprintf(cb, 64, L"连击×%d", m_combo);
        if (m_comboKey != cb) {
            m_comboKey = cb;
            m_comboLayer.Build(dev, cb, 20, 500, 1, 1.00f, 0.70f, 0.28f, true, false);
        }
        const float cw = 132.0f;
        const float bh = 34.0f;
        const float bx = hx + (kHudW - cw) * 0.5f;
        const float by = hy + kHudH + 8.0f;
        const float pulse = Clampf(m_comboPulse, 0.0f, 1.0f);
        r.DrawRoundRect(bx, by, cw, bh, bh * 0.5f,
                        0.20f + 0.12f * pulse, 0.08f, 0.02f, 0.72f + 0.18f * pulse,
                        0.32f + 0.15f * pulse, 0.12f, 0.03f, 0.70f + 0.18f * pulse,
                        1.4f + pulse * 1.4f, 1.00f, 0.72f, 0.28f, 0.85f);
        if (m_comboLayer.srv) {
            const float ty = by + (bh - (float)m_comboLayer.h) * 0.5f + 1.0f;
            r.DrawText(m_comboLayer, bx + (cw - (float)m_comboLayer.w) * 0.5f, ty, 1.0f);
        }
    }

    // ---- 飘字（+金币 / 大鱼奖励）
    for (const auto& ft : m_floats) {
        if (ft.life <= 0.0f) continue;
        TextLayer* L = GetFloatLayer(r, ft.text, ft.style);
        if (!L || !L->srv) continue;
        const float k = Clampf(ft.life / ft.life0, 0.0f, 1.0f);
        const float alpha = (k < 0.35f) ? (k / 0.35f) : 1.0f;
        const float x = ft.x - (float)L->w * 0.5f;
        const float y = ft.y - (float)L->h * 0.5f;
        r.DrawText(*L, x, y, alpha);
    }
}
