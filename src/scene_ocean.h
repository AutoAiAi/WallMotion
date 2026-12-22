// scene_ocean.h —— 捕鱼达人：桌面捕鱼小游戏（鱼群 + 炮台 + 渔网 + 金币计分）
#pragma once
#include "scene.h"
#include "textlayer.h"
#include <memory>
#include <string>
#include <vector>

class Renderer;

class OceanScene : public Scene {
public:
    ~OceanScene() override;
    const wchar_t* Name() const override { return L"捕鱼达人"; }
    const wchar_t* Hint() const override { return L"点击桌面发射渔网捕鱼 · 连续捕获触发连击加成"; }

    void Resize(Renderer& r, int w, int h) override;
    void Update(const SceneInput& in) override;
    void Render(Renderer& r, const SceneInput& in) override;
    void SetDensity(float d) override;

private:
    struct Fish {
        float x, y, vx, vy;
        float size, phase;
        float homeY;          // 习惯水层
        int   species;
    };
    struct Bubble { float x, y, r, vy, phase; };
    struct Weed   { float x, y, h, w, phase; float r, g, b; };
    struct Decor  { float x, y, hw, hh, ang, phase; int kind; float flag; float r, g, b; };
    struct Jelly  { float x, y, phase, speed; float hw, hh; float r, g, b; };
    struct Net {
        float x, y, vx, vy;
        float dist, targetDist;
        float r, maxR;
        float spin, spinV;
        float life;           // 当前状态计时
        int   state;          // 0 飞行 / 1 展开捕获
    };
    struct CoinFly { float x0, y0, x1, y1, t, dur, phase; };
    struct Spark   { float x, y, vx, vy, life, life0, size, r, g, b; };
    struct FloatText { float x, y, vy, life, life0; int style; std::wstring text; };
    struct TextEntry { std::wstring key; TextLayer layer; };

    void  Reset(int w, int h);
    void  SpawnFish(int species, int side, bool anywhere);
    void  FireNet(float mx, float my);
    void  ExplodeNet(Net& n);
    void  CatchFish(size_t idx);
    TextLayer* GetFloatLayer(Renderer& r, const std::wstring& text, int style);
    void  ClearTextCaches();

    float FloorY() const { return (float)m_h * 0.80f; }
    float Rand01();

    // 炮台布局（底座在屏幕底部居中，略高于任务栏）
    float CannonX() const { return (float)m_w * 0.5f; }
    float BaseY()   const { return (float)m_h - 100.0f; }
    float PivotY()  const { return BaseY() - 28.0f; }

    // HUD 布局（Update 里金币飞行的目标点与 Render 共用）
    static constexpr float kHudW   = 340.0f;
    static constexpr float kHudH   = 46.0f;
    static constexpr float kHudTop = 32.0f;
    float HudX() const { return ((float)m_w - kHudW) * 0.5f; }

    std::vector<Fish>      m_fish;
    std::vector<Bubble>    m_bubble;
    std::vector<Weed>      m_weed;
    std::vector<Weed>      m_weedFront;    // 前景高海草（更暗、更大，最后绘制）
    std::vector<Decor>     m_decor;        // 海床装饰：礁石 / 海扇珊瑚 / 海星 / 贝壳
    std::vector<Jelly>     m_jelly;        // 水母（半透明漂浮）
    std::vector<Net>       m_net;
    std::vector<CoinFly>   m_coins;
    std::vector<Spark>     m_sparks;
    std::vector<FloatText> m_floats;
    std::vector<float>     m_inst;

    int      m_w = 1920, m_h = 1080;
    float    m_density = 1.0f;
    unsigned m_rng = 0x1234567u;

    // 游戏状态
    int   m_score = 0, m_coinsGot = 0, m_combo = 0;
    float m_comboTimer = 0.0f, m_comboPulse = 0.0f;
    float m_aimRel = 0.0f;       // 炮管相对「正上方」的偏角（+ 向右）
    float m_fireCd = 0.0f;
    float m_recoil = 0.0f;
    float m_muzzleLife = 0.0f, m_muzzleX = 0.0f, m_muzzleY = 0.0f;
    float m_coinIconX = 0.0f, m_coinIconY = 0.0f;    // HUD 金币图标中心（金币飞行目标）

    // 文本缓存（持有 D3D 资源，析构时释放）
    TextLayer m_lblCoin, m_lblScore;       // 静态标签
    TextLayer m_numCoin, m_numScore;       // 动态数值（变化时重建）
    TextLayer m_comboLayer;                // 连击徽章
    std::wstring m_coinKey, m_scoreKey, m_comboKey;
    std::vector<std::unique_ptr<TextEntry>> m_textCache;
};
