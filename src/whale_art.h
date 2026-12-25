// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
//
// 坐标体系：按原版角色截图逐部位测量的比例排版——
//   后发最宽 x 62..286，脸 x 122..210（下巴 y 176），眼中心 (141/191, 143)，
//   领结 y 183，束腰 y 200..217，围裙 y 218..262，深蓝裙摆到 y 276，
//   白色衬裙荷叶边到 y 282，鞋底 y 297。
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
    float arm = 0.0f;        // 双手上下（-1 ～ 1）
    float tail = 0.0f;       // 尾巴摆动（-1 ～ 1）
    float hair = 0.0f;       // 头发飘动（-1 ～ 1）
    float fin = 0.0f;        // 耳鳍扇动（-1 ～ 1）
    float steam = 0.0f;      // 气泡强度（0 ～ 1，外部按时间算好）
    bool breath = true;      // 呼吸起伏
    bool hairOn = true;      // 头发飘动
    bool tailOn = true;      // 尾巴摆动
    bool blinkOn = true;     // 眨眼
    bool finOn = true;       // 耳鳍扇动
    bool steamOn = true;     // 气泡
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

// ================================================================ 配色（取自原版角色截图取色）
static const Color kHairDeep   = C(255, 68, 84, 126);
static const Color kHairTop    = C(255, 78, 94, 142);
static const Color kHairMid    = C(255, 86, 106, 154);
static const Color kHairLow    = C(255, 108, 146, 188);
static const Color kHairTip    = C(255, 140, 186, 220);
static const Color kHairLine   = C(205, 44, 54, 92);
static const Color kHairShine  = C(165, 142, 170, 212);
static const Color kSkinTop    = C(255, 253, 233, 223);
static const Color kSkinBot    = C(255, 248, 214, 198);
static const Color kSkinLine   = C(200, 198, 140, 124);
static const Color kBlush      = C(115, 246, 158, 150);
static const Color kDressTop   = C(255, 64, 70, 102);
static const Color kDressMid   = C(255, 52, 57, 86);
static const Color kDressDark  = C(255, 40, 44, 70);
static const Color kDressLine  = C(215, 26, 29, 50);
static const Color kDressLight = C(255, 88, 94, 134);
static const Color kApronTop   = C(255, 248, 245, 243);
static const Color kApronBot   = C(255, 232, 226, 228);
static const Color kLaceFill   = C(255, 251, 248, 246);
static const Color kLaceLine   = C(205, 190, 186, 202);
static const Color kApronLine  = C(185, 178, 172, 190);
static const Color kGold       = C(235, 186, 160, 122);
static const Color kGoldLight  = C(255, 224, 204, 170);
static const Color kGoldDark   = C(220, 118, 100, 74);
static const Color kBowTop     = C(255, 146, 186, 224);
static const Color kBowBot     = C(255, 84, 130, 178);
static const Color kBowLine    = C(220, 46, 84, 132);
static const Color kFinTop     = C(255, 68, 74, 110);
static const Color kFinBot     = C(255, 46, 50, 82);
static const Color kFinBelly   = C(250, 178, 176, 202);
static const Color kFinBellySh = C(230, 140, 140, 170);
static const Color kFinLine    = C(225, 22, 26, 46);
static const Color kTailTop    = C(255, 102, 120, 160);
static const Color kTailMid    = C(255, 76, 90, 128);
static const Color kTailBot    = C(255, 60, 72, 104);
static const Color kTailBelly  = C(240, 180, 186, 212);
static const Color kTailLine   = C(220, 28, 34, 58);
static const Color kShoe       = C(255, 56, 60, 94);
static const Color kShoeDark   = C(255, 36, 39, 64);
static const Color kShoeLine   = C(235, 20, 22, 40);
static const Color kLash       = C(255, 44, 38, 54);
static const Color kIrisRim    = C(255, 36, 40, 68);
static const Color kWhaleInk   = C(255, 96, 128, 176);
static const Color kWhaleInkD  = C(255, 64, 92, 140);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 1. 后发（蓬松长卷发：上段灰蓝、下段渐青、发梢翻卷）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 130.0f ? 0.0f : (y - 130.0f) / 136.0f;
        return x + sway * w * w * 9.0f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };
    GraphicsPath hair;
    AddClosed(hair, {
        P(166, 50), P(138, 53), P(114, 63), P(99, 82), P(90, 104), P(84, 128),
        P(80, 150), P(72, 170), P(82, 184), P(68, 200), P(78, 214), P(62, 228),
        P(74, 242), P(64, 256), P(82, 266), P(98, 258), P(112, 266), P(128, 258),
        P(146, 266), P(166, 262), P(188, 266), P(208, 260), P(224, 268), P(242, 260),
        P(258, 268), P(268, 252), P(256, 242), P(278, 230), P(266, 214), P(286, 200),
        P(272, 186), P(282, 168), P(268, 152), P(272, 132), P(262, 110), P(248, 88),
        P(232, 70), P(206, 55), P(166, 50)
    }, 0.50f);
    FillVGrad(g, hair, 52.0f, 246.0f, kHairTop, C(255, 88, 114, 162));

    GraphicsState cs = g.Save();
    g.SetClip(&hair);
    // 下段青色渐变（只在低处发尾泛青）
    OverlayBand(g, 186.0f, 276.0f, C(0, 100, 132, 176), C(185, 126, 172, 212));
    // 身体后面的内层暗部（把两侧头发分层）
    {
        GraphicsPath dk;
        AddClosed(dk, {
            P(152, 80), P(138, 140), P(134, 196), P(142, 250), P(190, 250), P(198, 196),
            P(192, 140), P(180, 80)
        }, 0.5f);
        FillSolid(g, dk, C(70, 42, 52, 96));
        // 两侧发尾青色高光块（翻卷处）
        GraphicsPath tp1, tp2;
        AddClosed(tp1, { P(84, 196), P(64, 210), P(66, 228), P(82, 236), P(72, 252), P(94, 256), P(108, 240), P(102, 218) }, 0.5f);
        FillSolid(g, tp1, C(78, 128, 176, 216));
        AddClosed(tp2, { P(274, 192), P(280, 212), P(266, 228), P(252, 240), P(256, 258), P(236, 254), P(236, 232), P(252, 216), P(264, 204) }, 0.5f);
        FillSolid(g, tp2, C(78, 128, 176, 216));
    }
    g.Restore(cs);

    // 发丝线（深色，顺波浪走向）
    Stroke(g, Open({ P(112, 92), P(98, 130), P(88, 166), P(80, 196), P(70, 214) }, 0.5f), Hs(kHairLine, 150), 1.3f);
    Stroke(g, Open({ P(124, 76), P(106, 118), P(98, 160), P(90, 198), P(80, 232), P(74, 252) }, 0.5f), Hs(kHairLine, 140), 1.3f);
    Stroke(g, Open({ P(136, 64), P(116, 112), P(110, 164), P(102, 210), P(98, 244) }, 0.5f), Hs(kHairLine, 125), 1.2f);
    Stroke(g, Open({ P(152, 58), P(144, 130), P(142, 190), P(148, 244) }, 0.5f), Hs(kHairLine, 95), 1.2f);
    Stroke(g, Open({ P(180, 58), P(190, 130), P(192, 190), P(186, 244) }, 0.5f), Hs(kHairLine, 95), 1.2f);
    Stroke(g, Open({ P(210, 68), P(234, 116), P(248, 162), P(256, 204), P(262, 242) }, 0.5f), Hs(kHairLine, 150), 1.3f);
    Stroke(g, Open({ P(224, 78), P(252, 118), P(268, 160), P(276, 198), P(270, 232), P(260, 254) }, 0.5f), Hs(kHairLine, 140), 1.3f);
    Stroke(g, Open({ P(240, 90), P(262, 122), P(274, 154), P(280, 186), P(270, 214) }, 0.5f), Hs(kHairLine, 125), 1.2f);
    // 亮发丝（波浪高光）
    Stroke(g, Open({ P(118, 96), P(103, 134), P(94, 170), P(86, 202) }, 0.5f), Hs(kHairShine, 120), 2.6f);
    Stroke(g, Open({ P(236, 104), P(258, 140), P(270, 176), P(276, 204) }, 0.5f), Hs(kHairShine, 130), 2.8f);
    Stroke(g, Open({ P(244, 122), P(264, 156), P(272, 186) }, 0.5f), Hs(kHairShine, 85), 2.0f);
    Stroke(g, Open({ P(126, 104), P(110, 144), P(102, 184), P(88, 216) }, 0.5f), Hs(kHairShine, 80), 2.2f);
    Stroke(g, Open({ P(82, 204), P(70, 220), P(66, 236) }, 0.5f), Hs(kHairShine, 150), 2.6f);
    Stroke(g, Open({ P(276, 196), P(268, 214), P(256, 232) }, 0.5f), Hs(kHairShine, 150), 2.6f);
    Stroke(g, Open({ P(94, 240), P(104, 252) }, 0.5f), Hs(kHairShine, 130), 2.4f);
    Stroke(g, Open({ P(244, 250), P(256, 256) }, 0.5f), Hs(kHairShine, 130), 2.4f);
    // 外轮廓（细而柔）
    Stroke(g, hair, C(150, 44, 54, 94), 1.25f);
}

// ---------------------------------------------------------------- 2. 鲸鳍耳（水平略下斜的叶形鳍：背深蓝、腹灰紫）
inline void DrawFins(Graphics& g, float finWig) {
    // ---- 右耳鳍：根部 (224,132) → 鳍尖 (274,158)，中等大小下斜叶形（背深蓝、腹灰紫）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(224.0f, 134.0f);
        g.RotateTransform(7.0f + finWig * 8.0f);
        g.TranslateTransform(-224.0f, -134.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(224, 125), PointF(240, 127), PointF(255, 135), PointF(266, 146), PointF(274, 158),
            PointF(263, 161), PointF(248, 159), PointF(234, 152), PointF(223, 143)
        }, 0.5f);
        FillVGrad(g, fin, 124.0f, 162.0f, C(255, 86, 94, 134), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(228, 142), PointF(242, 150), PointF(258, 157), PointF(276, 158),
            PointF(262, 165), PointF(244, 163), PointF(228, 155)
        }, 0.45f);
        FillVGrad(g, belly, 141.0f, 164.0f, kFinBelly, kFinBellySh);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.5f);
        Stroke(g, Open({ PointF(236, 130), PointF(252, 136), PointF(264, 146) }, 0.5f), C(150, 158, 190, 190), 1.8f);
        g.Restore(st);
    }
    // ---- 左耳鳍：根部 (110,138) → 鳍尖 (60,162)
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(110.0f, 140.0f);
        g.RotateTransform(-7.0f - finWig * 8.0f);
        g.TranslateTransform(-110.0f, -140.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(110, 131), PointF(94, 133), PointF(79, 141), PointF(68, 152), PointF(60, 162),
            PointF(71, 166), PointF(86, 164), PointF(100, 157), PointF(111, 148)
        }, 0.5f);
        FillVGrad(g, fin, 130.0f, 167.0f, C(255, 86, 94, 134), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(108, 149), PointF(92, 157), PointF(76, 163), PointF(58, 162),
            PointF(70, 169), PointF(88, 167), PointF(106, 159)
        }, 0.45f);
        FillVGrad(g, belly, 149.0f, 170.0f, kFinBelly, kFinBellySh);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.5f);
        Stroke(g, Open({ PointF(100, 154), PointF(84, 160), PointF(72, 162) }, 0.5f), C(150, 158, 190, 180), 1.8f);
        g.Restore(st);
    }
}

// ---------------------------------------------------------------- 3. 鲸尾（从裙后向右后方翘起的大尾鳍）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(212.0f, 250.0f);
    g.RotateTransform(wag * 5.5f);
    g.TranslateTransform(-212.0f, -250.0f);
    GraphicsPath tl;
    AddClosed(tl, {
        PointF(202, 244), PointF(222, 233), PointF(242, 221), PointF(260, 212), PointF(274, 204),
        PointF(280, 193), PointF(290, 182), PointF(300, 178), PointF(304, 186), PointF(297, 197),
        PointF(285, 205), PointF(297, 214), PointF(303, 225), PointF(298, 234), PointF(286, 230),
        PointF(276, 222), PointF(262, 226), PointF(244, 238), PointF(226, 251), PointF(207, 259)
    }, 0.48f);
    FillVGrad(g, tl, 180.0f, 258.0f, kTailTop, kTailBot);
    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    GraphicsPath belly;
    AddClosed(belly, {
        PointF(200, 250), PointF(226, 245), PointF(246, 232), PointF(264, 221), PointF(276, 219),
        PointF(288, 228), PointF(299, 233), PointF(290, 238), PointF(274, 230), PointF(256, 240),
        PointF(232, 255), PointF(208, 263)
    }, 0.45f);
    FillSolid(g, belly, kTailBelly);
    Stroke(g, Open({ PointF(214, 240), PointF(238, 224), PointF(260, 212), PointF(276, 200) }, 0.5f), C(60, 130, 148, 190), 2.6f);
    g.Restore(cs);
    Stroke(g, tl, kTailLine, 1.5f);
    Stroke(g, Open({ PointF(286, 190), PointF(296, 184) }, 0.5f), C(120, 140, 176, 200), 1.8f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 4. 腿：白袜 + 深蓝玛丽珍鞋（裙下只露一小截）
inline void DrawLeg(Graphics& g, float cx, bool right) {
    // 袜口荷叶边（被衬裙遮住大半）
    for (int i = -2; i <= 2; ++i)
        DrawCircle(g, cx + i * 4.2f, 269.0f, 3.4f, kLaceFill, kLaceLine, 0.9f);
    // 白袜
    {
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(cx - 8.4f, 269), PointF(cx + 8.4f, 269), PointF(cx + 8.8f, 276), PointF(cx + 9.0f, 283),
            PointF(cx - 9.0f, 283), PointF(cx - 8.8f, 276)
        }, 0.35f);
        FillVGrad(g, sock, 268.0f, 284.0f, C(255, 251, 249, 246), C(255, 226, 220, 228));
        Stroke(g, sock, kLaceLine, 1.0f);
        // 袜侧小蝴蝶结
        const float bx = cx + (right ? 5.4f : -5.4f), by = 275.0f;
        FillEllipseC(g, bx - 2.4f, by, 2.6f, 1.7f, kDressMid);
        FillEllipseC(g, bx + 2.4f, by, 2.6f, 1.7f, kDressMid);
        FillEllipseC(g, bx, by, 1.2f, 1.3f, kDressDark);
    }
    // 深蓝玛丽珍鞋（加高：鞋口 y 281 → 鞋底 y 297）
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 9.8f, 290.0f), PointF(cx - 9.4f, 285.0f), PointF(cx - 5.6f, 281.4f),
            PointF(cx + 5.6f, 281.4f), PointF(cx + 9.4f, 285.0f), PointF(cx + 9.8f, 290.0f),
            PointF(cx + 7.2f, 297.4f), PointF(cx - 7.2f, 297.4f)
        }, 0.45f);
        FillVGrad(g, shoe, 281.0f, 298.0f, C(255, 80, 86, 124), kShoeDark);
        Stroke(g, shoe, kShoeLine, 1.4f);
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        // 鞋口白袜露出的亮面
        FillEllipseC(g, cx, 281.6f, 5.8f, 2.8f, C(255, 250, 248, 249));
        FillEllipseC(g, cx, 282.6f, 5.2f, 1.6f, C(120, 232, 220, 228));
        g.Restore(cs);
        // 鞋带（横跨鞋口）
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 9.0f, 282.0f), PointF(cx + 9.0f, 282.0f), PointF(cx + 8.6f, 285.6f), PointF(cx - 8.6f, 285.6f)
        }, 0.3f);
        FillSolid(g, strap, kShoe);
        Stroke(g, strap, kShoeLine, 1.0f);
        // 金色菱形扣
        GraphicsPath bk;
        bk.AddPolygon((const PointF[]){ PointF(cx, 282.2f), PointF(cx + 2.4f, 283.9f), PointF(cx, 285.6f), PointF(cx - 2.4f, 283.9f) }, 4);
        FillSolid(g, bk, kGold);
        Stroke(g, bk, kGoldDark, 0.8f);
        // 鞋头高光
        FillEllipseC(g, cx - 3.4f, 290.6f, 3.4f, 1.8f, C(90, 150, 172, 220));
        FillEllipseC(g, cx - 3.8f, 290.2f, 1.5f, 0.8f, C(120, 216, 226, 244));
    }
}

// ---------------------------------------------------------------- 5. 裙子（白色衬裙荷叶边 + 深蓝钟形裙 + 金色蝴蝶结/花纹）
inline void DrawSkirt(Graphics& g) {
    // ---- 白色衬裙荷叶边（连续白底 + 一圈菊花瓣状褶边）
    {
        const float ecx = 168.0f, ecy = 253.0f, erx = 67.0f, ery = 21.0f;
        // 连续白底（填补花瓣之间的缝，使整圈读作一条荷叶边）
        {
            GraphicsPath base;
            base.AddEllipse(ecx - 66.0f, ecy - 14.0f, 132.0f, 40.0f);
            FillSolid(g, base, kLaceFill);
            Stroke(g, base, kLaceLine, 1.1f);
        }
        for (int i = 0; i <= 17; ++i) {
            const float deg = 180.0f + (float)i * (180.0f / 17.0f);
            const float rad = deg * kPi / 180.0f;
            const float x = ecx + erx * std::cos(rad), y = ecy + ery * std::sin(rad);
            DrawCircle(g, x, y + 2.2f, 7.8f, C(255, 234, 229, 238), C(188, 176, 172, 192), 0.9f);
        }
        for (int i = 0; i <= 17; ++i) {
            const float deg = 180.0f + (float)i * (180.0f / 17.0f);
            const float rad = deg * kPi / 180.0f;
            const float x = ecx + erx * std::cos(rad), y = ecy + ery * std::sin(rad);
            DrawCircle(g, x, y, 7.8f, kLaceFill, kLaceLine, 1.05f);
            FillEllipseC(g, x, y + 3.0f, 5.0f, 2.4f, C(46, 204, 198, 212));
            StrokeStraight(g, x + 1.4f, y + 1.8f, x + 2.8f, y + 6.0f, C(70, 188, 182, 200), 1.0f);
            Stroke(g, Open({ PointF(x - 3.4f, y + 1.4f), PointF(x - 1.0f, y + 4.6f), PointF(x + 0.4f, y + 6.8f) }, 0.5f), C(70, 200, 194, 208), 1.0f);
        }
    }
    // ---- 深蓝钟形裙身
    GraphicsPath skirt;
    AddClosed(skirt, {
        PointF(147, 215), PointF(135, 222), PointF(121, 236), PointF(110, 251), PointF(103, 263),
        PointF(111, 269), PointF(132, 273.5f), PointF(152, 276), PointF(166, 276.5f), PointF(180, 276),
        PointF(200, 273.5f), PointF(221, 269), PointF(229, 263), PointF(222, 251), PointF(211, 236),
        PointF(197, 222), PointF(185, 215)
    }, 0.45f);
    FillVGrad(g, skirt, 215.0f, 277.0f, kDressTop, kDressDark);
    Stroke(g, Open({ PointF(134, 226), PointF(121, 244), PointF(114, 262) }, 0.5f), C(70, 104, 114, 150), 2.6f);
    Stroke(g, Open({ PointF(198, 226), PointF(211, 244), PointF(218, 262) }, 0.5f), C(70, 104, 114, 150), 2.6f);
    Stroke(g, Open({ PointF(156, 226), PointF(149, 246), PointF(146, 268) }, 0.5f), C(55, 26, 28, 52), 2.2f);
    Stroke(g, Open({ PointF(176, 226), PointF(183, 246), PointF(186, 268) }, 0.5f), C(55, 26, 28, 52), 2.2f);
    Stroke(g, Open({ PointF(144, 228), PointF(132, 246), PointF(126, 266) }, 0.5f), C(55, 26, 28, 44), 1.8f);
    Stroke(g, Open({ PointF(188, 228), PointF(200, 246), PointF(206, 266) }, 0.5f), C(55, 26, 28, 44), 1.8f);
    Stroke(g, skirt, kDressLine, 1.4f);
    // ---- 细金线花边与金色纹样
    Stroke(g, Open({ PointF(110, 266), PointF(142, 270), PointF(166, 270.5f), PointF(190, 270), PointF(222, 266) }, 0.5f), Hs(kGold, 175), 1.1f);
    Stroke(g, Open({ PointF(115, 259), PointF(146, 264), PointF(166, 264.5f), PointF(186, 264), PointF(217, 259) }, 0.5f), Hs(kGold, 110), 0.9f);
    Stroke(g, Open({ PointF(141, 259), PointF(145, 255.5f), PointF(149, 259) }, 0.4f), Hs(kGold, 190), 1.2f);
    Stroke(g, Open({ PointF(183, 260), PointF(188, 256.5f), PointF(193, 260) }, 0.4f), Hs(kGold, 190), 1.2f);
    Stroke(g, Open({ PointF(162, 262), PointF(166, 259), PointF(170, 262) }, 0.4f), Hs(kGold, 160), 1.1f);
    Star4(g, 136, 269.5f, 1.7f, Hs(kGoldLight, 225), 12.0f);
    Star4(g, 198, 268.5f, 1.8f, Hs(kGoldLight, 225), -10.0f);
    Star4(g, 152, 265.5f, 1.4f, Hs(kGoldLight, 200), 15.0f);
    Star4(g, 214, 258.0f, 1.5f, Hs(kGoldLight, 195), 0.0f);
    Star4(g, 122, 262.0f, 1.5f, Hs(kGoldLight, 195), 20.0f);
    FillEllipseC(g, 160, 269.0f, 0.9f, 0.9f, Hs(kGold, 200));
    FillEllipseC(g, 177, 269.2f, 0.9f, 0.9f, Hs(kGold, 200));
    FillEllipseC(g, 207, 263.5f, 0.8f, 0.8f, Hs(kGold, 170));
    FillEllipseC(g, 128, 265.0f, 0.8f, 0.8f, Hs(kGold, 170));
    // ---- 金色小蝴蝶结（左、右各一）
    auto goldBow = [&](float bx, float by, float rot, float sz) {
        GraphicsState st = g.Save();
        g.TranslateTransform(bx, by);
        g.RotateTransform(rot);
        g.ScaleTransform(sz, sz);
        GraphicsPath t1, t2;
        t1.AddPolygon((const PointF[]){ PointF(-1.6f, 1.5f), PointF(-4.4f, 12.5f), PointF(-1.2f, 11.2f), PointF(0.6f, 13.6f), PointF(1.4f, 1.8f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(1.4f, 1.8f), PointF(3.8f, 13.0f), PointF(1.0f, 11.8f), PointF(-0.2f, 13.2f), PointF(-1.2f, 1.6f) }, 5);
        FillSolid(g, t1, Hs(kGold, 215)); Stroke(g, t1, kGoldDark, 0.8f);
        FillSolid(g, t2, Hs(kGold, 215)); Stroke(g, t2, kGoldDark, 0.8f);
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.0f, 0.6f), PointF(-8.2f, -5.2f), PointF(-11.6f, -1.4f), PointF(-9.6f, 4.6f), PointF(-1.8f, 2.2f) }, 0.5f);
        AddClosed(l2, { PointF(1.0f, 0.6f), PointF(8.2f, -5.2f), PointF(11.6f, -1.4f), PointF(9.6f, 4.6f), PointF(1.8f, 2.2f) }, 0.5f);
        FillSolid(g, l1, kGold); Stroke(g, l1, kGoldDark, 0.9f);
        FillSolid(g, l2, kGold); Stroke(g, l2, kGoldDark, 0.9f);
        Stroke(g, Open({ PointF(-2.2f, 0.8f), PointF(-7.0f, -2.8f) }, 0.5f), kGoldDark, 0.8f);
        Stroke(g, Open({ PointF(2.2f, 0.8f), PointF(7.0f, -2.8f) }, 0.5f), kGoldDark, 0.8f);
        DrawCircle(g, 0.0f, 1.2f, 2.0f, kGold, kGoldDark, 0.8f);
        g.Restore(st);
    };
    goldBow(119.0f, 247.0f, -14.0f, 0.72f);
    goldBow(212.0f, 250.0f, 12.0f, 0.76f);
}

// ---------------------------------------------------------------- 6. 上身：白衬衫 + 背带 + 深蓝束腰（2×2 白扣）
inline void DrawBodice(Graphics& g) {
    // ---- 白衬衫（宽肩前片：x 136..196，上宽下收，背带压在其上）
    GraphicsPath bl;
    AddClosed(bl, {
        PointF(136, 183), PointF(166, 181), PointF(196, 183), PointF(196, 191), PointF(187, 206),
        PointF(145, 206), PointF(136, 191)
    }, 0.25f);
    FillVGrad(g, bl, 181.0f, 206.0f, C(255, 250, 246, 248), C(255, 230, 224, 230));
    Stroke(g, bl, kApronLine, 1.0f);
    // 胸前竖排小纽扣（3 颗）
    for (int i = 0; i < 3; ++i)
        FillEllipseC(g, 166.0f, 190.5f + (float)i * 5.0f, 1.5f, 1.5f, C(255, 74, 78, 106));
    // ---- 背带（过肩，压在衬衫两侧）
    {
        GraphicsPath s1, s2;
        s1.AddPolygon((const PointF[]){ PointF(140, 181), PointF(148, 181), PointF(148.4f, 207), PointF(140, 207) }, 4);
        s2.AddPolygon((const PointF[]){ PointF(184, 181), PointF(192, 181), PointF(192, 207), PointF(183.6f, 207) }, 4);
        FillVGrad(g, s1, 181.0f, 207.0f, kDressTop, kDressMid); Stroke(g, s1, kDressLine, 1.15f);
        FillVGrad(g, s2, 181.0f, 207.0f, kDressTop, kDressMid); Stroke(g, s2, kDressLine, 1.15f);
        Stroke(g, Open({ PointF(142.6f, 183), PointF(143.2f, 204) }, 0.3f), C(70, 90, 124, 150), 1.2f);
        Stroke(g, Open({ PointF(189.4f, 183), PointF(189.2f, 204) }, 0.3f), C(70, 90, 124, 150), 1.2f);
    }
    // ---- 深蓝束腰（x 139..193, y 204..217），左右各两颗白扣
    GraphicsPath bd;
    AddClosed(bd, {
        PointF(139, 204), PointF(193, 204), PointF(193.5f, 217), PointF(138.5f, 217)
    }, 0.18f);
    FillVGrad(g, bd, 203.0f, 218.0f, kDressTop, kDressMid);
    Stroke(g, bd, kDressLine, 1.35f);
    Stroke(g, Open({ PointF(142, 206.4f), PointF(166, 206.4f), PointF(190, 206.4f) }, 0.5f), Hs(kGold, 130), 0.9f);
    Stroke(g, Open({ PointF(141, 215.2f), PointF(166, 215.2f), PointF(191, 215.2f) }, 0.5f), C(120, 20, 22, 42), 1.1f);
    FillEllipseC(g, 156.5f, 209.6f, 1.6f, 1.6f, C(255, 242, 238, 244));
    FillEllipseC(g, 175.5f, 209.6f, 1.6f, 1.6f, C(255, 242, 238, 244));
    FillEllipseC(g, 156.5f, 213.6f, 1.6f, 1.6f, C(255, 242, 238, 244));
    FillEllipseC(g, 175.5f, 213.6f, 1.6f, 1.6f, C(255, 242, 238, 244));
    // 白衬衫肩头小荷叶（背带外侧）
    DrawCircle(g, 139.8f, 183.4f, 4.6f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 135.6f, 188.2f, 4.2f, kLaceFill, kLaceLine, 0.9f);
    DrawCircle(g, 192.2f, 183.4f, 4.6f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 196.4f, 188.2f, 4.2f, kLaceFill, kLaceLine, 0.9f);
    FillEllipseC(g, 139.0f, 184.6f, 4.4f, 4.8f, kLaceFill);
    FillEllipseC(g, 193.0f, 184.6f, 4.4f, 4.8f, kLaceFill);
}

// ---------------------------------------------------------------- 7. 围裙（大圆角白围裙 + 一圈荷叶边 + 右下小鲸鱼刺绣）
inline void DrawApron(Graphics& g) {
    {
        const PointF edge[18] = {
            PointF(137, 218), PointF(132, 224), PointF(129, 232), PointF(127.6f, 240), PointF(129, 247),
            PointF(134, 253), PointF(141, 257), PointF(150, 259.6f), PointF(160, 260.8f), PointF(170, 260.8f),
            PointF(180, 260), PointF(190, 257.6f), PointF(198, 253.4f), PointF(203.4f, 247), PointF(205.4f, 240),
            PointF(204.4f, 232), PointF(201, 224), PointF(196, 218)
        };
        for (int i = 0; i < 17; ++i) {
            const float dx = edge[i + 1].X - edge[i].X, dy = edge[i + 1].Y - edge[i].Y;
            const float seg = std::sqrt(dx * dx + dy * dy);
            const int n = (int)(seg / 4.6f) + 1;
            for (int k = 0; k < n; ++k) {
                const float u = ((float)k + 0.2f) / (float)n;
                DrawCircle(g, edge[i].X + dx * u, edge[i].Y + dy * u, 3.9f, kLaceFill, kLaceLine, 0.9f);
            }
        }
    }
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(137, 216), PointF(196, 216), PointF(201, 226), PointF(203.4f, 238), PointF(201.4f, 248),
        PointF(194, 254.4f), PointF(181, 258.6f), PointF(168, 259.4f), PointF(154, 258.6f), PointF(141, 255),
        PointF(132, 249), PointF(127, 240), PointF(129, 228)
    }, 0.42f);
    FillVGrad(g, ap, 216.0f, 260.0f, kApronTop, kApronBot);
    Stroke(g, ap, kApronLine, 1.15f);
    Stroke(g, Open({ PointF(138, 218), PointF(166, 219.6f), PointF(195, 218) }, 0.5f), C(130, 186, 180, 194), 1.1f);
    // 褶皱软阴影
    Stroke(g, Open({ PointF(144, 222), PointF(139.6f, 238), PointF(141, 252) }, 0.5f), C(60, 190, 184, 198), 2.0f);
    Stroke(g, Open({ PointF(188, 222), PointF(192, 238), PointF(190.6f, 252) }, 0.5f), C(60, 190, 184, 198), 2.0f);
    Stroke(g, Open({ PointF(166, 221), PointF(166, 229) }, 0.5f), C(50, 194, 188, 202), 1.4f);
    Stroke(g, Open({ PointF(153, 224), PointF(151, 234) }, 0.5f), C(40, 196, 190, 204), 1.4f);
    Stroke(g, Open({ PointF(180, 224), PointF(182, 234) }, 0.5f), C(40, 196, 190, 204), 1.4f);

    // ---- 小鲸鱼刺绣（右下，约 22 宽）
    {
        const float cx = 183.0f, cy = 240.0f;
        Stroke(g, Open({ PointF(cx - 3.0f, cy - 9.4f), PointF(cx - 4.0f, cy - 12.2f) }, 0.5f), Hs(kWhaleInk, 210), 1.0f);
        Stroke(g, Open({ PointF(cx - 1.6f, cy - 9.6f), PointF(cx - 1.6f, cy - 13.0f) }, 0.5f), Hs(kWhaleInk, 210), 1.0f);
        Stroke(g, Open({ PointF(cx - 0.2f, cy - 9.4f), PointF(cx + 0.8f, cy - 12.2f) }, 0.5f), Hs(kWhaleInk, 210), 1.0f);
        GraphicsPath body;
        AddClosed(body, {
            PointF(cx - 10.6f, cy + 0.6f), PointF(cx - 8.6f, cy - 4.2f), PointF(cx - 3.0f, cy - 6.0f),
            PointF(cx + 3.4f, cy - 5.2f), PointF(cx + 8.0f, cy - 2.2f), PointF(cx + 10.2f, cy - 5.4f),
            PointF(cx + 13.4f, cy - 8.2f), PointF(cx + 13.8f, cy - 4.2f), PointF(cx + 11.2f, cy + 0.6f),
            PointF(cx + 6.8f, cy + 4.4f), PointF(cx - 1.4f, cy + 5.6f), PointF(cx - 7.6f, cy + 4.2f)
        }, 0.5f);
        FillVGrad(g, body, cy - 8.0f, cy + 6.0f, C(255, 112, 144, 190), kWhaleInkD);
        Stroke(g, body, C(220, 44, 66, 112), 1.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&body);
        FillEllipseC(g, cx - 2.6f, cy + 5.0f, 8.2f, 3.4f, C(235, 244, 246, 250));
        g.Restore(cs);
        FillEllipseC(g, cx - 6.4f, cy - 0.6f, 1.0f, 1.0f, C(255, 36, 48, 84));
        FillEllipseC(g, cx - 8.0f, cy + 1.6f, 1.4f, 0.8f, C(110, 244, 176, 170));
    }
}

// ---------------------------------------------------------------- 8. 手臂（深蓝短泡袖 + 白袖口荷叶边 + 握拳于腰前）
inline void DrawArms(Graphics& g, const Pose& p, float arm) {
    (void)p;
    GraphicsState st = g.Save();
    g.TranslateTransform(166.0f, 190.0f);
    g.RotateTransform(arm * 3.4f);
    g.TranslateTransform(-166.0f, -190.0f + arm * 2.2f);

    // ---- 左袖（深蓝大泡袖，从肩头下方鼓起包到手腕）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(147, 193), PointF(136, 185), PointF(122, 187), PointF(113, 196), PointF(113, 207),
            PointF(121, 215), PointF(133, 218), PointF(144, 212), PointF(149, 201)
        }, 0.5f);
        FillVGrad(g, sl, 185.0f, 218.0f, C(255, 76, 84, 118), kDressDark);
        Stroke(g, Open({ PointF(138, 190), PointF(126, 197), PointF(121, 207) }, 0.5f), C(78, 104, 136, 170), 2.6f);
        Stroke(g, Open({ PointF(143, 193), PointF(134, 199), PointF(130, 209) }, 0.5f), C(60, 26, 28, 54), 2.0f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 右袖（深蓝大泡袖）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(185, 193), PointF(196, 185), PointF(210, 187), PointF(219, 196), PointF(219, 207),
            PointF(211, 215), PointF(199, 218), PointF(188, 212), PointF(183, 201)
        }, 0.5f);
        FillVGrad(g, sl, 185.0f, 218.0f, C(255, 76, 84, 118), kDressDark);
        Stroke(g, Open({ PointF(194, 190), PointF(206, 197), PointF(211, 207) }, 0.5f), C(78, 104, 136, 170), 2.6f);
        Stroke(g, Open({ PointF(189, 193), PointF(198, 199), PointF(202, 209) }, 0.5f), C(60, 26, 28, 54), 2.0f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 白袖口荷叶边（窄荷叶，只在手腕下缘露出）
    FillEllipseC(g, 136.5f, 209.2f, 8.8f, 6.4f, kLaceFill);
    DrawCircle(g, 127.6f, 209.6f, 3.9f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 132.6f, 213.4f, 4.1f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 139.4f, 214.2f, 4.1f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 145.4f, 211.6f, 3.9f, kLaceFill, kLaceLine, 0.95f);
    FillEllipseC(g, 136.4f, 208.6f, 7.6f, 5.6f, kLaceFill);
    FillEllipseC(g, 197.1f, 209.2f, 8.8f, 6.4f, kLaceFill);
    DrawCircle(g, 206.0f, 209.6f, 3.9f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 201.0f, 213.4f, 4.1f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 194.2f, 214.2f, 4.1f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 188.2f, 211.6f, 3.9f, kLaceFill, kLaceLine, 0.95f);
    FillEllipseC(g, 197.2f, 208.6f, 7.6f, 5.6f, kLaceFill);

    // ---- 左手（握拳小圆手，r≈9.6，位于腰侧 y≈207）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(136.2f, 206.8f);
        g.RotateTransform(-7.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.4f, -1.8f), PointF(-7.2f, -7.2f), PointF(-1.6f, -9.4f), PointF(4.6f, -8.6f),
            PointF(8.8f, -4.0f), PointF(9.6f, 2.2f), PointF(6.8f, 7.4f), PointF(1.2f, 9.6f), PointF(-4.8f, 8.4f),
            PointF(-9.0f, 4.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 254, 237, 227), C(255, 246, 212, 196));
        Stroke(g, hd, C(200, 198, 140, 124), 1.35f);
        Stroke(g, Open({ PointF(-3.4f, -5.2f), PointF(-4.2f, -0.4f), PointF(-3.0f, 4.4f) }, 0.5f), C(180, 200, 146, 130), 1.05f);
        Stroke(g, Open({ PointF(1.2f, -4.6f), PointF(0.4f, 0.4f), PointF(1.4f, 5.0f) }, 0.5f), C(180, 200, 146, 130), 1.05f);
        FillEllipseC(g, -3.6f, -5.2f, 3.4f, 2.0f, C(110, 255, 250, 240));
        g.Restore(hs);
    }
    // ---- 右手（握拳小圆手）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(197.4f, 206.8f);
        g.RotateTransform(7.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.0f, -4.2f), PointF(-4.6f, -8.6f), PointF(1.6f, -9.4f), PointF(7.2f, -7.2f),
            PointF(9.4f, -1.8f), PointF(9.0f, 4.2f), PointF(4.8f, 8.4f), PointF(-1.2f, 9.6f), PointF(-6.8f, 7.4f),
            PointF(-9.6f, 2.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 254, 237, 227), C(255, 246, 212, 196));
        Stroke(g, hd, C(200, 198, 140, 124), 1.35f);
        Stroke(g, Open({ PointF(3.4f, -5.2f), PointF(4.2f, -0.4f), PointF(3.0f, 4.4f) }, 0.5f), C(180, 200, 146, 130), 1.05f);
        Stroke(g, Open({ PointF(-1.2f, -4.6f), PointF(-0.4f, 0.4f), PointF(-1.4f, 5.0f) }, 0.5f), C(180, 200, 146, 130), 1.05f);
        FillEllipseC(g, 3.6f, -5.2f, 3.4f, 2.0f, C(110, 255, 250, 240));
        g.Restore(hs);
    }
    g.Restore(st);
}

// ---------------------------------------------------------------- 9. 领口：白色荷叶翻领 + 深蓝蝴蝶结 + 青色菱形宝石
inline void DrawCollar(Graphics& g) {
    // 白色立领荷叶边（左右各一串竖向圆瓣，夹着蝴蝶结）
    DrawCircle(g, 155.0f, 176.0f, 4.4f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 177.0f, 176.0f, 4.4f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 145.4f, 179.8f, 5.4f, kLaceFill, kLaceLine, 1.05f);
    DrawCircle(g, 141.8f, 185.2f, 5.0f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 143.2f, 190.8f, 4.5f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 186.6f, 179.8f, 5.4f, kLaceFill, kLaceLine, 1.05f);
    DrawCircle(g, 190.2f, 185.2f, 5.0f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 188.8f, 190.8f, 4.5f, kLaceFill, kLaceLine, 1.0f);
    // 把圆瓣内部接缝抹平，读作一整块荷叶布（只留外缘波浪）
    FillEllipseC(g, 146.4f, 185.0f, 4.4f, 10.2f, kLaceFill);
    FillEllipseC(g, 185.6f, 185.0f, 4.4f, 10.2f, kLaceFill);
    Stroke(g, Open({ PointF(146.6f, 180.0f), PointF(143.6f, 186.0f), PointF(145.6f, 191.6f) }, 0.5f), C(110, 190, 184, 200), 1.1f);
    Stroke(g, Open({ PointF(185.4f, 180.0f), PointF(188.4f, 186.0f), PointF(186.4f, 191.6f) }, 0.5f), C(110, 190, 184, 200), 1.1f);

    {
        GraphicsPath tl, tr, t1, t2;
        AddClosed(tl, { PointF(163, 183), PointF(154, 176), PointF(147, 179.5f), PointF(148.5f, 187.5f), PointF(156.5f, 189.5f), PointF(163, 186) }, 0.5f);
        AddClosed(tr, { PointF(169, 183), PointF(178, 176), PointF(185, 179.5f), PointF(183.5f, 187.5f), PointF(175.5f, 189.5f), PointF(169, 186) }, 0.5f);
        t1.AddPolygon((const PointF[]){ PointF(160.5f, 186.6f), PointF(155.0f, 198.5f), PointF(160.4f, 196.4f), PointF(162.0f, 199.0f), PointF(165.2f, 188.2f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(171.5f, 186.6f), PointF(177.0f, 198.5f), PointF(171.6f, 196.4f), PointF(170.0f, 199.0f), PointF(166.8f, 188.2f) }, 5);
        FillVGrad(g, t1, 186.0f, 199.0f, kDressTop, kDressDark); Stroke(g, t1, kDressLine, 1.1f);
        FillVGrad(g, t2, 186.0f, 199.0f, kDressTop, kDressDark); Stroke(g, t2, kDressLine, 1.1f);
        FillVGrad(g, tl, 175.0f, 190.0f, C(255, 74, 80, 114), kDressDark); Stroke(g, tl, kDressLine, 1.3f);
        FillVGrad(g, tr, 175.0f, 190.0f, C(255, 74, 80, 114), kDressDark); Stroke(g, tr, kDressLine, 1.3f);
        Stroke(g, Open({ PointF(160.6f, 183.6f), PointF(152.0f, 179.0f) }, 0.5f), C(90, 110, 142, 180), 1.1f);
        Stroke(g, Open({ PointF(171.4f, 183.6f), PointF(180.0f, 179.0f) }, 0.5f), C(90, 110, 142, 180), 1.1f);
        GraphicsPath gem;
        gem.AddPolygon((const PointF[]){ PointF(166, 179.4f), PointF(169.6f, 183.2f), PointF(166, 187.2f), PointF(162.4f, 183.2f) }, 4);
        FillVGrad(g, gem, 179.0f, 187.5f, C(255, 110, 176, 188), C(255, 54, 116, 134));
        Stroke(g, gem, C(220, 30, 70, 86), 1.0f);
        FillEllipseC(g, 165.0f, 181.8f, 1.2f, 1.5f, C(190, 226, 248, 250));
    }
}

// ---------------------------------------------------------------- 10. 眼睛（大椭圆虹膜：上深钢蓝 → 下浅雾蓝）
inline void DrawEye(Graphics& g, float cx, float cy, float dir, const Pose& p) {
    const float rx = 15.6f, ry = 17.0f;
    const bool closed = (p.sleep > 0.5f) || (p.blink > 0.5f);
    if (p.sleep > 0.5f || p.happy > 0.5f || closed) {
        FillEllipseC(g, cx, cy + 0.4f, rx + 1.0f, ry + 0.4f, C(255, 252, 230, 216));
        if (p.sleep > 0.5f) {
            Stroke(g, Open({ PointF(cx - dir * 11.4f, cy + 0.2f), PointF(cx - dir * 4.4f, cy + 4.8f), PointF(cx + dir * 4.6f, cy + 4.8f), PointF(cx + dir * 11.8f, cy + 0.8f) }, 0.55f), kLash, 2.8f);
            Stroke(g, Open({ PointF(cx + dir * 8.4f, cy + 3.6f), PointF(cx + dir * 10.4f, cy + 6.6f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx + dir * 3.2f, cy + 4.6f), PointF(cx + dir * 4.2f, cy + 7.6f) }, 0.5f), kLash, 1.4f);
            Stroke(g, Open({ PointF(cx - dir * 10.0f, cy - 4.0f), PointF(cx, cy - 6.0f), PointF(cx + dir * 10.0f, cy - 4.0f) }, 0.5f), C(150, 214, 166, 152), 1.3f);
        } else if (p.happy > 0.5f) {
            Stroke(g, Open({ PointF(cx - dir * 12.0f, cy + 5.0f), PointF(cx - dir * 5.4f, cy - 4.4f), PointF(cx + dir * 5.4f, cy - 4.4f), PointF(cx + dir * 12.4f, cy + 5.4f) }, 0.55f), kLash, 3.1f);
            Stroke(g, Open({ PointF(cx - dir * 12.4f, cy + 5.4f), PointF(cx - dir * 14.4f, cy + 7.6f) }, 0.5f), kLash, 1.8f);
            Stroke(g, Open({ PointF(cx + dir * 12.6f, cy + 5.6f), PointF(cx + dir * 14.8f, cy + 7.4f) }, 0.5f), kLash, 1.8f);
            Stroke(g, Open({ PointF(cx - dir * 9.0f, cy - 1.0f), PointF(cx, cy - 7.8f), PointF(cx + dir * 9.0f, cy - 1.0f) }, 0.5f), C(140, 214, 166, 152), 1.2f);
        } else {
            Stroke(g, Open({ PointF(cx - dir * 12.8f, cy + 1.0f), PointF(cx - dir * 4.6f, cy + 5.4f), PointF(cx + dir * 4.8f, cy + 5.4f), PointF(cx + dir * 12.8f, cy + 1.4f) }, 0.55f), kLash, 2.9f);
            Stroke(g, Open({ PointF(cx + dir * 12.8f, cy + 1.4f), PointF(cx + dir * 15.2f, cy - 1.0f) }, 0.5f), kLash, 2.0f);
            Stroke(g, Open({ PointF(cx + dir * 8.8f, cy + 4.4f), PointF(cx + dir * 10.8f, cy + 7.2f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx - dir * 11.0f, cy - 2.6f), PointF(cx, cy - 4.8f), PointF(cx + dir * 11.0f, cy - 2.6f) }, 0.5f), C(150, 214, 166, 152), 1.2f);
        }
        return;
    }

    // ---------------- 睁眼
    {
        GraphicsPath white;
        white.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        FillVGrad(g, white, cy - ry, cy + ry, C(255, 250, 248, 252), C(255, 232, 234, 244));
        GraphicsState cs = g.Save();
        g.SetClip(&white);
        FillEllipseC(g, cx, cy - ry + 1.2f, rx + 2.0f, 5.6f, C(90, 92, 96, 132));
        g.Restore(cs);
        Stroke(g, white, C(170, 120, 112, 140), 1.0f);
    }
    {
        GraphicsPath clip;
        clip.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&clip);
        const float gx = cx + Sat(p.lookX, -1.0f, 1.0f) * 2.8f;
        const float gy = cy + 0.6f + Sat(p.lookY, -1.0f, 1.0f) * 2.0f;
        const float irx = rx * 1.02f, iry = ry * 1.02f;
        GraphicsPath iris;
        iris.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillVGrad(g, iris, gy - iry, gy + iry, C(255, 52, 66, 108), C(255, 174, 196, 226));
        FillEllipseC(g, gx, gy + iry * 0.58f, irx * 0.80f, iry * 0.40f, C(150, 196, 214, 238));
        GraphicsState s2 = g.Save();
        GraphicsPath top, darkHalf;
        top.AddEllipse(gx - irx, gy - iry - 1.0f, irx * 2.0f, iry * 1.10f);
        g.SetClip(&top);
        darkHalf.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillSolid(g, darkHalf, C(95, 44, 58, 98));
        g.Restore(s2);
        FillEllipseC(g, gx, gy - 0.6f, 4.9f, 6.0f, C(255, 34, 40, 68));
        GraphicsPath ring;
        ring.AddEllipse(gx - 7.4f, gy - 8.2f, 14.8f, 16.4f);
        Stroke(g, ring, C(80, 54, 68, 110), 1.2f);
        Stroke(g, iris, kIrisRim, 1.9f);
        FillEllipseC(g, gx - 5.8f, gy - 6.8f, 4.4f, 4.8f, C(250, 255, 255, 255));
        FillEllipseC(g, gx + 5.6f, gy + 7.4f, 2.2f, 2.2f, C(230, 255, 255, 255));
        g.Restore(cs);
    }
    {
        GraphicsPath lash;
        AddClosed(lash, {
            PointF(cx - dir * (rx - 0.2f), cy + 0.4f),
            PointF(cx - dir * (rx - 0.8f), cy - ry * 0.58f),
            PointF(cx - dir * 6.0f, cy - ry - 2.4f),
            PointF(cx + dir * 3.2f, cy - ry - 2.9f),
            PointF(cx + dir * (rx - 2.2f), cy - ry * 0.64f),
            PointF(cx + dir * (rx + 3.8f), cy - ry * 0.20f),
            PointF(cx + dir * (rx + 0.2f), cy + 1.5f),
            PointF(cx + dir * (rx - 3.0f), cy - ry * 0.34f),
            PointF(cx + dir * 2.2f, cy - ry + 2.9f),
            PointF(cx - dir * 6.0f, cy - ry + 3.1f),
            PointF(cx - dir * (rx - 2.8f), cy - ry * 0.32f),
            PointF(cx - dir * (rx - 2.4f), cy + 0.8f)
        }, 0.45f);
        FillSolid(g, lash, kLash);
        GraphicsPath fl;
        AddClosed(fl, {
            PointF(cx + dir * (rx + 0.6f), cy - ry * 0.28f), PointF(cx + dir * (rx + 5.2f), cy - ry * 0.66f),
            PointF(cx + dir * (rx + 2.2f), cy - ry * 0.02f)
        }, 0.4f);
        FillSolid(g, fl, kLash);
        Stroke(g, Open({ PointF(cx - dir * 9.0f, cy + ry * 0.80f), PointF(cx, cy + ry - 0.5f), PointF(cx + dir * 9.2f, cy + ry * 0.76f) }, 0.5f), C(140, 72, 64, 88), 1.1f);
        Stroke(g, Open({ PointF(cx - dir * 10.0f, cy - ry - 3.0f), PointF(cx, cy - ry - 4.8f), PointF(cx + dir * 10.4f, cy - ry - 2.8f) }, 0.5f), C(170, 200, 160, 150), 1.2f);
    }
}

// ---------------------------------------------------------------- 11. 头部
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    // ---- 0. 发箍外圈荷叶花瓣（在头发后面，只露出花边）
    for (int i = 0; i <= 10; ++i) {
        const float deg = 197.0f + (float)i * (146.0f / 10.0f);
        const float rad = deg * kPi / 180.0f;
        const float x = 166.0f + 80.0f * std::cos(rad), y = 101.0f + 56.0f * std::sin(rad);
        DrawCircle(g, x, y, 10.2f, kLaceFill, kLaceLine, 1.1f);
    }
    for (int i = 0; i <= 10; ++i) {
        const float deg = 204.0f + (float)i * (132.0f / 10.0f);
        const float rad = deg * kPi / 180.0f;
        const float x = 166.0f + 75.0f * std::cos(rad), y = 102.0f + 51.0f * std::sin(rad);
        FillEllipseC(g, x, y + 1.5f, 7.2f, 5.0f, C(30, 196, 188, 204));
    }

    // ---- 1. 脸（宽圆小脸：x 118..214，下巴 y 177）
    GraphicsPath face;
    AddClosed(face, {
        PointF(166, 106), PointF(188, 109), PointF(204, 121), PointF(213, 138), PointF(214, 154),
        PointF(206, 167), PointF(191, 174), PointF(176, 177), PointF(166, 177.5f), PointF(156, 177),
        PointF(141, 174), PointF(126, 167), PointF(118, 154), PointF(119, 138), PointF(128, 121), PointF(144, 109)
    }, 0.45f);
    FillVGrad(g, face, 106.0f, 178.0f, kSkinTop, kSkinBot);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        FillEllipseC(g, 120.5f, 151.0f, 9.0f, 23.0f, C(40, 236, 190, 174));
        FillEllipseC(g, 211.5f, 151.0f, 9.0f, 23.0f, C(40, 236, 190, 174));
        FillEllipseC(g, 166.0f, 110.0f, 46.0f, 12.0f, C(38, 214, 178, 172));
        g.Restore(cs);
    }
    Stroke(g, face, kSkinLine, 1.3f);

    // ---- 2. 腮红（柔和大椭圆，无斜线）
    FillEllipseC(g, 123.5f, 163.0f, 13.0f, 7.2f, kBlush);
    FillEllipseC(g, 123.5f, 163.0f, 8.8f, 4.8f, C(70, 250, 166, 158));
    FillEllipseC(g, 208.5f, 163.0f, 13.0f, 7.2f, kBlush);
    FillEllipseC(g, 208.5f, 163.0f, 8.8f, 4.8f, C(70, 250, 166, 158));
    FillEllipseC(g, 119.0f, 160.4f, 2.7f, 1.5f, C(70, 255, 240, 232));
    FillEllipseC(g, 213.0f, 160.4f, 2.7f, 1.5f, C(70, 255, 240, 232));

    // ---- 3. 眼睛
    DrawEye(g, 140.5f, 143.5f, -1.0f, p);
    DrawEye(g, 191.5f, 143.5f, 1.0f, p);

    // ---- 4. 嘴（张开的圆润 D 形，能看到小舌头）
    {
        const float open = Sat(p.mouth, 0.0f, 1.0f);
        if (p.sleep > 0.5f) {
            DrawEllipse(g, 166.0f, 166.4f, 3.0f, 3.4f, 0.0f, C(255, 200, 100, 96), C(255, 124, 60, 66), 1.2f);
            FillEllipseC(g, 166.0f, 168.0f, 1.9f, 1.3f, C(255, 240, 152, 142));
        } else {
            const float mx = 166.0f, my = 165.0f;
            const float mw = 10.0f + open * 2.0f;
            const float mh = 7.0f + open * 3.0f;
            GraphicsPath mo;
            AddClosed(mo, {
                PointF(mx - mw, my - 1.6f), PointF(mx - mw * 0.55f, my - 1.0f), PointF(mx, my - 0.6f),
                PointF(mx + mw * 0.55f, my - 1.0f), PointF(mx + mw, my - 1.6f),
                PointF(mx + mw * 0.86f, my + mh * 0.42f), PointF(mx + mw * 0.46f, my + mh * 0.86f),
                PointF(mx, my + mh), PointF(mx - mw * 0.46f, my + mh * 0.86f), PointF(mx - mw * 0.86f, my + mh * 0.42f)
            }, 0.5f);
            FillVGrad(g, mo, my - 2.0f, my + mh, C(255, 150, 92, 98), C(255, 206, 124, 122));
            GraphicsState cs = g.Save();
            g.SetClip(&mo);
            FillEllipseC(g, mx, my + mh * 0.68f, mw * 0.66f, mh * 0.48f, C(255, 240, 166, 160));
            g.Restore(cs);
            Stroke(g, mo, C(200, 120, 62, 66), 1.15f);
            Stroke(g, Open({ PointF(mx - mw, my - 1.6f), PointF(mx, my - 0.6f), PointF(mx + mw, my - 1.6f) }, 0.5f), C(200, 110, 58, 62), 1.3f);
        }
    }
    FillEllipseC(g, 166.0f, 157.4f, 0.95f, 0.7f, C(110, 214, 148, 134));

    // ---- 5. 两侧贴颊卷发（厚发束，下端向外翻卷）
    auto sideLock = [&](bool right) {
        const float s = right ? 1.0f : -1.0f;
        auto Q = [&](float x, float y) { return PointF(166.0f + s * x, y); };
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 104.0f);
        g.RotateTransform(hairSway * (right ? 2.6f : 2.0f));
        g.TranslateTransform(-166.0f, -104.0f);
        GraphicsPath lk;
        AddClosed(lk, {
            Q(52, 96), Q(70, 103), Q(80, 117), Q(86, 135), Q(92, 153), Q(98, 170), Q(104, 184),
            Q(106, 196), Q(97, 204), Q(85, 200), Q(76, 191), Q(70, 178), Q(64, 164), Q(58, 152),
            Q(48, 142), Q(42, 131), Q(42, 117), Q(46, 105)
        }, 0.48f);
        FillVGrad(g, lk, 96.0f, 206.0f, kHairTop, C(255, 104, 132, 174));
        GraphicsState cs = g.Save();
        g.SetClip(&lk);
        OverlayBand(g, 148.0f, 208.0f, C(0, 104, 132, 174), C(185, 134, 176, 210));
        FillEllipseC(g, 166.0f + s * 99.0f, 196.0f, 8.5f, 10.0f, C(110, 150, 196, 226));
        g.Restore(cs);
        Stroke(g, lk, C(180, 44, 54, 94), 1.3f);
        Stroke(g, Open({ Q(56, 106), Q(66, 130), Q(74, 152), Q(80, 174) }, 0.5f), Hs(kHairShine, 115), 2.6f);
        Stroke(g, Open({ Q(82, 180), Q(91, 192), Q(100, 198) }, 0.5f), Hs(kHairShine, 90), 2.0f);
        Stroke(g, Open({ Q(66, 112), Q(76, 136), Q(84, 160), Q(90, 184), Q(97, 196) }, 0.5f), Hs(kHairLine, 150), 1.15f);
        Stroke(g, Open({ Q(52, 118), Q(56, 138), Q(64, 156), Q(74, 180), Q(87, 194) }, 0.5f), Hs(kHairLine, 130), 1.05f);
        g.Restore(st);
    };
    sideLock(false);
    sideLock(true);

    // ---- 6. 刘海（偏分的大束弧形刘海 + 中央尖发束）
    {
        GraphicsPath bg;
        AddClosed(bg, {
            PointF(92, 128), PointF(88, 110), PointF(92, 88), PointF(106, 69), PointF(126, 55),
            PointF(152, 48), PointF(178, 48), PointF(204, 54), PointF(228, 67), PointF(243, 87),
            PointF(247, 110), PointF(243, 128),
            PointF(236, 112), PointF(227, 130), PointF(216, 113), PointF(205, 132), PointF(194, 113),
            PointF(184, 123), PointF(172, 147), PointF(161, 116), PointF(150, 133), PointF(139, 111),
            PointF(125, 142), PointF(111, 118)
        }, 0.45f);
        FillVGrad(g, bg, 48.0f, 148.0f, C(255, 80, 96, 142), C(255, 92, 112, 160));
        GraphicsState cs = g.Save();
        g.SetClip(&bg);
        FillEllipseC(g, 210.0f, 66.0f, 38.0f, 14.0f, C(56, 124, 146, 194));
        FillEllipseC(g, 150.0f, 59.0f, 28.0f, 10.0f, C(40, 112, 134, 182));
        FillEllipseC(g, 236.0f, 96.0f, 12.0f, 24.0f, C(40, 50, 62, 106));
        g.Restore(cs);
        FillEllipseC(g, 180.0f, 112.0f, 2.8f, 10.0f, C(40, 44, 56, 78));
        FillEllipseC(g, 144.0f, 108.0f, 2.8f, 10.0f, C(40, 44, 56, 78));
        FillEllipseC(g, 210.0f, 106.0f, 2.4f, 8.0f, C(36, 44, 56, 74));
        FillEllipseC(g, 120.0f, 104.0f, 2.4f, 8.0f, C(36, 44, 56, 70));
        Stroke(g, bg, C(176, 44, 54, 94), 1.3f);
        Stroke(g, Open({ PointF(124, 62), PointF(111, 88), PointF(107, 110) }, 0.5f), Hs(kHairLine, 140), 1.15f);
        Stroke(g, Open({ PointF(144, 54), PointF(127, 86), PointF(121, 120) }, 0.5f), Hs(kHairLine, 140), 1.15f);
        Stroke(g, Open({ PointF(162, 57), PointF(159, 88), PointF(165, 126) }, 0.5f), Hs(kHairLine, 130), 1.15f);
        Stroke(g, Open({ PointF(182, 57), PointF(181, 88), PointF(171, 128) }, 0.5f), Hs(kHairLine, 130), 1.15f);
        Stroke(g, Open({ PointF(202, 61), PointF(196, 90), PointF(188, 112) }, 0.5f), Hs(kHairLine, 140), 1.15f);
        Stroke(g, Open({ PointF(221, 73), PointF(217, 94), PointF(207, 116) }, 0.5f), Hs(kHairLine, 140), 1.15f);
        Stroke(g, Open({ PointF(130, 62), PointF(115, 86), PointF(109, 106) }, 0.5f), Hs(kHairShine, 95), 2.2f);
        Stroke(g, Open({ PointF(172, 57), PointF(165, 84), PointF(167, 108) }, 0.5f), Hs(kHairShine, 110), 2.6f);
        Stroke(g, Open({ PointF(198, 61), PointF(208, 82), PointF(217, 98) }, 0.5f), Hs(kHairShine, 80), 2.2f);
    }

    // ---- 7. 眉毛（细弧，露在刘海下方）
    Stroke(g, Open({ PointF(129.0f, 125.5f), PointF(140.0f, 120.8f), PointF(151.4f, 124.2f) }, 0.5f), C(205, 62, 68, 104), 2.3f);
    Stroke(g, Open({ PointF(180.6f, 124.2f), PointF(192.0f, 120.8f), PointF(203.0f, 125.5f) }, 0.5f), C(205, 62, 68, 104), 2.3f);

    // ---- 8. 发箍前带（白色光带压在头发上）
    {
        const int N = 20;
        PointF pts[21];
        for (int i = 0; i <= N; ++i) {
            const float deg = 203.0f + (float)i * (134.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            pts[i] = PointF(166.0f + 72.0f * std::cos(rad), 100.0f + 49.0f * std::sin(rad));
        }
        GraphicsPath band;
        band.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, band, C(255, 205, 200, 212), 11.2f);
        Stroke(g, band, C(255, 252, 249, 250), 9.0f);
        for (int i = 0; i <= N; ++i) {
            const float deg = 203.0f + (float)i * (134.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            pts[i] = PointF(166.0f + 67.2f * std::cos(rad), 99.0f + 44.4f * std::sin(rad));
        }
        GraphicsPath inner;
        inner.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, inner, C(150, 198, 194, 212), 1.1f);
        for (int i = 2; i < N; i += 3) {
            const float deg = 203.0f + (float)i * (134.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            const float x = 166.0f + 72.0f * std::cos(rad), y = 100.0f + 49.0f * std::sin(rad);
            const float nx = std::cos(rad), ny = std::sin(rad);
            StrokeStraight(g, x - nx * 4.0f, y - ny * 4.0f, x + nx * 4.0f, y + ny * 4.0f, C(70, 196, 192, 210), 1.0f);
        }
    }

    // ---- 9. 右侧浅蓝蝴蝶结（戴在发箍右端）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(243.0f, 102.0f);
        g.RotateTransform(-8.0f + hairSway * 2.4f);
        GraphicsPath t1, t2;
        AddClosed(t1, { PointF(-1.2f, 4.0f), PointF(-5.0f, 19.0f), PointF(-0.6f, 17.0f), PointF(1.4f, 20.0f), PointF(3.2f, 4.6f) }, 0.4f);
        AddClosed(t2, { PointF(2.0f, 4.4f), PointF(8.0f, 17.6f), PointF(4.0f, 16.6f), PointF(3.2f, 19.4f), PointF(-0.6f, 4.8f) }, 0.4f);
        FillVGrad(g, t1, 4.0f, 20.0f, C(255, 128, 168, 212), C(255, 86, 130, 178));
        FillVGrad(g, t2, 4.0f, 20.0f, C(255, 120, 162, 208), C(255, 82, 126, 174));
        Stroke(g, t1, kBowLine, 1.1f);
        Stroke(g, t2, kBowLine, 1.1f);
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.6f, -0.6f), PointF(-14.0f, -10.6f), PointF(-19.4f, -3.8f), PointF(-17.6f, 6.6f), PointF(-2.4f, 3.4f) }, 0.5f);
        AddClosed(l2, { PointF(1.8f, -0.6f), PointF(13.6f, -11.6f), PointF(19.6f, -5.4f), PointF(18.6f, 5.4f), PointF(2.6f, 3.4f) }, 0.5f);
        FillVGrad(g, l1, -11.0f, 7.0f, kBowTop, kBowBot);
        FillVGrad(g, l2, -12.0f, 6.0f, kBowTop, kBowBot);
        Stroke(g, l1, kBowLine, 1.3f);
        Stroke(g, l2, kBowLine, 1.3f);
        Stroke(g, Open({ PointF(-3.4f, -0.2f), PointF(-12.4f, -5.6f) }, 0.5f), kBowLine, 0.9f);
        Stroke(g, Open({ PointF(3.6f, -0.4f), PointF(12.6f, -6.2f) }, 0.5f), kBowLine, 0.9f);
        FillEllipseC(g, -12.6f, -3.2f, 3.0f, 2.0f, C(90, 206, 226, 246));
        FillEllipseC(g, 12.8f, -4.0f, 3.2f, 2.1f, C(90, 206, 226, 246));
        DrawEllipse(g, 0.0f, 1.2f, 4.8f, 4.6f, 4.0f, C(255, 150, 190, 226), kBowLine, 1.3f);
        FillEllipseC(g, -1.4f, -0.4f, 1.6f, 1.3f, C(190, 255, 255, 255));
        g.Restore(st);
    }

    // ---- 10. 呆毛（细长弯钩，随风轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(158.0f, 54.0f);
        g.RotateTransform(hairSway * 5.0f);
        g.TranslateTransform(-158.0f, -54.0f);
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(161, 56), PointF(155, 44), PointF(146, 33), PointF(133, 27), PointF(121, 28),
            PointF(132, 30.4f), PointF(143, 37), PointF(151, 46), PointF(157, 57)
        }, 0.55f);
        FillVGrad(g, ah, 26.0f, 57.0f, C(255, 84, 100, 144), C(255, 66, 80, 124));
        Stroke(g, ah, C(190, 44, 54, 94), 1.25f);
        Stroke(g, Open({ PointF(151, 44), PointF(141, 33), PointF(127, 29) }, 0.5f), Hs(kHairShine, 140), 1.5f);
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
    g.TranslateTransform(kCX, kBaseY);
    g.RotateTransform(p.tilt);
    g.ScaleTransform(1.0f - p.squash * 0.55f, 1.0f + p.squash);
    g.TranslateTransform(-kCX, -kBaseY);

    const float bodyDy = br * 1.0f * amp;
    const float hairSway = p.hairOn ? Sat((p.hair != 0.0f ? p.hair : std::sin(t * 1.6f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float tailWag = p.tailOn ? Sat((p.tail != 0.0f ? p.tail : std::sin(t * 2.2f + 0.6f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float finWig  = p.finOn ? Sat((p.fin != 0.0f ? p.fin : std::sin(t * 1.9f + 0.4f)) * amp, -1.8f, 1.8f) : 0.0f;
    const float arm = Sat(p.arm, -1.4f, 1.4f);

    // ---- 1. 后发（跟着头和呼吸轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 112.0f);
        g.RotateTransform(p.headTilt * 0.35f);
        g.TranslateTransform(-166.0f, -112.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 2. 鲸尾
    DrawTail(g, tailWag);

    // ---- 3. 双腿白袜 + 玛丽珍鞋（裙下只露一小截）
    DrawLeg(g, 150.5f, false);
    DrawLeg(g, 190.0f, true);

    // ---- 5. 身体（呼吸时腰腹轻微鼓起）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 240.0f);
        g.ScaleTransform(1.0f + 0.010f * br * amp, 1.0f + 0.007f * br * amp);
        g.TranslateTransform(-166.0f, -240.0f + bodyDy * 0.35f);
        DrawSkirt(g);
        DrawBodice(g);
        DrawApron(g);
        DrawArms(g, p, arm);
        DrawCollar(g);
        g.Restore(st);
    }

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(166.0f, 172.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-166.0f, -172.0f + bodyDy);
        DrawHead(g, p, hairSway);
        g.Restore(st);
    }

    // ---- 7. 鲸鳍耳（从两鬓发际伸出，画在头部之上；鳍根被发带/侧发压住）
    DrawFins(g, finWig);

    // ---- 7. 睡着时飘出的 Zzz
    if (p.sleep > 0.5f) {
        for (int i = 0; i < 2; ++i) {
            const float ph = std::fmod(t * 0.45f + (float)i * 0.5f, 1.0f);
            const float a = std::sin(kPi * ph) * 0.75f;
            if (a <= 0.05f) continue;
            const float zx = 250.0f + ph * 14.0f + (float)i * 6.0f;
            const float zy = 76.0f - ph * 22.0f - (float)i * 4.0f;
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