// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
#pragma once
#include <gdiplus.h>
#include <cmath>
#include <initializer_list>
#include <vector>

namespace whaleart {

using namespace Gdiplus;

static const float kCX = 170.0f;
static const float kBaseY = 297.0f;
static const float kPi = 3.14159265358979f;

// ---- 可调节的动画姿态（所有字段都由外部按动画配置填好）
struct Pose {
    float t = 0.0f;          // 动画时间（秒，已乘速度；暂停时保持不变）
    float amp = 1.0f;        // 动作幅度倍率（0.2 ～ 2.0）
    float tilt = 0.0f;       // 整体左右倾斜（度，绕脚底）
    float headTilt = 0.0f;   // 头部歪头（度，绕脖子）
    float squash = 0.0f;     // 起跳压扁/拉长（-0.15 ～ 0.15）
    float lookX = 0.0f;      // 瞳孔左右（-1 ～ 1）
    float lookY = 0.0f;      // 瞳孔上下（-1 ～ 1）
    float blink = 0.0f;      // 0 睁开 ～ 1 闭合
    float happy = 0.0f;      // 被摸头/喂食时：开心眯眼
    float sleep = 0.0f;      // 睡着
    float mouth = 0.0f;      // 额外张嘴 0 ～ 1
    float arm = 0.0f;        // 手/咖啡杯上下（-1 ～ 1）
    float tail = 0.0f;       // 尾巴摆动（-1 ～ 1）
    float hair = 0.0f;       // 头发飘动（-1 ～ 1）
    float fin = 0.0f;        // 耳鳍扇动（-1 ～ 1）
    float steam = 0.0f;      // 咖啡热气（0 ～ 1，外部按时间算好）
    bool breath = true;      // 呼吸起伏
    bool hairOn = true;      // 头发飘动
    bool tailOn = true;      // 尾巴摆动
    bool blinkOn = true;     // 眨眼
    bool finOn = true;       // 耳鳍扇动
    bool steamOn = true;     // 咖啡热气
};

namespace detail {

inline Color C(int a, int r, int g, int b) {
    return Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b);
}
inline float Sat(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }
inline float Lerp(float a, float b, float k) { return a + (b - a) * k; }

// ---- 路径：通过控制点生成贯穿的样条（闭合时首尾自动衔接）
typedef std::initializer_list<PointF> Pts;

inline void AddClosed(GraphicsPath& p, Pts pts, float tension = 0.5f) {
    std::vector<PointF> v(pts);
    v.push_back(v.front());
    p.AddCurve(v.data(), (INT)v.size(), tension);
    p.CloseFigure();
}
inline void AddOpen(GraphicsPath& p, Pts pts, float tension = 0.5f) {
    std::vector<PointF> v(pts);
    p.AddCurve(v.data(), (INT)v.size(), tension);
}
inline void FillSolid(Graphics& g, const GraphicsPath& p, Color c) {
    SolidBrush b(c);
    g.FillPath(&b, &p);
}
inline void Stroke(Graphics& g, const GraphicsPath& p, Color c, float w) {
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &p);
}
// 临时曲线引用：允许直接写 Stroke(g, Open({...}, 0.5f), color, width)
struct OpenRef { const PointF* data; int n; float tension; };
inline OpenRef Open(std::initializer_list<PointF> pts, float tension = 0.5f) {
    return OpenRef{ pts.begin(), (int)pts.size(), tension };
}
inline void Stroke(Graphics& g, const OpenRef& r, Color c, float w) {
    GraphicsPath p;
    p.AddCurve(r.data, r.n, r.tension);
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &p);
}
inline void StrokeStraight(Graphics& g, float x0, float y0, float x1, float y1, Color c, float w) {
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawLine(&pen, x0, y0, x1, y1);
}

// 垂直渐变填充（y0 顶部色 → y1 底部色）
inline void FillVGrad(Graphics& g, const GraphicsPath& p, float y0, float y1, Color c0, Color c1) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), c0, c1);
    g.FillPath(&br, &p);
}
// 多段渐变：只取首尾两色做整段渐变，中间色由调用方叠加半透明云层实现（避免分段拼接的接缝）
inline void FillVGradN(Graphics& g, const GraphicsPath& p, float y0, float y1,
                       const Color* cols, const float* pos, int n) {
    (void)pos;
    if (n <= 0) return;
    FillVGrad(g, p, y0, y1, cols[0], cols[n - 1]);
}
// 在指定纵向区间叠加一层透明渐变（配合已设置的剪切区，用于发尾青色、暗部等）
inline void OverlayBand(Graphics& g, float y0, float y1, Color c0, Color c1) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), c0, c1);
    br.SetWrapMode(WrapModeTileFlipY);
    g.FillRectangle(&br, -2000.0f, y0, 5000.0f, y1 - y0);
}
inline void FillEllipseC(Graphics& g, float cx, float cy, float rx, float ry, Color c) {
    SolidBrush b(c);
    g.FillEllipse(&b, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
}
inline void FillEllipseGradC(Graphics& g, float cx, float cy, float rx, float ry, Color cTop, Color cBot) {
    LinearGradientBrush br(PointF(cx, cy - ry), PointF(cx, cy + ry), cTop, cBot);
    g.FillEllipse(&br, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
}
inline void DrawCircle(Graphics& g, float cx, float cy, float r, Color fill, Color line, float lw) {
    GraphicsPath p;
    p.AddEllipse(cx - r, cy - r, r * 2.0f, r * 2.0f);
    FillSolid(g, p, fill);
    if (lw > 0.0f) Stroke(g, p, line, lw);
}
inline void DrawEllipse(Graphics& g, float cx, float cy, float rx, float ry, float rotDeg,
                        Color fill, Color line, float lw) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    if (rotDeg != 0.0f) g.RotateTransform(rotDeg);
    GraphicsPath p;
    p.AddEllipse(-rx, -ry, rx * 2.0f, ry * 2.0f);
    FillSolid(g, p, fill);
    if (lw > 0.0f) Stroke(g, p, line, lw);
    g.Restore(st);
}
inline void AddRoundRect(GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (r <= 0.0f) { p.AddRectangle(RectF(x, y, w, h)); return; }
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180.0f, 90.0f);
    p.AddArc(x + w - d, y, d, d, 270.0f, 90.0f);
    p.AddArc(x + w - d, y + h - d, d, d, 0.0f, 90.0f);
    p.AddArc(x, y + h - d, d, d, 90.0f, 90.0f);
    p.CloseFigure();
}
// 四角星（裙摆金色小星星）
inline void Star4(Graphics& g, float cx, float cy, float r, Color c, float rotDeg = 0.0f) {
    const float k = 0.30f;
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.RotateTransform(rotDeg);
    GraphicsPath p;
    const PointF pts[8] = {
        PointF(0.0f, -r), PointF(r * k, -r * k), PointF(r, 0.0f), PointF(r * k, r * k),
        PointF(0.0f, r), PointF(-r * k, r * k), PointF(-r, 0.0f), PointF(-r * k, -r * k)
    };
    p.AddPolygon(pts, 8);
    FillSolid(g, p, c);
    g.Restore(st);
}

// ================================================================ 配色（取自原画）
static const Color kHairDeep   = C(255, 62, 76, 130);
static const Color kHairTop    = C(255, 74, 88, 146);
static const Color kHairMid    = C(255, 92, 112, 170);
static const Color kHairLow    = C(255, 110, 152, 202);
static const Color kHairTip    = C(255, 146, 203, 236);
static const Color kHairLine   = C(200, 44, 56, 100);
static const Color kHairShine  = C(150, 184, 208, 242);
static const Color kSkinTop    = C(255, 255, 238, 228);
static const Color kSkinBot    = C(255, 251, 219, 202);
static const Color kSkinLine   = C(200, 196, 138, 122);
static const Color kBlush      = C(145, 246, 160, 150);
static const Color kBlushLine  = C(150, 228, 122, 118);
static const Color kDressTop   = C(255, 68, 72, 104);
static const Color kDressMid   = C(255, 55, 58, 88);
static const Color kDressDark  = C(255, 41, 43, 70);
static const Color kDressLine  = C(205, 28, 30, 50);
static const Color kDressLight = C(255, 90, 96, 136);
static const Color kApronTop   = C(255, 252, 248, 243);
static const Color kApronBot   = C(255, 236, 228, 224);
static const Color kLaceFill   = C(255, 250, 247, 244);
static const Color kLaceLine   = C(200, 186, 182, 198);
static const Color kApronLine  = C(185, 176, 170, 188);
static const Color kGold       = C(240, 190, 164, 126);
static const Color kGoldLight  = C(255, 228, 208, 172);
static const Color kGoldDark   = C(215, 118, 100, 74);
static const Color kBowTop     = C(255, 154, 194, 230);
static const Color kBowBot     = C(255, 96, 142, 192);
static const Color kBowLine    = C(215, 52, 92, 140);
static const Color kFinTop     = C(255, 74, 84, 124);
static const Color kFinBot     = C(255, 44, 50, 82);
static const Color kFinBelly   = C(245, 186, 186, 208);
static const Color kFinBellySh = C(225, 146, 148, 176);
static const Color kFinLine    = C(225, 24, 28, 48);
static const Color kTailTop    = C(255, 84, 98, 138);
static const Color kTailMid    = C(255, 70, 82, 116);
static const Color kTailBot    = C(255, 50, 60, 90);
static const Color kTailBelly  = C(238, 140, 154, 186);
static const Color kTailLine   = C(220, 30, 38, 60);
static const Color kCupTop     = C(255, 253, 249, 244);
static const Color kCupBot     = C(255, 224, 214, 208);
static const Color kCupLine    = C(210, 120, 114, 128);
static const Color kTea        = C(255, 194, 146, 100);
static const Color kTeaLight   = C(255, 226, 188, 146);
static const Color kShoe       = C(255, 56, 60, 94);
static const Color kShoeDark   = C(255, 36, 39, 64);
static const Color kShoeLine   = C(235, 20, 22, 40);
static const Color kLash       = C(255, 40, 36, 54);
static const Color kIrisRim    = C(255, 36, 38, 62);
static const Color kWhite      = C(255, 255, 255, 255);
static const Color kWhaleInk   = C(255, 62, 82, 130);
static const Color kWhaleInkD  = C(255, 44, 60, 104);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 1. 后发（长发过腰，发梢卷曲，发尾渐变成青色）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 120.0f ? 0.0f : (y - 120.0f) / 136.0f;
        return x + sway * w * w * 10.5f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };
    GraphicsPath hair;
    AddClosed(hair, {
        P(166, 80), P(136, 83), P(114, 92), P(100, 110), P(90, 134), P(83, 158), P(79, 184),
        P(81, 202), P(88, 214), P(83, 226), P(95, 227), P(99, 238), P(91, 248), P(107, 247),
        P(115, 254), P(129, 252), P(144, 251), P(166, 251), P(198, 251), P(214, 252), P(228, 253),
        P(232, 247), P(245, 251), P(257, 248), P(252, 239), P(266, 240), P(274, 232), P(266, 228),
        P(280, 226), P(286, 214), P(280, 208), P(287, 196), P(287, 182), P(284, 162),
        P(276, 140), P(264, 120), P(248, 104), P(226, 92), P(198, 83), P(166, 80)
    }, 0.42f);
    FillVGrad(g, hair, 82.0f, 248.0f, kHairTop, kHairLow);
    // 内层暗部：发丝分层
    GraphicsState cs = g.Save();
    g.SetClip(&hair);
    OverlayBand(g, 188.0f, 254.0f, C(0, kHairLow.GetR(), kHairLow.GetG(), kHairLow.GetB()), kHairTip);
    {
        GraphicsPath dk;
        AddClosed(dk, {
            P(150, 90), P(140, 150), P(138, 200), P(146, 246), P(184, 246), P(190, 200),
            P(188, 150), P(180, 90)
        }, 0.5f);
        FillSolid(g, dk, C(60, 48, 62, 108));
        // 发梢青色高光
        GraphicsPath tipL;
        AddClosed(tipL, {
            P(96, 196), P(86, 210), P(86, 228), P(98, 238), P(96, 252), P(114, 250), P(118, 230),
            P(112, 210)
        }, 0.5f);
        FillSolid(g, tipL, C(70, 190, 226, 244));
        GraphicsPath tipR;
        AddClosed(tipR, {
            P(286, 190), P(287, 212), P(276, 230), P(262, 240), P(250, 248), P(236, 246), P(240, 226),
            P(262, 212), P(278, 200)
        }, 0.5f);
        FillSolid(g, tipR, C(70, 190, 226, 244));
    }
    g.Restore(cs);
    // 发丝线
    Stroke(g, Open({ P(104, 108), P(92, 140), P(87, 176), P(88, 208), P(94, 232) }, 0.5f), Hs(kHairLine, 150), 1.3f);
    Stroke(g, Open({ P(116, 94), P(100, 130), P(94, 168), P(96, 200), P(90, 224) }, 0.5f), Hs(kHairLine, 145), 1.3f);
    Stroke(g, Open({ P(128, 88), P(112, 130), P(106, 176), P(110, 214), P(102, 244) }, 0.5f), Hs(kHairLine, 135), 1.2f);
    Stroke(g, Open({ P(150, 84), P(142, 140), P(142, 190), P(148, 240) }, 0.5f), Hs(kHairLine, 95), 1.2f);
    Stroke(g, Open({ P(184, 84), P(190, 140), P(190, 190), P(184, 240) }, 0.5f), Hs(kHairLine, 95), 1.2f);
    Stroke(g, Open({ P(214, 88), P(236, 122), P(248, 164), P(252, 204), P(244, 238) }, 0.5f), Hs(kHairLine, 150), 1.3f);
    Stroke(g, Open({ P(230, 92), P(256, 124), P(270, 162), P(276, 200), P(270, 230) }, 0.5f), Hs(kHairLine, 145), 1.3f);
    Stroke(g, Open({ P(244, 102), P(270, 128), P(282, 160), P(285, 192), P(278, 220) }, 0.5f), Hs(kHairLine, 135), 1.2f);
    // 亮发丝
    Stroke(g, Open({ P(110, 104), P(97, 138), P(91, 172), P(92, 198) }, 0.5f), Hs(kHairShine, 95), 2.4f);
    Stroke(g, Open({ P(238, 104), P(262, 134), P(274, 166), P(279, 196) }, 0.5f), Hs(kHairShine, 105), 2.6f);
    Stroke(g, Open({ P(252, 116), P(274, 146), P(284, 178) }, 0.5f), Hs(kHairShine, 70), 2.0f);
    Stroke(g, Open({ P(124, 100), P(108, 140), P(102, 182), P(104, 216) }, 0.5f), Hs(kHairShine, 60), 2.0f);
    Stroke(g, Open({ P(212, 98), P(236, 134), P(244, 172), P(244, 204) }, 0.5f), Hs(kHairShine, 75), 2.2f);
    // 外轮廓
    Stroke(g, hair, Hs(kHairLine, 205), 1.5f);
}

// ---------------------------------------------------------------- 2. 鲸鳍耳（背面上缘深蓝、腹面浅灰紫）
inline void DrawFins(Graphics& g, float finWig) {
    // ---- 右耳鳍：细长鲸鳍，从发侧向右下方伸出（背面深蓝、腹面灰紫）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(232.0f, 120.0f);
        g.RotateTransform(15.0f + finWig * 8.5f);
        g.ScaleTransform(0.80f, 0.80f);
        g.TranslateTransform(-232.0f, -120.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(228, 105), PointF(248, 106), PointF(268, 112), PointF(286, 124), PointF(299, 141),
            PointF(292, 149), PointF(274, 151), PointF(254, 146), PointF(236, 138), PointF(227, 128)
        }, 0.5f);
        FillVGrad(g, fin, 104.0f, 151.0f, C(255, 82, 94, 138), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(236, 131), PointF(252, 137), PointF(272, 143), PointF(292, 142), PointF(300, 140),
            PointF(293, 151), PointF(272, 155), PointF(250, 150), PointF(232, 140)
        }, 0.45f);
        FillVGrad(g, belly, 132.0f, 154.0f, kFinBelly, kFinBellySh);
        // 背部暗面
        GraphicsPath topShade;
        AddClosed(topShade, { PointF(228, 104), PointF(270, 108), PointF(300, 136), PointF(282, 126), PointF(262, 116), PointF(238, 112) }, 0.5f);
        FillSolid(g, topShade, C(70, 38, 46, 80));
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.6f);
        Stroke(g, Open({ PointF(240, 111), PointF(262, 114), PointF(282, 124) }, 0.5f), C(140, 150, 174, 214), 2.2f);
        Stroke(g, Open({ PointF(250, 140), PointF(264, 144), PointF(280, 145) }, 0.5f), C(120, 120, 132, 160), 1.1f);
        Stroke(g, Open({ PointF(244, 143), PointF(256, 146), PointF(268, 146) }, 0.5f), C(110, 110, 124, 140), 1.0f);
        g.Restore(st);
    }
    // ---- 左耳鳍：略小、对称向左下方伸出
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(102.0f, 123.0f);
        g.RotateTransform(-11.0f - finWig * 8.5f);
        g.ScaleTransform(0.78f, 0.78f);
        g.TranslateTransform(-102.0f, -123.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(104, 109), PointF(90, 110), PointF(76, 118), PointF(65, 132), PointF(64, 142),
            PointF(74, 147), PointF(90, 148), PointF(102, 142), PointF(107, 128)
        }, 0.5f);
        FillVGrad(g, fin, 108.0f, 148.0f, C(255, 82, 94, 138), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(76, 134), PointF(90, 137), PointF(104, 134), PointF(105, 132), PointF(101, 146),
            PointF(86, 149), PointF(72, 144)
        }, 0.45f);
        FillVGrad(g, belly, 136.0f, 151.0f, kFinBelly, kFinBellySh);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.5f);
        Stroke(g, Open({ PointF(102, 113), PointF(86, 115), PointF(73, 126) }, 0.5f), C(140, 150, 174, 210), 2.0f);
        Stroke(g, Open({ PointF(82, 142), PointF(92, 145), PointF(102, 143) }, 0.5f), C(120, 120, 132, 150), 1.0f);
        g.Restore(st);
    }
}
// ---------------------------------------------------------------- 3. 鲸尾（从裙后向右后方翘起的大尾鳍）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(214.0f, 264.0f);
    g.RotateTransform(wag * 7.0f);
    g.TranslateTransform(-214.0f, -264.0f);
    GraphicsPath tail;
    AddClosed(tail, {
        PointF(204, 252), PointF(226, 246), PointF(246, 248), PointF(262, 241), PointF(278, 231),
        PointF(294, 219), PointF(306, 210), PointF(314, 207), PointF(312, 222), PointF(301, 236),
        PointF(287, 247), PointF(290, 253), PointF(303, 258), PointF(313, 265), PointF(314, 277),
        PointF(298, 277), PointF(281, 271), PointF(264, 268), PointF(244, 271), PointF(224, 274),
        PointF(204, 274)
    }, 0.5f);
    FillVGrad(g, tail, 208.0f, 276.0f, kTailTop, kTailBot);
    GraphicsState cs = g.Save();
    g.SetClip(&tail);
    // 腹面浅色带
    GraphicsPath belly;
    AddClosed(belly, {
        PointF(212, 264), PointF(238, 263), PointF(262, 261), PointF(286, 264), PointF(302, 270),
        PointF(316, 278), PointF(310, 283), PointF(284, 277), PointF(262, 273), PointF(240, 276),
        PointF(214, 279), PointF(204, 278)
    }, 0.5f);
    FillSolid(g, belly, kTailBelly);
    // 背部高光
    GraphicsPath hi;
    AddClosed(hi, {
        PointF(270, 240), PointF(294, 224), PointF(314, 210), PointF(320, 208), PointF(302, 224),
        PointF(282, 241)
    }, 0.5f);
    FillSolid(g, hi, C(85, 132, 150, 196));
    // 斑点（鲸皮纹理）
    static const float dots[7][3] = { {284, 233, 1.5f}, {300, 224, 1.2f}, {311, 216, 0.9f}, {276, 248, 1.4f},
                                      {296, 250, 1.2f}, {256, 257, 1.2f}, {236, 257, 1.0f} };
    for (int i = 0; i < 7; ++i) FillEllipseC(g, dots[i][0], dots[i][1], dots[i][2], dots[i][2], C(90, 30, 38, 60));
    g.Restore(cs);
    Stroke(g, tail, kTailLine, 1.5f);
    Stroke(g, Open({ PointF(284, 231), PointF(300, 220), PointF(313, 212) }, 0.5f), kTailBelly, 1.6f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 4. 腿：白袜 + 深蓝玛丽珍鞋
inline void DrawLeg(Graphics& g, float cx, bool right) {
    // 袜口花边
    for (int i = -1; i <= 1; ++i)
        DrawCircle(g, cx + i * 5.4f, 266.5f, 3.3f, kLaceFill, kLaceLine, 1.0f);
    // 白袜
    {
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(cx - 8.6f, 268), PointF(cx + 8.6f, 268), PointF(cx + 9.0f, 276), PointF(cx + 9.4f, 284),
            PointF(cx - 9.4f, 284), PointF(cx - 9.0f, 276)
        }, 0.35f);
        FillVGrad(g, sock, 266.0f, 286.0f, C(255, 253, 250, 246), C(255, 226, 219, 228));
        Stroke(g, sock, kLaceLine, 1.1f);
        // 袜侧小蝴蝶结
        const float bx = cx + (right ? 5.2f : -5.2f), by = 275.0f;
        GraphicsPath b1, b2;
        b1.AddPolygon((const PointF[]){ PointF(bx - 3.4f, by - 2.2f), PointF(bx + 1.0f, by), PointF(bx - 3.4f, by + 2.2f), PointF(bx - 3.0f, by) }, 4);
        b2.AddPolygon((const PointF[]){ PointF(bx + 3.4f, by - 2.2f), PointF(bx - 1.0f, by), PointF(bx + 3.4f, by + 2.2f), PointF(bx + 3.0f, by) }, 4);
        FillSolid(g, b1, kDressMid); FillSolid(g, b2, kDressMid);
        FillEllipseC(g, bx, by, 1.2f, 1.4f, kDressDark);
    }
    // 脚踝露肤（鞋口）
    FillEllipseC(g, cx, 283.0f, 6.4f, 3.0f, C(255, 249, 224, 208));
    // 鞋主体
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 11.8f, 291.0f), PointF(cx - 11.2f, 286.2f), PointF(cx - 6.5f, 283.8f),
            PointF(cx + 6.5f, 283.8f), PointF(cx + 11.2f, 286.2f), PointF(cx + 11.8f, 291.0f),
            PointF(cx + 8.6f, 297.2f), PointF(cx - 8.6f, 297.2f)
        }, 0.45f);
        FillVGrad(g, shoe, 284.0f, 298.0f, C(255, 78, 84, 122), kShoeDark);
        Stroke(g, shoe, kShoeLine, 1.5f);
        // 鞋口皮肤（在鞋面上挖出脚背）
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        FillEllipseC(g, cx, 283.6f, 6.2f, 2.8f, C(255, 249, 224, 208));
        Stroke(g, Open({ PointF(cx - 6.2f, 283.6f), PointF(cx, 285.0f), PointF(cx + 6.2f, 283.6f) }, 0.5f), C(150, 150, 120, 110), 1.0f);
        g.Restore(cs);
        // 鞋带
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 10.0f, 283.0f), PointF(cx + 10.0f, 283.0f), PointF(cx + 9.4f, 286.8f), PointF(cx - 9.4f, 286.8f)
        }, 0.3f);
        FillSolid(g, strap, kShoe);
        Stroke(g, strap, kShoeLine, 1.1f);
        // 金色菱形扣
        GraphicsPath bk;
        bk.AddPolygon((const PointF[]){ PointF(cx, 283.2f), PointF(cx + 2.5f, 285.0f), PointF(cx, 286.8f), PointF(cx - 2.5f, 285.0f) }, 4);
        FillSolid(g, bk, kGold);
        Stroke(g, bk, kGoldDark, 0.8f);
        // 鞋头高光
        FillEllipseC(g, cx - 4.0f, 291.2f, 3.6f, 1.6f, C(90, 160, 180, 224));
        FillEllipseC(g, cx - 4.4f, 290.8f, 1.6f, 0.7f, C(120, 220, 228, 246));
    }
}

// ---------------------------------------------------------------- 5. 裙子（深蓝 + 白色蕾丝裙边 + 金色蝴蝶结/星星）
inline void DrawSkirt(Graphics& g) {
    // 下摆蕾丝小扇贝（先画，裙身盖住上半）
    {
        const PointF hem[7] = { PointF(99, 248), PointF(115, 257), PointF(140, 262.5f), PointF(166, 264),
                                PointF(192, 262.5f), PointF(217, 257), PointF(233, 248) };
        // 二次曲线采样
        auto pt = [&](float u) {
            const float n = 6.0f, f = u * n;
            int i = (int)f; if (i >= 6) i = 5;
            const float k = f - (float)i;
            const float a = (1 - k) * (1 - k), b = 2 * k * (1 - k), c = k * k;
            return PointF(a * hem[i].X + b * hem[i + 1].X + c * hem[i + 2].X,
                          a * hem[i].Y + b * hem[i + 1].Y + c * hem[i + 2].Y);
        };
        const int N = 19;
        for (int i = 0; i <= N; ++i)
            DrawCircle(g, pt((float)i / (float)N).X, pt((float)i / (float)N).Y + 1.6f, 5.1f, kLaceFill, kLaceLine, 1.0f);
    }
    // 裙身
    GraphicsPath skirt;
    AddClosed(skirt, {
        PointF(144, 198), PointF(126, 210), PointF(108, 228), PointF(96, 247), PointF(97, 257),
        PointF(114, 263.5f), PointF(140, 267.5f), PointF(166, 268.5f), PointF(192, 267.5f), PointF(218, 263.5f),
        PointF(235, 257), PointF(236, 247), PointF(224, 228), PointF(206, 210), PointF(190, 198)
    }, 0.45f);
    FillVGrad(g, skirt, 198.0f, 268.0f, kDressTop, kDressDark);
    // 裙面受光/褶皱
    Stroke(g, Open({ PointF(132, 212), PointF(114, 232), PointF(103, 251) }, 0.5f), C(80, 116, 126, 158), 3.0f);
    Stroke(g, Open({ PointF(200, 212), PointF(218, 232), PointF(229, 251) }, 0.5f), C(80, 116, 126, 158), 3.0f);
    Stroke(g, Open({ PointF(157, 212), PointF(150, 236), PointF(148, 257) }, 0.5f), C(60, 30, 32, 58), 2.4f);
    Stroke(g, Open({ PointF(178, 212), PointF(184, 236), PointF(187, 257) }, 0.5f), C(60, 30, 32, 58), 2.4f);
    Stroke(g, Open({ PointF(140, 214), PointF(128, 236), PointF(120, 256) }, 0.5f), C(56, 28, 30, 48), 2.0f);
    Stroke(g, Open({ PointF(192, 214), PointF(204, 236), PointF(212, 256) }, 0.5f), C(56, 28, 30, 48), 2.0f);
    // 白色蕾丝衬带
    GraphicsPath band;
    AddClosed(band, {
        PointF(96, 243), PointF(112, 253), PointF(138, 258), PointF(166, 259.5f), PointF(194, 258),
        PointF(220, 253), PointF(236, 243), PointF(236, 254), PointF(218, 262), PointF(193, 266.5f),
        PointF(166, 267.5f), PointF(139, 266.5f), PointF(114, 262), PointF(97, 254)
    }, 0.45f);
    FillVGrad(g, band, 245.0f, 268.0f, C(255, 252, 249, 246), C(255, 228, 221, 228));
    Stroke(g, band, kLaceLine, 1.1f);
    Stroke(g, Open({ PointF(107, 252), PointF(130, 259.5f), PointF(152, 262.5f) }, 0.5f), C(140, 190, 184, 198), 1.0f);
    Stroke(g, Open({ PointF(180, 262.5f), PointF(202, 259.5f), PointF(226, 252) }, 0.5f), C(140, 190, 184, 198), 1.0f);
    // 裙身外轮廓
    Stroke(g, skirt, kDressLine, 1.4f);
    // 金色弧线、星星
    Stroke(g, Open({ PointF(102, 230), PointF(116, 243), PointF(132, 249) }, 0.5f), Hs(kGold, 195), 1.4f);
    Stroke(g, Open({ PointF(100, 235), PointF(108, 245), PointF(112, 250) }, 0.5f), Hs(kGold, 150), 1.1f);
    Stroke(g, Open({ PointF(230, 230), PointF(216, 243), PointF(200, 249) }, 0.5f), Hs(kGold, 195), 1.4f);
    Stroke(g, Open({ PointF(232, 235), PointF(224, 245), PointF(220, 250) }, 0.5f), Hs(kGold, 150), 1.1f);
    Star4(g, 131, 242, 3.6f, Hs(kGoldLight, 235), 12.0f);
    Star4(g, 213, 240, 3.4f, Hs(kGoldLight, 235), -10.0f);
    Star4(g, 150, 228, 2.4f, Hs(kGoldLight, 200), 20.0f);
    Star4(g, 188, 254, 2.3f, Hs(kGoldLight, 190), 0.0f);
    Star4(g, 116, 252, 2.1f, Hs(kGoldLight, 190), 25.0f);
    Star4(g, 219, 253, 2.1f, Hs(kGoldLight, 190), -15.0f);
    Star4(g, 203, 228, 2.0f, Hs(kGoldLight, 185), 10.0f);
    FillEllipseC(g, 143, 252.5f, 1.1f, 1.1f, Hs(kGold, 200));
    FillEllipseC(g, 198, 250.0f, 1.1f, 1.1f, Hs(kGold, 200));
    FillEllipseC(g, 161, 252.5f, 1.0f, 1.0f, Hs(kGold, 170));
    FillEllipseC(g, 173, 254.0f, 1.0f, 1.0f, Hs(kGold, 170));
    FillEllipseC(g, 112, 244.0f, 0.9f, 0.9f, Hs(kGold, 170));
    FillEllipseC(g, 224, 246.0f, 0.9f, 0.9f, Hs(kGold, 170));
    // 金色蝴蝶结（左、右各一，带飘带）
    auto goldBow = [&](float bx, float by, float rot, float sz) {
        GraphicsState st = g.Save();
        g.TranslateTransform(bx, by);
        g.RotateTransform(rot);
        g.ScaleTransform(sz, sz);
        // 飘带
        GraphicsPath t1, t2;
        t1.AddPolygon((const PointF[]){ PointF(-1.6f, 1.5f), PointF(-4.4f, 12.5f), PointF(-1.2f, 11.2f), PointF(0.6f, 13.6f), PointF(1.4f, 1.8f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(1.4f, 1.8f), PointF(3.8f, 13.0f), PointF(1.0f, 11.8f), PointF(-0.2f, 13.2f), PointF(-1.2f, 1.6f) }, 5);
        FillSolid(g, t1, Hs(kGold, 220)); Stroke(g, t1, kGoldDark, 0.9f);
        FillSolid(g, t2, Hs(kGold, 220)); Stroke(g, t2, kGoldDark, 0.9f);
        // 两个环
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.0f, 0.6f), PointF(-8.2f, -5.2f), PointF(-11.6f, -1.4f), PointF(-9.6f, 4.6f), PointF(-1.8f, 2.2f) }, 0.5f);
        AddClosed(l2, { PointF(1.0f, 0.6f), PointF(8.2f, -5.2f), PointF(11.6f, -1.4f), PointF(9.6f, 4.6f), PointF(1.8f, 2.2f) }, 0.5f);
        FillVGrad(g, l1, -6.0f, 5.0f, kGoldLight, kGold); Stroke(g, l1, kGoldDark, 1.0f);
        FillVGrad(g, l2, -6.0f, 5.0f, kGoldLight, kGold); Stroke(g, l2, kGoldDark, 1.0f);
        Stroke(g, Open({ PointF(-2.2f, 0.8f), PointF(-7.0f, -2.8f) }, 0.5f), kGoldDark, 0.9f);
        Stroke(g, Open({ PointF(2.2f, 0.8f), PointF(7.0f, -2.8f) }, 0.5f), kGoldDark, 0.9f);
        DrawCircle(g, 0.0f, 1.2f, 2.1f, kGold, kGoldDark, 0.9f);
        g.Restore(st);
    };
    goldBow(114.0f, 236.0f, -15.0f, 1.12f);
    goldBow(212.0f, 243.0f, 13.0f, 1.16f);
}

// ---------------------------------------------------------------- 6. 围裙（白色荷叶边 + 小鲸鱼刺绣）
inline void DrawApron(Graphics& g) {
    // 荷叶边：沿围裙外缘排一圈小圆
    {
        const PointF edge[10] = {
            PointF(151, 176), PointF(144, 196), PointF(138, 215), PointF(134, 231), PointF(143, 241),
            PointF(166, 245), PointF(189, 241), PointF(198, 231), PointF(194, 215), PointF(188, 196)
        };
        for (int i = 0; i < 9; ++i) {
            const float seg = std::sqrt((edge[i + 1].X - edge[i].X) * (edge[i + 1].X - edge[i].X) +
                                        (edge[i + 1].Y - edge[i].Y) * (edge[i + 1].Y - edge[i].Y));
            const int n = seg >= 8.0f ? 2 : 1;
            for (int k = 0; k <= n; ++k) {
                const float u = (float)k / (float)n;
                const float x = Lerp(edge[i].X, edge[i + 1].X, u), y = Lerp(edge[i].Y, edge[i + 1].Y, u);
                const float ox = (x > 166.0f) ? 1.0f : -1.0f;
                const float oy = (y > 238.0f) ? 1.0f : 0.0f;
                (void)ox; (void)oy;
                DrawCircle(g, x, y, 3.7f, kLaceFill, kLaceLine, 1.0f);
            }
        }
    }
    // 围裙主体
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(152, 174), PointF(145, 194), PointF(139, 214), PointF(136, 230), PointF(144, 240),
        PointF(166, 244), PointF(188, 240), PointF(196, 230), PointF(193, 214), PointF(187, 194), PointF(180, 174)
    }, 0.45f);
    FillVGrad(g, ap, 172.0f, 250.0f, kApronTop, kApronBot);
    Stroke(g, ap, kApronLine, 1.3f);
    // 围裙褶皱与内侧阴影
    Stroke(g, Open({ PointF(149, 196), PointF(144, 216), PointF(143, 234) }, 0.5f), C(95, 186, 178, 190), 1.6f);
    Stroke(g, Open({ PointF(183, 196), PointF(188, 216), PointF(189, 234) }, 0.5f), C(95, 186, 178, 190), 1.6f);
    Stroke(g, Open({ PointF(166, 190), PointF(166, 212), PointF(166, 240) }, 0.5f), C(60, 196, 190, 200), 1.4f);
    // 肩带
    {
        GraphicsPath s1, s2;
        s1.AddPolygon((const PointF[]){ PointF(149, 163), PointF(156, 163), PointF(152, 180), PointF(146, 180) }, 4);
        s2.AddPolygon((const PointF[]){ PointF(177, 163), PointF(184, 163), PointF(186, 180), PointF(180, 180) }, 4);
        FillSolid(g, s1, kApronTop); Stroke(g, s1, kApronLine, 1.1f);
        FillSolid(g, s2, kApronTop); Stroke(g, s2, kApronLine, 1.1f);
        DrawCircle(g, 150.5f, 176.5f, 1.9f, kDressTop, kDressLine, 0.6f);
        DrawCircle(g, 181.5f, 176.5f, 1.9f, kDressTop, kDressLine, 0.6f);
    }
    // 小鲸鱼刺绣
    {
        const float cx = 166.0f, cy = 223.0f;
        // 喷水
        Stroke(g, Open({ PointF(cx - 5.6f, cy - 7.6f), PointF(cx - 5.0f, cy - 10.4f), PointF(cx - 6.2f, cy - 12.0f) }, 0.6f), C(220, 108, 150, 198), 1.2f);
        Stroke(g, Open({ PointF(cx - 3.6f, cy - 8.4f), PointF(cx - 3.2f, cy - 11.4f), PointF(cx - 3.6f, cy - 13.4f) }, 0.6f), C(220, 108, 150, 198), 1.2f);
        Stroke(g, Open({ PointF(cx - 1.6f, cy - 7.8f), PointF(cx - 0.6f, cy - 10.2f), PointF(cx + 0.6f, cy - 11.6f) }, 0.6f), C(220, 108, 150, 198), 1.2f);
        FillEllipseC(g, cx - 6.4f, cy - 13.2f, 0.8f, 0.8f, C(210, 108, 150, 198));
        FillEllipseC(g, cx - 2.6f, cy - 14.6f, 0.7f, 0.7f, C(210, 108, 150, 198));
        // 鲸身
        GraphicsPath body;
        AddClosed(body, {
            PointF(cx - 11.6f, cy + 2.2f), PointF(cx - 10.4f, cy - 3.4f), PointF(cx - 5.0f, cy - 6.2f),
            PointF(cx + 1.8f, cy - 5.2f), PointF(cx + 6.6f, cy - 2.4f), PointF(cx + 8.6f, cy - 5.6f),
            PointF(cx + 13.2f, cy - 7.6f), PointF(cx + 11.6f, cy - 2.4f), PointF(cx + 13.6f, cy + 2.2f),
            PointF(cx + 9.4f, cy + 0.6f), PointF(cx + 6.6f, cy + 2.6f), PointF(cx + 1.0f, cy + 4.8f),
            PointF(cx - 5.6f, cy + 5.0f)
        }, 0.5f);
        FillVGrad(g, body, cy - 8.0f, cy + 6.0f, kWhaleInk, kWhaleInkD);
        // 白肚皮
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(cx - 9.6f, cy + 3.0f), PointF(cx - 7.4f, cy + 4.4f), PointF(cx - 2.0f, cy + 3.8f),
            PointF(cx + 2.4f, cy + 2.4f), PointF(cx + 1.4f, cy + 4.2f), PointF(cx - 4.6f, cy + 5.2f),
            PointF(cx - 9.0f, cy + 4.6f)
        }, 0.5f);
        FillSolid(g, belly, C(240, 244, 242, 242));
        // 鱼鳍
        GraphicsPath finP;
        AddClosed(finP, { PointF(cx - 3.4f, cy + 2.6f), PointF(cx + 1.4f, cy + 4.6f), PointF(cx - 2.8f, cy + 6.4f), PointF(cx - 5.0f, cy + 4.4f) }, 0.5f);
        FillSolid(g, finP, kWhaleInkD);
        Stroke(g, body, C(230, 34, 46, 84), 1.0f);
        // 眼睛
        FillEllipseC(g, cx - 6.8f, cy - 1.2f, 1.7f, 1.7f, kWhite);
        FillEllipseC(g, cx - 6.6f, cy - 1.0f, 0.9f, 0.9f, C(255, 28, 36, 64));
        // 腮红
        FillEllipseC(g, cx - 9.2f, cy + 1.6f, 1.3f, 0.8f, C(130, 220, 150, 180));
    }
}

// ---------------------------------------------------------------- 7. 上身（深蓝连衣裙胸腹 + 肩部荷叶边）
inline void DrawBodice(Graphics& g) {
    GraphicsPath bd;
    AddClosed(bd, {
        PointF(142, 165), PointF(130, 174), PointF(126, 188), PointF(132, 202), PointF(142, 206),
        PointF(190, 206), PointF(198, 202), PointF(206, 188), PointF(204, 174), PointF(192, 165)
    }, 0.45f);
    FillVGrad(g, bd, 164.0f, 206.0f, kDressTop, kDressMid);
    Stroke(g, bd, kDressLine, 1.4f);
    // 胸前中缝与金扣
    Stroke(g, Open({ PointF(166, 176), PointF(166, 202) }, 0.5f), C(120, 28, 30, 50), 1.2f);
    DrawCircle(g, 166, 184, 1.5f, kGold, kGoldDark, 0.6f);
    DrawCircle(g, 166, 192, 1.5f, kGold, kGoldDark, 0.6f);
    // 肩部白色荷叶边
    const PointF fr[6] = { PointF(133, 170), PointF(127, 175), PointF(124, 181), PointF(199, 170), PointF(205, 175), PointF(208, 181) };
    for (int i = 0; i < 6; ++i) DrawCircle(g, fr[i].X, fr[i].Y, 4.4f, kLaceFill, kLaceLine, 1.0f);
}

// ---------------------------------------------------------------- 8. 手臂 + 咖啡杯（围绕肩部做 "递杯" 小动作）
inline void DrawArmCup(Graphics& g, const Pose& p, float arm) {
    GraphicsState st = g.Save();
    g.TranslateTransform(166.0f, 190.0f);
    g.RotateTransform(arm * 4.5f);
    g.TranslateTransform(-166.0f, -190.0f + arm * 2.2f);

    // ---- 左袖（从肩部向下再折向杯子）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(140, 172), PointF(125, 178), PointF(114, 190), PointF(113, 203), PointF(123, 213),
            PointF(139, 214), PointF(145, 202), PointF(149, 186)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 215.0f, C(255, 82, 88, 124), C(255, 44, 47, 72));
        Stroke(g, Open({ PointF(121, 184), PointF(117, 194), PointF(118, 204) }, 0.5f), C(52, 34, 38, 62), 2.4f);
        Stroke(g, Open({ PointF(126, 182), PointF(121, 192), PointF(122, 200) }, 0.5f), C(95, 110, 132, 176), 2.6f);
        Stroke(g, sl, kDressLine, 1.4f);
        Stroke(g, Open({ PointF(117, 206), PointF(127, 212), PointF(140, 212) }, 0.5f), Hs(kGold, 230), 1.5f);
        DrawCircle(g, 124.0f, 209.4f, 1.2f, kGoldLight, kGoldDark, 0.5f);
        DrawCircle(g, 131.4f, 211.4f, 1.2f, kGoldLight, kGoldDark, 0.5f);
    }
    // ---- 左袖口荷叶边
    {
        GraphicsPath cf;
        AddClosed(cf, {
            PointF(119, 206), PointF(130, 213), PointF(144, 214), PointF(150, 207), PointF(147, 200),
            PointF(136, 205), PointF(125, 200)
        }, 0.5f);
        FillVGrad(g, cf, 198.0f, 216.0f, kLaceFill, C(255, 226, 220, 228));
        Stroke(g, cf, kLaceLine, 1.1f);
        DrawCircle(g, 121.0f, 208.6f, 3.3f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 129.4f, 212.8f, 3.5f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 138.6f, 213.4f, 3.4f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 145.4f, 209.6f, 3.2f, kLaceFill, kLaceLine, 1.0f);
    }
    // ---- 杯子整体略放大（以杯身中心为基准），让它成为胸前视觉焦点
    GraphicsState cupSt = g.Save();
    g.TranslateTransform(154.0f, 182.0f);
    g.ScaleTransform(1.14f, 1.14f);
    g.TranslateTransform(-154.0f, -182.0f);
    // ---- 杯把（在杯身左侧）
    {
        GraphicsPath hRing;
        hRing.AddEllipse(121.8f, 164.4f, 16.4f, 23.8f);
        Stroke(g, hRing, kCupLine, 6.0f);
        Stroke(g, hRing, kCupTop, 3.4f);
    }
    // ---- 杯身
    {
        GraphicsPath cup;
        AddClosed(cup, {
            PointF(133.5f, 161.0f), PointF(174.5f, 161.0f), PointF(173.4f, 176.0f), PointF(170.4f, 192.0f),
            PointF(164.0f, 202.4f), PointF(154.0f, 205.4f), PointF(144.0f, 202.4f), PointF(137.6f, 192.0f),
            PointF(134.6f, 176.0f)
        }, 0.42f);
        FillVGrad(g, cup, 160.0f, 204.0f, kCupTop, kCupBot);
        GraphicsState cs = g.Save();
        g.SetClip(&cup);
        GraphicsPath sh;
        AddClosed(sh, { PointF(162, 160), PointF(178, 160), PointF(176, 207), PointF(156, 207), PointF(166, 184) }, 0.5f);
        FillSolid(g, sh, C(28, 150, 138, 150));
        FillEllipseC(g, 138.6f, 180.0f, 2.4f, 12.4f, C(170, 255, 255, 255));
        // 杯底阴影
        FillEllipseC(g, 154.0f, 204.8f, 12.0f, 2.2f, C(55, 140, 128, 140));
        g.Restore(cs);
        Stroke(g, cup, kCupLine, 1.4f);
        // 杯口与咖啡
        GraphicsPath rim;
        rim.AddEllipse(133.5f, 155.6f, 41.0f, 10.6f);
        FillSolid(g, rim, C(255, 252, 248, 244));
        Stroke(g, rim, kCupLine, 1.3f);
        GraphicsPath tea;
        tea.AddEllipse(137.4f, 157.8f, 33.2f, 6.8f);
        FillVGrad(g, tea, 157.0f, 165.0f, C(255, 176, 126, 82), kTea);
        Stroke(g, tea, C(120, 120, 88, 60), 1.0f);
        Stroke(g, Open({ PointF(142.6f, 160.4f), PointF(151.0f, 159.2f), PointF(161.0f, 160.2f) }, 0.5f), Hs(kTeaLight, 215), 1.4f);
        Stroke(g, Open({ PointF(157.0f, 163.4f), PointF(165.0f, 162.8f), PointF(169.6f, 163.8f) }, 0.5f), Hs(kTeaLight, 150), 1.0f);
        // 杯身小鲸鱼图案
        Stroke(g, Open({ PointF(146.6f, 181.4f), PointF(150.0f, 184.6f), PointF(156.4f, 185.0f), PointF(160.4f, 182.4f) }, 0.5f), C(140, 104, 136, 188), 1.6f);
        FillEllipseC(g, 148.6f, 181.8f, 1.2f, 1.2f, C(150, 104, 136, 188));
        Stroke(g, Open({ PointF(156.2f, 181.4f), PointF(158.8f, 178.6f), PointF(161.0f, 178.2f) }, 0.5f), C(140, 104, 136, 188), 1.4f);
        Stroke(g, Open({ PointF(151.6f, 177.8f), PointF(150.6f, 175.4f), PointF(148.8f, 174.6f) }, 0.5f), C(130, 120, 160, 208), 1.1f);
        FillEllipseC(g, 147.4f, 173.4f, 0.7f, 0.7f, C(130, 120, 160, 208));
    }
    g.Restore(cupSt);
    // ---- 左手（握着杯把一侧）
    {
        GraphicsState hs2 = g.Save();
        g.TranslateTransform(127.2f, 192.4f);
        g.RotateTransform(-16.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-8.4f, -6.0f), PointF(-3.4f, -9.6f), PointF(3.6f, -9.2f), PointF(8.4f, -4.4f),
            PointF(8.8f, 2.2f), PointF(5.0f, 8.0f), PointF(-1.6f, 9.8f), PointF(-7.2f, 6.8f), PointF(-9.0f, 0.4f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 11.0f, C(255, 253, 232, 218), C(255, 246, 212, 194));
        Stroke(g, hd, kSkinLine, 1.3f);
        Stroke(g, Open({ PointF(3.4f, -6.4f), PointF(5.8f, -2.6f), PointF(5.4f, 1.6f) }, 0.5f), kSkinLine, 1.1f);
        Stroke(g, Open({ PointF(0.6f, -1.6f), PointF(3.8f, 1.0f), PointF(3.6f, 4.6f) }, 0.5f), kSkinLine, 1.0f);
        Stroke(g, Open({ PointF(-3.0f, 1.4f), PointF(0.2f, 3.8f), PointF(0.2f, 6.4f) }, 0.5f), kSkinLine, 0.9f);
        // 手背高光
        FillEllipseC(g, -3.6f, -4.6f, 3.2f, 1.8f, C(110, 255, 250, 240));
        g.Restore(hs2);
    }
    // ---- 右袖（从右肩向前伸，袖口朝向杯子）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(194, 172), PointF(208, 174), PointF(218, 185), PointF(218, 198), PointF(210, 208),
            PointF(195, 208), PointF(185, 199), PointF(187, 184)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 209.0f, C(255, 82, 88, 124), C(255, 44, 47, 72));
        Stroke(g, sl, kDressLine, 1.4f);
        Stroke(g, Open({ PointF(195, 178), PointF(205, 183), PointF(211, 193) }, 0.5f), C(95, 108, 130, 170), 3.0f);
        Stroke(g, Open({ PointF(200, 180), PointF(208, 187), PointF(212, 197) }, 0.5f), C(44, 30, 36, 60), 2.0f);
        Stroke(g, Open({ PointF(193, 205.6), PointF(204, 206.2), PointF(213, 200.6) }, 0.5f), Hs(kGold, 230), 1.5f);
        DrawCircle(g, 206.6f, 204.2f, 1.2f, kGoldLight, kGoldDark, 0.5f);
        DrawCircle(g, 200.4f, 205.8f, 1.2f, kGoldLight, kGoldDark, 0.5f);
        DrawCircle(g, 196.0f, 199.4f, 1.4f, kGoldLight, kGoldDark, 0.6f);
    }
    // ---- 右袖口荷叶边
    {
        DrawCircle(g, 190.6f, 204.2f, 3.6f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 185.4f, 207.6f, 3.8f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 179.4f, 207.2f, 3.6f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, 175.2f, 203.2f, 3.2f, kLaceFill, kLaceLine, 1.0f);
        GraphicsPath cf;
        AddClosed(cf, { PointF(177, 201), PointF(185, 206.4f), PointF(193, 204.8f), PointF(193.4f, 199.4f), PointF(183, 199.6f) }, 0.5f);
        FillVGrad(g, cf, 198.0f, 208.0f, kLaceFill, C(255, 226, 220, 228));
        Stroke(g, cf, kLaceLine, 1.1f);
    }
    // ---- 右手（从右侧扶着杯子）
    {
        GraphicsState hs2 = g.Save();
        g.TranslateTransform(181.8f, 191.2f);
        g.RotateTransform(14.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-8.2f, -3.6f), PointF(-3.8f, -8.6f), PointF(2.6f, -9.4f), PointF(7.8f, -6.0f),
            PointF(9.0f, 0.4f), PointF(7.4f, 6.8f), PointF(2.4f, 10.0f), PointF(-3.6f, 9.0f), PointF(-7.8f, 4.6f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 11.0f, C(255, 253, 232, 218), C(255, 246, 212, 194));
        Stroke(g, hd, kSkinLine, 1.3f);
        Stroke(g, Open({ PointF(-4.8f, -5.2f), PointF(-5.8f, -1.0f), PointF(-4.4f, 3.0f) }, 0.5f), kSkinLine, 1.1f);
        Stroke(g, Open({ PointF(-1.4f, -2.4f), PointF(-2.6f, 1.8f), PointF(-1.4f, 5.4f) }, 0.5f), kSkinLine, 1.0f);
        Stroke(g, Open({ PointF(2.0f, 1.0f), PointF(0.4f, 4.6f), PointF(1.0f, 7.0f) }, 0.5f), kSkinLine, 0.9f);
        FillEllipseC(g, 3.6f, -4.8f, 3.2f, 1.8f, C(110, 255, 250, 240));
        g.Restore(hs2);
    }
    g.Restore(st);

    // ---- 热气（在杯子正上方，随 steam 参数波动）
    if (p.steamOn && p.steam > 0.02f) {
        const float t = p.t;
        static const float sx[3] = { 147.4f, 154.4f, 161.4f };
        for (int i = 0; i < 3; ++i) {
            const float ph = t * 1.9f + (float)i * 1.35f;
            const float a = (0.20f + 0.22f * (0.5f + 0.5f * std::sin(ph * 1.07f + 0.6f))) * p.steam;
            if (a <= 0.02f) continue;
            const float rise = 22.0f + 4.0f * std::sin(ph * 0.8f);
            GraphicsPath stm;
            AddOpen(stm, {
                PointF(sx[i] + std::sin(ph) * 1.6f, 154.4f + arm * 2.2f),
                PointF(sx[i] + std::sin(ph + 1.0f) * 2.8f, 154.4f - rise * 0.36f),
                PointF(sx[i] + std::sin(ph + 2.1f) * 3.0f, 154.4f - rise * 0.70f),
                PointF(sx[i] + std::sin(ph + 3.0f) * 2.0f, 154.4f - rise)
            }, 0.6f);
            Stroke(g, stm, C((int)(a * 255.0f), 255, 255, 255), 2.0f);
        }
    }
}

// ---------------------------------------------------------------- 9. 领口（白荷叶边 + 深蓝领结 + 蓝宝石）
inline void DrawCollar(Graphics& g) {
    // 脖子（先画，被领口盖住下缘）
    {
        GraphicsPath neck;
        neck.AddRectangle(RectF(156.0f, 146.0f, 20.0f, 20.0f));
        FillVGrad(g, neck, 146.0f, 166.0f, C(255, 250, 224, 208), C(255, 242, 204, 186));
        FillEllipseC(g, 166.0f, 151.0f, 10.5f, 3.6f, C(60, 214, 156, 140));
    }
    // 白色荷叶领
    {
        const PointF fc[5] = { PointF(145, 168), PointF(155, 170.6f), PointF(166, 169.2f), PointF(177, 170.6f), PointF(187, 168) };
        for (int i = 0; i < 5; ++i) DrawCircle(g, fc[i].X, fc[i].Y, 4.6f, kLaceFill, kLaceLine, 1.0f);
        GraphicsPath col;
        AddClosed(col, {
            PointF(141, 160), PointF(150, 156), PointF(166, 161), PointF(182, 156), PointF(191, 160),
            PointF(189, 167), PointF(176, 170), PointF(166, 167.4f), PointF(156, 170), PointF(143, 167)
        }, 0.45f);
        FillVGrad(g, col, 155.0f, 171.0f, kLaceFill, C(255, 228, 221, 228));
        Stroke(g, col, kLaceLine, 1.1f);
    }
    // 深蓝领结飘带（整体略缩小，避免遮住下巴与杯口）
    GraphicsState bowSt = g.Save();
    g.TranslateTransform(166.0f, 170.0f);
    g.ScaleTransform(0.84f, 0.84f);
    g.TranslateTransform(-166.0f, -170.0f);
    {
        GraphicsPath t1, t2;
        AddClosed(t1, { PointF(163.5f, 172), PointF(155, 190), PointF(160.4f, 191.6f), PointF(164.2f, 183), PointF(167, 174) }, 0.35f);
        AddClosed(t2, { PointF(168.5f, 172), PointF(175.4f, 189), PointF(180.2f, 186.4f), PointF(175.8f, 180), PointF(170, 174) }, 0.35f);
        FillVGrad(g, t1, 172.0f, 192.0f, C(255, 68, 84, 124), C(255, 36, 44, 72));
        FillVGrad(g, t2, 172.0f, 192.0f, C(255, 68, 84, 124), C(255, 36, 44, 72));
        Stroke(g, t1, C(220, 20, 26, 46), 1.2f);
        Stroke(g, t2, C(220, 20, 26, 46), 1.2f);
    }
    // 领结两翼
    {
        GraphicsPath w1, w2;
        AddClosed(w1, { PointF(163.4f, 171), PointF(152, 163), PointF(146.4f, 170), PointF(149.6f, 178.4f), PointF(162.6f, 174.4f) }, 0.45f);
        AddClosed(w2, { PointF(168.6f, 171), PointF(180, 163), PointF(185.6f, 170), PointF(182.4f, 178.4f), PointF(169.4f, 174.4f) }, 0.45f);
        FillVGrad(g, w1, 163.0f, 179.0f, C(255, 76, 92, 132), C(255, 40, 48, 78));
        FillVGrad(g, w2, 163.0f, 179.0f, C(255, 76, 92, 132), C(255, 40, 48, 78));
        Stroke(g, w1, C(225, 20, 26, 46), 1.3f);
        Stroke(g, w2, C(225, 20, 26, 46), 1.3f);
        Stroke(g, Open({ PointF(158.6f, 167.4f), PointF(155.4f, 170.6f), PointF(157.0f, 174.0f) }, 0.5f), C(120, 20, 26, 46), 1.1f);
        Stroke(g, Open({ PointF(173.4f, 167.4f), PointF(176.6f, 170.6f), PointF(175.0f, 174.0f) }, 0.5f), C(120, 20, 26, 46), 1.1f);
    }
    // 中心结 + 菱形蓝宝石
    {
        DrawEllipse(g, 166.0f, 171.2f, 4.4f, 4.2f, 0.0f, C(255, 62, 76, 114), C(235, 18, 24, 42), 1.2f);
        GraphicsPath gem;
        gem.AddPolygon((const PointF[]){
            PointF(166, 165.4f), PointF(170.3f, 171.2f), PointF(166, 177.0f), PointF(161.7f, 171.2f)
        }, 4);
        FillVGrad(g, gem, 165.0f, 177.0f, C(255, 176, 216, 248), C(255, 82, 140, 206));
        Stroke(g, gem, C(235, 32, 66, 116), 1.1f);
        FillEllipseC(g, 164.6f, 169.6f, 1.3f, 1.3f, C(240, 255, 255, 255));
        Stroke(g, gem, C(140, 255, 255, 255), 0.8f);
    }
    g.Restore(bowSt);
}

// ---------------------------------------------------------------- 10. 眼睛（四种状态：睁眼 / 眨眼 / 开心眯眼 / 睡眼）
inline void DrawEye(Graphics& g, float cx, float cy, float dir, const Pose& p) {
    const float rx = 14.9f, ry = 16.4f;
    // 眉毛（淡淡的细弧，被刘海半遮）
    Stroke(g, Open({ PointF(cx - dir * 8.0f, cy - 24.4f), PointF(cx - dir * 1.0f, cy - 26.6f), PointF(cx + dir * 8.6f, cy - 24.8f) }, 0.5f), Hs(kHairLine, 105), 1.3f);

    // 闭眼 / 开心 / 睡眼：先用肤色盖住眼球区域，再画睫毛弧线
    const bool closed = (p.sleep > 0.5f) || (p.blink > 0.5f);
    if (p.sleep > 0.5f || p.happy > 0.5f || closed) {
        FillEllipseC(g, cx, cy + 0.4f, rx + 1.2f, ry + 0.6f, C(255, 252, 226, 210));
        if (p.sleep > 0.5f) {
            // 睡着：平缓下垂的弧线 + 外侧睫毛
            Stroke(g, Open({ PointF(cx - dir * 11.4f, cy + 0.2f), PointF(cx - dir * 4.4f, cy + 4.8f), PointF(cx + dir * 4.6f, cy + 4.8f), PointF(cx + dir * 11.8f, cy + 0.8f) }, 0.55f), kLash, 2.8f);
            Stroke(g, Open({ PointF(cx + dir * 8.4f, cy + 3.6f), PointF(cx + dir * 10.4f, cy + 6.6f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx + dir * 3.2f, cy + 4.6f), PointF(cx + dir * 4.2f, cy + 7.6f) }, 0.5f), kLash, 1.4f);
            Stroke(g, Open({ PointF(cx - dir * 10.0f, cy - 4.0f), PointF(cx, cy - 6.0f), PointF(cx + dir * 10.0f, cy - 4.0f) }, 0.5f), C(150, 214, 166, 152), 1.3f);
        } else if (p.happy > 0.5f) {
            // 开心：弯弯的月牙笑眼
            Stroke(g, Open({ PointF(cx - dir * 12.0f, cy + 5.0f), PointF(cx - dir * 5.4f, cy - 4.4f), PointF(cx + dir * 5.4f, cy - 4.4f), PointF(cx + dir * 12.4f, cy + 5.4f) }, 0.55f), kLash, 3.1f);
            Stroke(g, Open({ PointF(cx - dir * 12.4f, cy + 5.4f), PointF(cx - dir * 14.4f, cy + 7.6f) }, 0.5f), kLash, 1.8f);
            Stroke(g, Open({ PointF(cx + dir * 12.6f, cy + 5.6f), PointF(cx + dir * 14.8f, cy + 7.4f) }, 0.5f), kLash, 1.8f);
            Stroke(g, Open({ PointF(cx - dir * 9.0f, cy - 1.0f), PointF(cx, cy - 7.8f), PointF(cx + dir * 9.0f, cy - 1.0f) }, 0.5f), C(140, 214, 166, 152), 1.2f);
        } else {
            // 眨眼：闭合弧线 + 外眼角睫毛
            Stroke(g, Open({ PointF(cx - dir * 12.8f, cy + 1.0f), PointF(cx - dir * 4.6f, cy + 5.4f), PointF(cx + dir * 4.8f, cy + 5.4f), PointF(cx + dir * 12.8f, cy + 1.4f) }, 0.55f), kLash, 2.9f);
            Stroke(g, Open({ PointF(cx + dir * 12.8f, cy + 1.4f), PointF(cx + dir * 15.2f, cy - 1.0f) }, 0.5f), kLash, 2.0f);
            Stroke(g, Open({ PointF(cx + dir * 8.8f, cy + 4.4f), PointF(cx + dir * 10.8f, cy + 7.2f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx - dir * 11.0f, cy - 2.6f), PointF(cx, cy - 4.8f), PointF(cx + dir * 11.0f, cy - 2.6f) }, 0.5f), C(150, 214, 166, 152), 1.2f);
        }
        return;
    }

    // ---------------- 睁眼
    // 眼白
    {
        GraphicsPath white;
        white.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        FillVGrad(g, white, cy - ry, cy + ry, C(255, 253, 251, 249), C(255, 236, 236, 240));
        // 上眼睑投影
        GraphicsState cs = g.Save();
        g.SetClip(&white);
        FillEllipseC(g, cx, cy - ry + 1.0f, rx + 2.0f, 5.4f, C(86, 96, 100, 128));
        g.Restore(cs);
    }
    // 虹膜
    {
        GraphicsPath clip;
        clip.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&clip);
        const float gx = cx + Sat(p.lookX, -1.0f, 1.0f) * 3.0f;
        const float gy = cy + 1.0f + Sat(p.lookY, -1.0f, 1.0f) * 2.0f;
        {
            GraphicsPath iris;
            iris.AddEllipse(gx - 11.4f, gy - 12.8f, 22.8f, 25.6f);
            FillVGrad(g, iris, gy - 12.8f, gy + 12.8f, C(255, 40, 52, 96), C(255, 150, 196, 232));
            FillEllipseC(g, gx, gy + 2.0f, 9.8f, 7.4f, C(80, 72, 112, 165));
            // 下半透明亮带
            FillEllipseC(g, gx, gy + 6.8f, 7.6f, 4.4f, C(140, 176, 222, 244));
            // 瞳孔
            FillEllipseC(g, gx, gy - 0.8f, 4.8f, 5.8f, C(255, 26, 30, 52));
            // 瞳孔外圈柔光
            GraphicsPath ring;
            ring.AddEllipse(gx - 6.4f, gy - 7.4f, 12.8f, 14.8f);
            Stroke(g, ring, C(95, 100, 144, 204), 1.4f);
            // 虹膜外圈
            Stroke(g, iris, kIrisRim, 1.8f);
            // 顶部暗影
            GraphicsState s2 = g.Save();
            GraphicsPath top;
            top.AddEllipse(gx - 12.0f, gy - 18.4f, 24.0f, 16.0f);
            FillSolid(g, top, C(52, 28, 36, 64));
            g.Restore(s2);
        }
        // 高光（左上方大圆点 + 右下方小圆点）
        FillEllipseC(g, gx - 5.8f, gy - 6.8f, 4.7f, 4.9f, C(250, 255, 255, 255));
        FillEllipseC(g, gx + 5.4f, gy + 6.8f, 2.5f, 2.5f, C(235, 255, 255, 255));
        FillEllipseC(g, gx + 7.0f, gy - 5.0f, 1.3f, 1.3f, C(210, 255, 255, 255));
        g.Restore(cs);
    }
    // 上睫毛（粗眼线 + 眼尾上挑）
    {
        GraphicsPath lash;
        AddClosed(lash, {
            PointF(cx - dir * (rx - 0.4f), cy + 0.2f),
            PointF(cx - dir * (rx - 1.0f), cy - ry * 0.58f),
            PointF(cx - dir * 6.0f, cy - ry - 2.2f),
            PointF(cx + dir * 3.0f, cy - ry - 2.6f),
            PointF(cx + dir * (rx - 2.4f), cy - ry * 0.64f),
            PointF(cx + dir * (rx + 3.4f), cy - ry * 0.22f),
            PointF(cx + dir * (rx + 0.2f), cy + 1.4f),
            PointF(cx + dir * (rx - 3.0f), cy - ry * 0.36f),
            PointF(cx + dir * 2.0f, cy - ry + 2.8f),
            PointF(cx - dir * 6.0f, cy - ry + 3.0f),
            PointF(cx - dir * (rx - 2.8f), cy - ry * 0.34f),
            PointF(cx - dir * (rx - 2.4f), cy + 0.6f)
        }, 0.45f);
        FillSolid(g, lash, kLash);
        // 眼尾小睫毛
        GraphicsPath fl;
        AddClosed(fl, {
            PointF(cx + dir * (rx + 0.6f), cy - ry * 0.30f), PointF(cx + dir * (rx + 4.6f), cy - ry * 0.62f),
            PointF(cx + dir * (rx + 2.0f), cy - ry * 0.04f)
        }, 0.4f);
        FillSolid(g, fl, kLash);
        // 下眼线
        Stroke(g, Open({ PointF(cx - dir * 9.6f, cy + ry * 0.78f), PointF(cx, cy + ry - 0.6f), PointF(cx + dir * 9.8f, cy + ry * 0.74f) }, 0.5f), C(150, 70, 62, 84), 1.2f);
        // 双眼皮褶皱
        Stroke(g, Open({ PointF(cx - dir * 10.4f, cy - ry - 3.2f), PointF(cx, cy - ry - 5.0f), PointF(cx + dir * 10.8f, cy - ry - 3.0f) }, 0.5f), C(185, 206, 160, 150), 1.3f);
    }
}

// ---------------------------------------------------------------- 11. 头部（脸、腮红、眼、嘴、刘海、侧发、发箍、蝴蝶结、呆毛）
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    // ---- 脸
    {
        GraphicsPath face;
        AddClosed(face, {
            PointF(166, 67), PointF(196, 71), PointF(216, 87), PointF(224, 111), PointF(219, 134),
            PointF(203, 150), PointF(183, 159), PointF(166, 162), PointF(149, 159), PointF(129, 150),
            PointF(113, 134), PointF(108, 111), PointF(116, 87), PointF(136, 71)
        }, 0.5f);
        FillVGrad(g, face, 70.0f, 160.0f, kSkinTop, kSkinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        FillEllipseC(g, 116.0f, 132.0f, 8.0f, 20.0f, C(70, 250, 190, 170));
        FillEllipseC(g, 216.0f, 132.0f, 8.0f, 20.0f, C(70, 250, 190, 170));
        // 刘海投在额头上的浅影
        FillEllipseC(g, 166.0f, 106.0f, 58.0f, 17.0f, C(52, 198, 160, 156));
        g.Restore(cs);
        Stroke(g, face, kSkinLine, 1.3f);
    }
    // ---- 腮红（软圆 + 斜线）
    for (int s = 0; s < 2; ++s) {
        const float bx = s == 0 ? 124.5f : 207.5f;
        const float by = 147.5f;
        FillEllipseC(g, bx, by, 10.0f, 5.8f, kBlush);
        FillEllipseC(g, bx, by, 7.4f, 4.2f, C(60, 250, 172, 162));
        for (int i = -1; i <= 1; ++i)
            StrokeStraight(g, bx + i * 4.6f - 1.6f, by + 3.0f, bx + i * 4.6f + 1.8f, by - 3.0f, kBlushLine, 1.1f);
    }
    // ---- 眼睛
    DrawEye(g, 138.5f, 129.0f, -1.0f, p);
    DrawEye(g, 193.5f, 129.0f, 1.0f, p);

    // ---- 嘴
    if (p.sleep > 0.5f) {
        DrawEllipse(g, 166.0f, 143.4f, 3.1f, 3.6f, 0.0f, C(255, 206, 100, 96), C(255, 128, 60, 64), 1.2f);
        FillEllipseC(g, 166.0f, 145.0f, 2.0f, 1.4f, C(255, 242, 156, 144));
    } else {
        const float open = Sat(p.mouth, 0.0f, 1.0f) + (p.happy > 0.5f ? 0.55f : 0.0f);
        const float mw = 7.0f + open * 2.4f;
        const float mh = 5.6f + open * 4.2f;
        const float my = 139.2f;
        GraphicsPath mo;
        AddClosed(mo, {
            PointF(166 - mw, my), PointF(166 - mw * 0.5f, my - 1.0f), PointF(166, my - 1.3f),
            PointF(166 + mw * 0.5f, my - 1.0f), PointF(166 + mw, my), PointF(166 + mw * 0.78f, my + mh * 0.62f),
            PointF(166 + mw * 0.36f, my + mh), PointF(166, my + mh * 1.06f), PointF(166 - mw * 0.36f, my + mh),
            PointF(166 - mw * 0.78f, my + mh * 0.62f)
        }, 0.48f);
        FillVGrad(g, mo, my - 1.0f, my + mh + 1.0f, C(255, 190, 88, 88), C(255, 236, 132, 122));
        GraphicsPath tg;
        AddClosed(tg, {
            PointF(166 - mw * 0.56f, my + mh * 0.76f), PointF(166, my + mh * 0.60f), PointF(166 + mw * 0.56f, my + mh * 0.76f),
            PointF(166 + mw * 0.34f, my + mh * 0.98f), PointF(166, my + mh * 1.04f), PointF(166 - mw * 0.34f, my + mh * 0.98f)
        }, 0.5f);
        FillSolid(g, tg, C(255, 246, 158, 148));
        Stroke(g, mo, C(230, 130, 58, 64), 1.25f);
        Stroke(g, Open({ PointF(166 - mw, my), PointF(166, my - 1.3f), PointF(166 + mw, my) }, 0.5f), C(220, 120, 56, 62), 1.4f);
    }
    // ---- 小鼻子
    FillEllipseC(g, 166.0f, 137.6f, 1.1f, 0.8f, C(120, 220, 150, 132));

    // ---- 女仆发箍（白色扇贝花边 + 奶油色发带，在头发后面，只露出上半圈）
    {
        const float ecx = 166.0f, ecy = 88.0f;
        // 扇贝花边（外侧一圈连续小圆）
        const int n = 13;
        for (int i = 0; i < n; ++i) {
            const float deg = 184.0f + (float)i * (172.0f / (float)(n - 1));
            const float rad = deg * kPi / 180.0f;
            const float px = ecx - 75.0f * std::cos(rad);
            const float py = ecy + 64.0f * std::sin(rad);
            DrawCircle(g, px, py, 9.6f, kLaceFill, kLaceLine, 1.15f);
            FillEllipseC(g, px + 1.8f, py + 3.2f, 5.4f, 4.4f, C(42, 212, 206, 212));
        }
        // 发带主体
        GraphicsPath band;
        {
            std::vector<PointF> bp;
            for (int i = 0; i <= 26; ++i) {
                const float deg = 184.0f + (float)i * (172.0f / 26.0f);
                const float rad = deg * kPi / 180.0f;
                bp.push_back(PointF(ecx - 71.0f * std::cos(rad), ecy + 60.0f * std::sin(rad)));
            }
            band.AddLines(bp.data(), (INT)bp.size());
        }
        Stroke(g, band, C(255, 247, 243, 238), 17.5f);
        Stroke(g, band, C(185, 198, 190, 200), 1.3f);
        // 发带上的浅阴影（下缘）
        {
            GraphicsPath bandSh;
            std::vector<PointF> bp;
            for (int i = 0; i <= 26; ++i) {
                const float deg = 190.0f + (float)i * (160.0f / 26.0f);
                const float rad = deg * kPi / 180.0f;
                bp.push_back(PointF(ecx - 63.5f * std::cos(rad), ecy + 52.5f * std::sin(rad)));
            }
            bandSh.AddLines(bp.data(), (INT)bp.size());
            Stroke(g, bandSh, C(120, 198, 188, 196), 2.2f);
        }
        // 发带小珠点
        for (int i = 0; i < 9; ++i) {
            const float deg = 196.0f + (float)i * (148.0f / 8.0f);
            const float rad = deg * kPi / 180.0f;
            FillEllipseC(g, ecx - 70.0f * std::cos(rad), ecy + 59.0f * std::sin(rad), 1.5f, 1.5f, C(170, 176, 172, 196));
        }
    }

    // ---- 前发（头顶 + 刘海一片连成整体：发顶深蓝，往下渐亮，发梢是几个尖尖的刘海束）
    {
        GraphicsPath bg;
        AddClosed(bg, {
            PointF(99, 98), PointF(96, 78), PointF(108, 54), PointF(134, 38), PointF(166, 34),
            PointF(196, 36), PointF(222, 51), PointF(236, 78), PointF(234, 98),
            PointF(226, 118), PointF(216, 98), PointF(205, 122), PointF(192, 95),
            PointF(179, 128), PointF(158, 94), PointF(147, 121), PointF(134, 96),
            PointF(122, 116), PointF(110, 100)
        }, 0.42f);
        FillVGrad(g, bg, 35.0f, 133.0f, C(255, 64, 78, 138), C(255, 96, 116, 174));
        GraphicsState cs = g.Save();
        g.SetClip(&bg);
        // 发顶高光：一条柔和的弧形亮带 + 细碎亮点
        // 右上方大块暗面（增加发顶体积）
        FillEllipseC(g, 212.0f, 62.0f, 34.0f, 22.0f, C(46, 40, 52, 104));
        // 左上方一块柔光
        FillEllipseC(g, 133.0f, 64.0f, 28.0f, 13.0f, C(44, 96, 170, 214));
        Stroke(g, Open({ PointF(112, 74), PointF(122, 64), PointF(138, 58.6f) }, 0.5f), C(84, 120, 190, 218), 3.2f);
        Stroke(g, Open({ PointF(118, 68), PointF(130, 60.6f), PointF(146, 56.6f) }, 0.5f), C(130, 190, 216, 240), 2.0f);
        Stroke(g, Open({ PointF(112, 78), PointF(116, 86) }, 0.5f), C(70, 110, 186, 210), 2.6f);
        Stroke(g, Open({ PointF(120, 72), PointF(124, 80) }, 0.5f), C(70, 110, 186, 206), 2.4f);
        Stroke(g, Open({ PointF(176, 54), PointF(186, 56), PointF(194, 60) }, 0.5f), C(90, 150, 204, 216), 2.4f);
        FillEllipseC(g, 168.0f, 52.0f, 2.2f, 1.6f, C(90, 150, 204, 214));
        // 刘海高光：柔和亮带
        FillEllipseC(g, 152.0f, 86.0f, 30.0f, 8.0f, C(36, 80, 150, 200));
        Stroke(g, Open({ PointF(126, 89), PointF(140, 85), PointF(158, 84), PointF(176, 85.4f), PointF(192, 90) }, 0.5f), C(110, 150, 200, 224), 2.0f);
        FillEllipseC(g, 144.0f, 83.0f, 6.0f, 2.2f, C(110, 180, 212, 236));
        FillEllipseC(g, 170.0f, 81.6f, 3.2f, 1.8f, C(100, 176, 210, 226));
        // 刘海分束的暗槽（发束交界处的柔和阴影）
        FillEllipseC(g, 180.0f, 116.0f, 3.4f, 11.0f, C(40, 44, 56, 78));
        FillEllipseC(g, 147.0f, 110.0f, 3.2f, 9.0f, C(34, 44, 56, 78));
        FillEllipseC(g, 205.0f, 112.0f, 3.0f, 8.0f, C(34, 44, 56, 74));
        FillEllipseC(g, 123.0f, 108.0f, 2.8f, 8.0f, C(34, 44, 56, 70));
        g.Restore(cs);
        Stroke(g, bg, Hs(kHairLine, 170), 1.35f);
        // 发顶发丝
        Stroke(g, Open({ PointF(166, 37), PointF(150, 50), PointF(136, 70), PointF(126, 90) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ PointF(166, 37), PointF(182, 50), PointF(198, 66), PointF(212, 86) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ PointF(160, 38), PointF(138, 47), PointF(118, 65), PointF(108, 86) }, 0.5f), Hs(kHairLine, 130), 1.2f);
        Stroke(g, Open({ PointF(172, 38), PointF(196, 44), PointF(214, 61), PointF(224, 82) }, 0.5f), Hs(kHairLine, 130), 1.2f);
        // 刘海发丝：从发旋处向下发散，顺着发束的走向弯曲
        Stroke(g, Open({ PointF(160, 56), PointF(166, 78), PointF(173, 100), PointF(179, 125) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ PointF(152, 58), PointF(152, 78), PointF(149, 98), PointF(147, 116) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ PointF(172, 56), PointF(186, 76), PointF(198, 98), PointF(204, 119) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ PointF(146, 60), PointF(138, 78), PointF(128, 94), PointF(123, 112) }, 0.5f), Hs(kHairLine, 140), 1.2f);
        Stroke(g, Open({ PointF(180, 56), PointF(202, 70), PointF(216, 88), PointF(225, 112) }, 0.5f), Hs(kHairLine, 140), 1.2f);
        Stroke(g, Open({ PointF(140, 62), PointF(126, 76), PointF(114, 88), PointF(110, 98) }, 0.5f), Hs(kHairLine, 120), 1.1f);
    }

    // ---- 两侧长侧发（在脸与肩前面，贴着脸颊外侧垂下，发尾渐变成青色并带波浪卷）
    auto sideLock = [&](bool right) {
        const float s = right ? 1.0f : -1.0f;
        auto Q = [&](float x, float y) { return PointF(166.0f + s * x, y); };
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 92.0f);
        g.RotateTransform(hairSway * (right ? 3.2f : 2.6f));
        g.TranslateTransform(-166.0f, -92.0f);
        GraphicsPath lk;
        if (right) {
            AddClosed(lk, {
                Q(44, 86), Q(68, 98), Q(82, 120), Q(88, 144), Q(94, 166), Q(86, 180), Q(98, 190),
                Q(87, 200), Q(102, 206), Q(92, 221), Q(72, 213), Q(62, 196), Q(57, 178), Q(51, 156),
                Q(46, 130), Q(44, 104)
            }, 0.45f);
        } else {
            AddClosed(lk, {
                Q(46, 86), Q(66, 98), Q(80, 120), Q(86, 144), Q(91, 166), Q(84, 180), Q(95, 190),
                Q(84, 199), Q(98, 210), Q(78, 206), Q(68, 192), Q(62, 176), Q(53, 158), Q(48, 132),
                Q(46, 104)
            }, 0.45f);
        }
        FillVGrad(g, lk, 84.0f, 214.0f, kHairTop, kHairLow);
        GraphicsState cs = g.Save();
        g.SetClip(&lk);
        OverlayBand(g, 166.0f, 224.0f, C(0, kHairLow.GetR(), kHairLow.GetG(), kHairLow.GetB()), C(205, kHairTip.GetR(), kHairTip.GetG(), kHairTip.GetB()));
        FillEllipseC(g, 166.0f + s * 80.0f, 198.0f, 10.0f, 16.0f, C(70, 196, 232, 248));
        g.Restore(cs);
        Stroke(g, lk, Hs(kHairLine, 205), 1.4f);
        // 亮发丝 + 发丝线
        Stroke(g, Open({ Q(52, 98), Q(66, 128), Q(72, 156), Q(71, 184) }, 0.5f), Hs(kHairShine, 115), 2.6f);
        Stroke(g, Open({ Q(62, 148), Q(70, 174), Q(71, 198) }, 0.5f), Hs(kHairShine, 90), 2.0f);
        Stroke(g, Open({ Q(58, 96), Q(74, 124), Q(80, 156), Q(79, 188), Q(88, 204) }, 0.5f), Hs(kHairLine, 150), 1.2f);
        Stroke(g, Open({ Q(50, 110), Q(58, 138), Q(62, 168), Q(68, 196) }, 0.5f), Hs(kHairLine, 130), 1.1f);
        g.Restore(st);
    };
    sideLock(false);
    sideLock(true);

    // ---- 右侧蓝色蝴蝶结 + 飘带（戴在发箍右侧）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(247.0f, 94.0f);
        g.RotateTransform(-10.0f + hairSway * 2.6f);
        g.TranslateTransform(-247.0f, -94.0f);
        GraphicsPath t1, t2;
        AddClosed(t1, { PointF(246, 99), PointF(252, 120), PointF(258.6f, 124), PointF(257.0f, 112), PointF(266.0f, 115), PointF(252, 94) }, 0.35f);
        AddClosed(t2, { PointF(249.6f, 97), PointF(262, 110), PointF(268.6f, 111.6f), PointF(264.6f, 101.6f), PointF(272.6f, 103.6f), PointF(255, 92) }, 0.35f);
        FillVGrad(g, t1, 94.0f, 125.0f, C(255, 128, 172, 216), C(255, 84, 130, 182));
        FillVGrad(g, t2, 92.0f, 112.0f, C(255, 118, 164, 212), C(255, 80, 126, 180));
        Stroke(g, t1, kBowLine, 1.3f);
        Stroke(g, t2, kBowLine, 1.3f);
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(244.4f, 93), PointF(232, 80.4f), PointF(224.4f, 88), PointF(226.6f, 102), PointF(243, 97.4f) }, 0.45f);
        AddClosed(l2, { PointF(250.0f, 93), PointF(262, 78.4f), PointF(272, 83.4f), PointF(272.6f, 97.4f), PointF(251.4f, 97.4f) }, 0.45f);
        FillVGrad(g, l1, 80.0f, 103.0f, kBowTop, kBowBot);
        FillVGrad(g, l2, 78.0f, 100.0f, kBowTop, kBowBot);
        Stroke(g, l1, kBowLine, 1.4f);
        Stroke(g, l2, kBowLine, 1.4f);
        Stroke(g, Open({ PointF(241.6f, 92.4f), PointF(231.4f, 85.4f) }, 0.5f), kBowLine, 1.1f);
        Stroke(g, Open({ PointF(252.4f, 92.0f), PointF(263.0f, 84.0f) }, 0.5f), kBowLine, 1.1f);
        FillEllipseC(g, 231.4f, 88.6f, 3.0f, 2.2f, C(90, 214, 232, 248));
        FillEllipseC(g, 264.0f, 85.8f, 3.4f, 2.4f, C(90, 214, 232, 248));
        DrawEllipse(g, 247.0f, 94.4f, 5.4f, 5.0f, 4.0f, C(255, 158, 198, 232), kBowLine, 1.4f);
        FillEllipseC(g, 245.4f, 92.6f, 1.8f, 1.4f, C(200, 255, 255, 255));
        g.Restore(st);
    }

    // ---- 呆毛（细长弯钩，随风轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(165.0f, 42.0f);
        g.RotateTransform(hairSway * 5.0f);
        g.TranslateTransform(-165.0f, -42.0f);
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(168, 45), PointF(161, 30), PointF(147, 14), PointF(131, 8), PointF(116, 14),
            PointF(128, 13.8f), PointF(142.5f, 21.5f), PointF(155, 36), PointF(163, 49)
        }, 0.55f);
        FillVGrad(g, ah, 8.0f, 48.0f, C(255, 100, 118, 168), C(255, 66, 80, 130));
        Stroke(g, ah, Hs(kHairLine, 205), 1.3f);
        Stroke(g, Open({ PointF(156, 32), PointF(143, 17), PointF(128, 11.4f) }, 0.5f), Hs(kHairShine, 140), 1.6f);
        g.Restore(st);
    }
}

}  // namespace detail

// ---- 对外入口：在 340x310 逻辑画布上绘制完整的蓝发鲸鱼女仆
inline void Draw(Graphics& g, const Pose& pose) {
    using namespace detail;
    const Pose& p = pose;
    const float t = p.t;
    const float amp = p.amp;
    const float br = p.breath ? std::sin(t * 2.1f) : 0.0f;

    GraphicsState root = g.Save();
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetPixelOffsetMode(PixelOffsetModeHighQuality);
    // 以脚底为轴的倾斜 + 起跳压扁/拉长
    g.TranslateTransform(kCX, kBaseY);
    g.RotateTransform(p.tilt);
    g.ScaleTransform(1.0f - p.squash * 0.55f, 1.0f + p.squash);
    g.TranslateTransform(-kCX, -kBaseY);

    const float bodyDy = br * 1.1f * amp;
    const float hairSway = p.hairOn ? Sat((p.hair != 0.0f ? p.hair : std::sin(t * 1.6f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float tailWag = p.tailOn ? Sat((p.tail != 0.0f ? p.tail : std::sin(t * 2.2f + 0.6f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float finWig  = p.finOn ? Sat((p.fin != 0.0f ? p.fin : std::sin(t * 1.9f + 0.4f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float arm = Sat(p.arm, -1.4f, 1.4f);

    // ---- 1. 后发（跟着头和呼吸轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 110.0f);
        g.RotateTransform(p.headTilt * 0.35f);
        g.TranslateTransform(-166.0f, -110.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 2. 鲸鳍耳（在头发后面，只露出两侧）
    DrawFins(g, finWig);

    // ---- 3. 鲸尾
    DrawTail(g, tailWag);

    // ---- 4. 双腿白袜 + 玛丽珍鞋
    DrawLeg(g, 158.0f, false);
    DrawLeg(g, 191.0f, true);

    // ---- 5. 身体（呼吸时腰腹轻微鼓起）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 250.0f);
        g.ScaleTransform(1.0f + 0.012f * br * amp, 1.0f + 0.008f * br * amp);
        g.TranslateTransform(-166.0f, -250.0f + bodyDy * 0.35f);
        DrawSkirt(g);
        DrawBodice(g);
        DrawApron(g);
        DrawArmCup(g, p, arm);
        DrawCollar(g);
        g.Restore(st);
    }

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 158.0f);
        g.RotateTransform(p.headTilt);
        g.ScaleTransform(0.93f, 0.93f);
        g.TranslateTransform(-166.0f, -158.0f + bodyDy / 0.93f);
        DrawHead(g, p, hairSway);
        g.Restore(st);
    }

    // ---- 7. 睡着时飘出的 Zzz
    if (p.sleep > 0.5f) {
        for (int i = 0; i < 2; ++i) {
            const float ph = std::fmod(t * 0.45f + (float)i * 0.5f, 1.0f);
            const float a = std::sin(kPi * ph) * 0.75f;
            if (a <= 0.05f) continue;
            const float zx = 232.0f + ph * 14.0f + (float)i * 6.0f;
            const float zy = 66.0f - ph * 22.0f - (float)i * 4.0f;
            const float r = 4.2f + (float)i * 1.6f;
            const Color c = C((int)(a * 255.0f), 196, 222, 248);
            StrokeStraight(g, zx - r, zy - r, zx + r, zy - r, c, 1.8f);
            StrokeStraight(g, zx + r, zy - r, zx - r, zy + r, c, 1.8f);
            StrokeStraight(g, zx - r, zy + r, zx + r, zy + r, c, 1.8f);
        }
    }

    g.Restore(root);
}

}  // namespace whaleart