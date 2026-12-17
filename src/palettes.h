// palettes.h —— 配色主题（渐变停靠点 + 背景雾色）
#pragma once
#include <cstdint>

struct RGBf { float r, g, b; };

struct Palette {
    const wchar_t* name;
    int     stops;
    RGBf    color[6];
    RGBf    tint;      // 背景星云雾（线性空间，很大程度被 tonemap 压暗）
};

static const Palette kPalettes[] = {
    // 0 极光：青绿 -> 冰蓝 -> 紫罗兰 -> 洋红
    { L"极光", 5,
      { {0.06f,0.42f,0.62f}, {0.16f,0.92f,0.96f}, {0.42f,0.55f,1.00f},
        {0.82f,0.38f,0.95f}, {1.00f,0.92f,0.88f}, {0,0,0} },
      { 0.0040f, 0.0078f, 0.0182f } },

    // 1 熔岩：深酒红 -> 橙红 -> 琥珀 -> 金白
    { L"熔岩", 5,
      { {0.26f,0.045f,0.09f}, {0.86f,0.22f,0.10f}, {1.00f,0.58f,0.14f},
        {1.00f,0.86f,0.46f}, {1.00f,0.97f,0.90f}, {0,0,0} },
      { 0.0125f, 0.0046f, 0.0030f } },

    // 2 霜月：深蓝 -> 钢蓝 -> 冰白（极简、适合办公）
    { L"霜月", 4,
      { {0.08f,0.14f,0.26f}, {0.34f,0.56f,0.86f}, {0.66f,0.86f,1.00f},
        {0.94f,0.98f,1.00f}, {0,0,0}, {0,0,0} },
      { 0.0030f, 0.0046f, 0.0092f } },

    // 3 霓虹：电蓝 -> 青 -> 品红 -> 紫
    { L"霓虹", 5,
      { {0.10f,0.28f,0.95f}, {0.15f,0.80f,1.00f}, {0.75f,0.30f,1.00f},
        {1.00f,0.30f,0.62f}, {1.00f,0.90f,0.98f}, {0,0,0} },
      { 0.0046f, 0.0042f, 0.0165f } },
};
static const int kPaletteCount = (int)(sizeof(kPalettes) / sizeof(kPalettes[0]));

// 生成 256 级渐变查找表
static inline void BuildPaletteLut(const Palette& p, float lut[256][3])
{
    for (int i = 0; i < 256; ++i) {
        float t = (float)i / 255.0f * (float)(p.stops - 1);
        int   a = (int)t;
        int   b = (a + 1 < p.stops) ? a + 1 : a;
        float f = t - (float)a;
        f = f * f * (3.0f - 2.0f * f);          // smoothstep 插值
        lut[i][0] = p.color[a].r + (p.color[b].r - p.color[a].r) * f;
        lut[i][1] = p.color[a].g + (p.color[b].g - p.color[a].g) * f;
        lut[i][2] = p.color[a].b + (p.color[b].b - p.color[a].b) * f;
    }
}