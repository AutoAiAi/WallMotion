// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
//
// 坐标体系：对照参考立绘（283x344）按 X=170+(xr-136)*0.95、Y=0.95*yr-27 逐点换算：
//   呆毛尖 (111,30) / 发箍外缘顶 (171,23) 左右端 (98,83)/(235,78)
//   眼中心 (143.5,129.5)/(192.5,127.5) 虹膜半径 (10.3,12.3) 脸下巴 y=164.5
//   领结 (168.5,170) 束腰带 y199.5..211.5 围裙 y211..250 裙摆荷叶底 y268
//   鞋 y277..297（左 155 / 右 192.5） 尾鳍尖 (304,180) 发尾垂到 y≈255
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

// ================================================================ 配色（取自参考立绘取样）
static const Color kHairTop    = C(255, 84, 102, 150);    // 头顶板岩蓝 #526394
static const Color kHairMid    = C(255, 86, 104, 151);
static const Color kHairLow    = C(255, 78, 92, 138);    // 中下段略深、偏紫（参考 #41487A/#505F88）
static const Color kHairTip    = C(255, 116, 152, 188);  // 发尾浅青蓝 #7498BC
static const Color kHairDeep   = C(255, 54, 66, 100);
static const Color kHairLine   = C(160, 40, 50, 84);
static const Color kHairShine  = C(120, 122, 146, 190);
static const Color kHairRidge  = C(150, 140, 172, 212);
static const Color kSkinTop    = C(255, 253, 240, 234);
static const Color kSkinBot    = C(255, 245, 218, 208);
static const Color kSkinLine   = C(190, 198, 152, 140);
static const Color kBlush      = C(150, 243, 186, 180);
static const Color kDressTop   = C(255, 70, 68, 100);     // 深藏青连衣裙 #424060
static const Color kDressMid   = C(255, 54, 52, 80);
static const Color kDressDark  = C(255, 42, 41, 62);
static const Color kDressLine  = C(228, 24, 24, 42);
static const Color kApronTop   = C(255, 241, 237, 231);  // 暖米白围裙
static const Color kApronBot   = C(255, 222, 217, 220);
static const Color kLaceFill   = C(255, 239, 234, 230);
static const Color kLaceLine   = C(190, 170, 165, 179);
static const Color kApronLine  = C(180, 170, 165, 178);
static const Color kGold       = C(232, 170, 148, 116);
static const Color kGoldLight  = C(250, 214, 190, 152);
static const Color kGoldDark   = C(215, 110, 92, 68);
static const Color kBowTop     = C(255, 112, 154, 194);  // 浅蓝蝴蝶结 #76A6CE
static const Color kBowBot     = C(255, 84, 124, 166);
static const Color kBowLine    = C(212, 50, 82, 126);
static const Color kFinTop     = C(255, 74, 72, 104);
static const Color kFinBot     = C(255, 50, 48, 82);
static const Color kFinBelly   = C(255, 162, 164, 194);
static const Color kFinBellySh = C(230, 120, 124, 158);
static const Color kFinLine    = C(225, 26, 30, 52);
static const Color kTailTop    = C(255, 60, 70, 108);
static const Color kTailBot    = C(255, 32, 40, 74);
static const Color kTailBelly  = C(240, 104, 110, 144);
static const Color kTailLine   = C(220, 24, 28, 50);
static const Color kShoe       = C(255, 46, 52, 82);
static const Color kShoeDark   = C(255, 24, 30, 54);
static const Color kShoeLine   = C(235, 18, 20, 38);
static const Color kNeckBowTop = C(255, 60, 56, 86);
static const Color kNeckBowBot = C(255, 42, 34, 54);
static const Color kLash       = C(255, 46, 36, 42);
static const Color kIrisRim    = C(255, 38, 44, 76);
static const Color kWhaleInk   = C(255, 96, 102, 134);
static const Color kWhaleInkD  = C(255, 66, 74, 108);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 1. 鲸尾（裙后右侧伸出，向右上翘起分叉尾鳍）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(236.0f, 254.0f);
    g.RotateTransform(wag * 4.5f);
    g.TranslateTransform(-236.0f, -254.0f);

    GraphicsPath tl;
    AddClosed(tl, {
        // 尾身上缘（自裙后伸出，厚实，向右上翘）
        PointF(212, 249), PointF(228, 244.5f), PointF(244, 238), PointF(258, 229.5f), PointF(270, 219), PointF(279.5f, 206), PointF(286.5f, 193),
        // 尾鳍上叶（厚圆花瓣状，向上翘起）
        PointF(290.5f, 185.5f), PointF(296.5f, 179.5f), PointF(303.5f, 176.6f), PointF(310.5f, 177.2f), PointF(314.6f, 181),
        PointF(313.6f, 187.5f), PointF(309.6f, 194.5f), PointF(304.4f, 201), PointF(298.6f, 206.4f), PointF(293.6f, 209.6f),
        // 尾鳍缺口 → 下叶（短而圆，指向右下）
        PointF(299.4f, 212.6f), PointF(306, 217.6f), PointF(305, 223.8f), PointF(298.4f, 228.4f), PointF(290.4f, 230),
        // 尾身下缘：深弧兜回裙后
        PointF(282.4f, 237.4f), PointF(273.4f, 246.4f), PointF(262.4f, 255.4f), PointF(250.4f, 262.4f), PointF(237.4f, 266.8f),
        PointF(224.4f, 266.6f), PointF(213.4f, 261.6f)
    }, 0.42f);
    FillVGrad(g, tl, 176.0f, 268.0f, kTailTop, kTailBot);

    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    // 尾身上缘的浅灰蓝受光带（让尾巴有厚度）
    GraphicsPath ridge;
    AddClosed(ridge, {
        PointF(214, 251.5f), PointF(230, 247), PointF(246, 240), PointF(260, 231), PointF(272, 220), PointF(281, 207), PointF(288, 194),
        PointF(292, 188), PointF(296, 192), PointF(290, 204), PointF(281, 217), PointF(269, 229), PointF(255, 238.5f),
        PointF(240, 246), PointF(225, 251.5f), PointF(214, 254.5f)
    }, 0.45f);
    FillSolid(g, ridge, C(150, 112, 124, 158));
    // 尾身浅灰蓝腹面（沿下缘一条宽带）
    GraphicsPath belly;
    AddClosed(belly, {
        PointF(216, 258), PointF(234, 263.6f), PointF(250, 260), PointF(264, 251), PointF(276, 240.5f),
        PointF(286, 231.6f), PointF(294, 226.6f), PointF(291, 233), PointF(280, 243), PointF(268, 253), PointF(254, 261.5f),
        PointF(240, 266.4f), PointF(224, 265.6f)
    }, 0.42f);
    FillVGrad(g, belly, 226.0f, 266.0f, C(220, 74, 80, 116), C(210, 56, 62, 96));
    Stroke(g, Open({ PointF(222, 256.6f), PointF(240, 261), PointF(254, 257), PointF(268, 248), PointF(280, 238), PointF(290, 229.4f) }, 0.5f), C(140, 136, 144, 180), 1.6f);
    // 尾身暗部（靠近裙后的一小片）
    FillEllipseC(g, 232.0f, 258.0f, 26.0f, 7.0f, C(40, 26, 32, 60));
    // 尾鳍两叶受光边
    Stroke(g, Open({ PointF(292, 187.4f), PointF(299, 181.6f), PointF(307, 179.4f) }, 0.5f), C(130, 150, 170, 200), 2.0f);
    Stroke(g, Open({ PointF(292, 215.6f), PointF(298.6f, 217.4f) }, 0.5f), C(120, 140, 164, 190), 1.6f);
    g.Restore(cs);
    Stroke(g, tl, kTailLine, 1.6f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 2. 后发（两侧长卷发：深蓝上段 → 浅青蓝下段，螺旋卷尾）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 118.0f ? 0.0f : (y - 118.0f) / 132.0f;
        return x + sway * w * w * 7.5f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };
    GraphicsPath hair;
    AddClosed(hair, {
        // 顶部（被头/发箍压住）+ 左侧外轮廓：上节贴头顺下，下节外扩成大卷，发尾在 y≈252 收尖
        P(104, 84), P(98, 96), P(95, 109), P(93, 122), P(91, 135), P(88, 146), P(86, 156), P(84, 166),
        P(83, 176), P(81, 186), P(77, 196), P(74, 206), P(73, 216), P(75, 226), P(79, 235), P(85, 243),
        P(92, 248), P(100, 251), P(108, 252),
        P(116, 247), P(124, 238), P(133, 230), P(144, 225), P(157, 223), P(170, 222), P(184, 222), P(197, 223),
        P(210, 226), P(221, 232), P(230, 241), P(238, 248), P(246, 252), P(254, 250), P(260, 243), P(264, 235),
        P(266, 226), P(267, 216), P(266, 206), P(267, 196), P(268, 186), P(268, 176), P(267, 166), P(266, 156),
        P(265, 146), P(263, 136), P(260, 126), P(256, 116), P(251, 104), P(245, 94), P(236, 86),
        P(217, 78), P(196, 76), P(176, 76), P(158, 77), P(142, 78), P(126, 80), P(114, 82)
    }, 0.40f);
    FillVGrad(g, hair, 70.0f, 200.0f, kHairTop, C(255, 62, 70, 120));

    GraphicsState cs = g.Save();
    g.SetClip(&hair);
    // 下段浅青蓝渐变（y≈178 起泛青，发尾最亮）
    OverlayBand(g, 178.0f, 236.0f, C(40, 110, 150, 180), C(200, 120, 158, 196));
    // 身体后面的内层暗部（让两侧头发有前后层次）
    {
        GraphicsPath dk;
        AddClosed(dk, {
            P(126, 96), P(122, 140), P(126, 190), P(134, 246), P(206, 246), P(212, 190),
            P(214, 140), P(210, 96)
        }, 0.5f);
        FillSolid(g, dk, C(62, 44, 62, 72));
    }
    auto clump = [&](std::initializer_list<PointF> pts, float tension, float w, Color c) {
        std::vector<PointF> v;
        for (const PointF& q : pts) v.push_back(PointF(sx(q.X, q.Y), q.Y));
        GraphicsPath p;
        p.AddCurve(v.data(), (INT)v.size(), tension);
        Pen pen(c, w);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        pen.SetLineJoin(LineJoinRound);
        g.DrawPath(&pen, &p);
    };
    // ======== 左侧长卷发：上节贴头顺下，下节外扩成大卷 ========
    clump({ P(90, 138), P(86, 152), P(84, 168), P(84, 184), P(80, 198) }, 0.5f, 8.0f, C(70, 122, 146, 190));
    clump({ P(88, 144), P(85, 158), P(84, 172), P(85, 186) }, 0.5f, 3.0f, C(110, 150, 176, 214));
    clump({ P(79, 198), P(75, 210), P(75, 222), P(80, 234), P(88, 244), P(98, 250), P(108, 252) }, 0.5f, 8.0f, C(90, 124, 150, 192));
    clump({ P(78, 204), P(76, 215), P(78, 227), P(85, 238), P(94, 246) }, 0.5f, 3.2f, C(120, 160, 190, 218));
    // 卷与卷之间的深靛软分界
    clump({ P(97, 140), P(93, 156), P(92, 172), P(94, 188), P(90, 202) }, 0.5f, 6.4f, C(80, 40, 50, 110));
    clump({ P(90, 200), P(86, 212), P(86, 224), P(91, 236), P(100, 246) }, 0.5f, 6.0f, C(78, 42, 52, 110));
    // 卷心钩线
    Stroke(g, Open({ P(91, 142), P(86, 156), P(83, 172), P(84, 188), P(88, 198), P(95, 197), P(97, 189) }, 0.5f), C(190, 36, 46, 120), 2.2f);
    Stroke(g, Open({ P(84, 200), P(79, 211), P(78, 223), P(82, 235), P(90, 245), P(98, 249), P(101, 242) }, 0.5f), C(190, 36, 46, 120), 2.2f);
    // 外缘受光细线
    Stroke(g, Open({ P(88, 150), P(85, 164), P(84, 178), P(82, 192) }, 0.5f), C(200, 156, 180, 230), 1.7f);
    Stroke(g, Open({ P(78, 204), P(75, 216), P(77, 228), P(83, 238), P(92, 246) }, 0.5f), C(190, 164, 194, 236), 1.7f);

    // ======== 右侧长卷发：上节大卷 + 下节外翻卷 ========
    clump({ P(258, 126), P(263, 142), P(265, 158), P(265, 174), P(262, 190), P(255, 202) }, 0.5f, 8.0f, C(70, 122, 146, 190));
    clump({ P(260, 132), P(264, 146), P(265, 160), P(264, 174), P(261, 186) }, 0.5f, 3.0f, C(110, 150, 176, 214));
    clump({ P(258, 198), P(263, 210), P(262, 222), P(256, 234), P(247, 244), P(238, 250) }, 0.5f, 8.0f, C(90, 124, 150, 192));
    clump({ P(260, 204), P(262, 215), P(259, 226), P(251, 236), P(242, 244) }, 0.5f, 3.2f, C(120, 160, 190, 218));
    // 卷间深靛软分界
    clump({ P(250, 128), P(256, 144), P(258, 160), P(257, 176), P(251, 192) }, 0.5f, 6.4f, C(80, 40, 50, 110));
    clump({ P(249, 200), P(254, 212), P(252, 224), P(245, 236) }, 0.5f, 6.0f, C(78, 42, 52, 106));
    // 卷心钩线
    Stroke(g, Open({ P(250, 126), P(257, 140), P(261, 156), P(262, 172), P(258, 186), P(251, 195), P(245, 191), P(246, 183) }, 0.5f), C(190, 36, 46, 120), 2.2f);
    Stroke(g, Open({ P(254, 198), P(260, 207), P(261, 218), P(257, 229), P(249, 237), P(241, 239), P(238, 232) }, 0.5f), C(190, 36, 46, 120), 2.2f);
    // 外缘受光细线
    Stroke(g, Open({ P(263, 140), P(265, 154), P(265, 168), P(263, 182) }, 0.5f), C(200, 156, 180, 230), 1.7f);
    Stroke(g, Open({ P(261, 204), P(262, 216), P(258, 228), P(249, 238) }, 0.5f), C(190, 164, 194, 236), 1.6f);

    // ---- 中段发片内的柔和起伏（避免两卷之间成为一块平整的蓝布）
    clump({ P(104, 128), P(99, 148), P(97, 168), P(100, 188), P(106, 202) }, 0.5f, 7.0f, C(48, 118, 140, 186));
    clump({ P(110, 126), P(105, 146), P(103, 166), P(106, 186), P(114, 200) }, 0.5f, 4.4f, C(46, 76, 40, 52));
    clump({ P(243, 124), P(248, 144), P(249, 164), P(245, 184), P(236, 198) }, 0.5f, 7.0f, C(48, 118, 140, 186));
    clump({ P(237, 120), P(241, 140), P(242, 160), P(237, 180), P(228, 194) }, 0.5f, 4.4f, C(46, 76, 40, 52));
    // ---- 细发丝（顺着卷势的长线，让大卷内有流动感）
    Stroke(g, Open({ P(93, 132), P(89, 146), P(87, 162), P(87, 178) }, 0.5f), C(86, 40, 50, 90), 1.15f);
    Stroke(g, Open({ P(101, 148), P(97, 164), P(96, 182), P(98, 198) }, 0.5f), C(76, 40, 50, 80), 1.1f);
    Stroke(g, Open({ P(96, 204), P(92, 216), P(92, 228), P(97, 240) }, 0.5f), C(72, 40, 50, 76), 1.1f);
    Stroke(g, Open({ P(92, 158), P(90, 174), P(91, 190) }, 0.5f), C(104, 150, 170, 210), 1.25f);
    Stroke(g, Open({ P(88, 222), P(89, 234), P(95, 245) }, 0.5f), C(124, 164, 190, 224), 1.3f);
    Stroke(g, Open({ P(252, 110), P(258, 126), P(262, 144), P(263, 160) }, 0.5f), C(84, 40, 50, 90), 1.15f);
    Stroke(g, Open({ P(252, 152), P(254, 170), P(251, 188), P(244, 200) }, 0.5f), C(76, 40, 50, 80), 1.1f);
    Stroke(g, Open({ P(244, 205), P(246, 219), P(241, 233) }, 0.5f), C(70, 40, 50, 70), 1.1f);
    Stroke(g, Open({ P(261, 150), P(262, 168), P(259, 186) }, 0.5f), C(104, 150, 170, 210), 1.25f);
    Stroke(g, Open({ P(247, 226), P(244, 238), P(237, 246) }, 0.5f), C(124, 164, 190, 224), 1.3f);

    // ---- 发尾大卷的深色卷线（让青色发尾读作一缕缕卷发）
    Stroke(g, Open({ P(88, 194), P(80, 205), P(78, 217), P(83, 229), P(92, 240), P(103, 247) }, 0.5f), C(150, 40, 52, 130), 2.4f);
    Stroke(g, Open({ P(99, 190), P(93, 202), P(92, 214), P(97, 226), P(107, 236), P(118, 243) }, 0.5f), C(140, 40, 52, 120), 2.0f);
    Stroke(g, Open({ P(256, 194), P(262, 205), P(263, 217), P(258, 229), P(249, 240), P(238, 247) }, 0.5f), C(150, 40, 52, 130), 2.4f);
    Stroke(g, Open({ P(245, 190), P(251, 202), P(251, 214), P(246, 226), P(236, 236), P(225, 243) }, 0.5f), C(140, 40, 52, 120), 2.0f);
    // 卷面受光
    Stroke(g, Open({ P(84, 200), P(79, 211), P(79, 222), P(84, 233) }, 0.5f), C(190, 180, 206, 232), 2.2f);
    Stroke(g, Open({ P(260, 200), P(264, 211), P(263, 222), P(258, 233) }, 0.5f), C(190, 180, 206, 232), 2.2f);

    g.Restore(cs);
    // 外轮廓（深靛蓝）
    Stroke(g, hair, C(150, 38, 48, 88), 1.5f);
}
// ---------------------------------------------------------------- 3. 腿：白袜 + 深蓝玛丽珍鞋（带小蝴蝶结）
inline void DrawLeg(Graphics& g, float cx, bool right) {
    // 白袜（裙摆下露出一小截，y 263..277）
    {
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(cx - 10.4f, 264.0f), PointF(cx - 10.8f, 269.0f), PointF(cx - 9.6f, 275.0f),
            PointF(cx, 276.6f), PointF(cx + 9.6f, 275.0f), PointF(cx + 10.8f, 269.0f), PointF(cx + 10.4f, 264.0f),
            PointF(cx, 262.8f)
        }, 0.42f);
        FillVGrad(g, sock, 262.0f, 277.0f, C(255, 240, 236, 238), C(255, 206, 202, 214));
        Stroke(g, sock, C(170, 156, 156, 178), 1.1f);
        // 袜口荷叶小边
        FillEllipseC(g, cx, 264.4f, 9.8f, 2.6f, C(255, 242, 238, 238));
        Stroke(g, Open({ PointF(cx - 9.6f, 264.8f), PointF(cx, 266.2f), PointF(cx + 9.6f, 264.8f) }, 0.5f), C(170, 158, 160, 182), 1.0f);
    }
    // 深蓝玛丽珍鞋（y 272..298）
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 11.8f, 284.0f), PointF(cx - 12.0f, 278.6f), PointF(cx - 8.4f, 274.6f),
            PointF(cx - 1.8f, 273.4f), PointF(cx + 5.8f, 274.0f), PointF(cx + 11.0f, 277.2f),
            PointF(cx + 12.4f, 282.6f), PointF(cx + 12.4f, 289.6f), PointF(cx + 9.4f, 295.0f),
            PointF(cx + 2.2f, 297.8f), PointF(cx - 5.2f, 297.6f), PointF(cx - 9.8f, 294.4f),
            PointF(cx - 12.0f, 290.0f)
        }, 0.44f);
        FillVGrad(g, shoe, 273.0f, 298.0f, kShoe, kShoeDark);
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        // 鞋头高光
        FillEllipseC(g, cx - 2.8f, 291.6f, 5.2f, 2.1f, C(120, 84, 92, 126));
        FillEllipseC(g, cx - 3.8f, 290.8f, 2.4f, 1.1f, C(120, 128, 158, 168));
        // 鞋底边线
        Stroke(g, Open({ PointF(cx - 11, 293.6f), PointF(cx, 297.0f), PointF(cx + 11, 293.4f) }, 0.5f), C(120, 16, 18, 32), 1.4f);
        g.Restore(cs);
        Stroke(g, shoe, kShoeLine, 1.4f);
        // 鞋带（横跨鞋背的浅灰带）
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 11.6f, 270.6f), PointF(cx, 272.6f), PointF(cx + 11.4f, 270.6f),
            PointF(cx + 11.8f, 275.4f), PointF(cx, 277.6f), PointF(cx - 11.8f, 275.4f)
        }, 0.4f);
        FillVGrad(g, strap, 270.6f, 277.6f, C(255, 172, 166, 180), C(255, 132, 128, 148));
        Stroke(g, strap, C(200, 70, 70, 92), 1.0f);
        // 扣带金点（外侧）
        DrawCircle(g, cx + (right ? -8.4f : 8.6f), 273.4f, 1.6f, kGold, kGoldDark, 0.7f);
    }
}

// ---------------------------------------------------------------- 4. 裙子（白色衬裙荷叶边 + 深蓝钟形裙 + 金色纹样/蝴蝶结）
// 裙摆下缘曲线（中间低、两侧上翘）：x 104.5..236.5 → y 247..268.2
inline float kHemY(float x) {
    float u = (x - 170.5f) / 66.0f;
    if (u < -1.0f) u = -1.0f; else if (u > 1.0f) u = 1.0f;
    const float u2 = u * u;
    return 268.2f - 21.2f * u2 * u2;
}
inline void DrawSkirt(Graphics& g) {
    // ---- 白色衬裙荷叶边（沿 U 形下摆的一圈圆形荷叶 + 底带）
    {
        const float x0 = 104.5f, x1 = 236.5f;
        const int NP = 22;
        PointF bp[NP + 1];
        for (int i = 0; i <= NP; ++i) {
            const float x = x0 + (x1 - x0) * (float)i / (float)NP;
            bp[i] = PointF(x, kHemY(x) - 4.6f);
        }
        GraphicsPath band;
        band.AddCurve(bp, NP + 1, 0.5f);
        {
            Pen o(kLaceLine, 8.8f);
            o.SetStartCap(LineCapRound); o.SetEndCap(LineCapRound); o.SetLineJoin(LineJoinRound);
            g.DrawPath(&o, &band);
            Pen fill(kLaceFill, 7.4f);
            fill.SetStartCap(LineCapRound); fill.SetEndCap(LineCapRound); fill.SetLineJoin(LineJoinRound);
            g.DrawPath(&fill, &band);
        }
        // 荷叶瓣（中间大、两端小；贴着下缘排开）
        const int N = 26;
        auto cxAt = [&](int i) { return x0 + ((float)i + 0.5f) * (x1 - x0) / (float)N; };
        auto rrAt = [&](float x) {
            const float u = (x - 170.5f) / 66.0f;
            return 3.7f - 0.8f * u * u;
        };
        for (int i = 0; i < N; ++i) {
            const float x = cxAt(i), r = rrAt(x);
            DrawCircle(g, x, kHemY(x) - r + 0.8f, r, C(255, 243, 238, 234), C(188, 174, 170, 188), 0.95f);
        }
        for (int i = 0; i < N; ++i) {
            const float x = cxAt(i), r = rrAt(x);
            const float y = kHemY(x) - r + 0.5f;
            DrawCircle(g, x, y, r, kLaceFill, kLaceLine, 1.0f);
            FillEllipseC(g, x, y + r * 0.42f, r * 0.60f, 1.7f, C(60, 204, 198, 210));
            StrokeStraight(g, x + 0.9f, y + r * 0.28f, x + 1.9f, y + r * 0.72f, C(74, 188, 182, 198), 0.9f);
        }
    }

    // ---- 深蓝钟形裙身（宽摆，裙边停在荷叶边上方）
    GraphicsPath skirt;
    AddClosed(skirt, {
        PointF(141, 203), PointF(130, 210), PointF(119, 220), PointF(110, 231), PointF(104.8f, 241.5f),
        PointF(106, 246.2f), PointF(112, 247.0f), PointF(125, 255.6f), PointF(145, 260.0f), PointF(162, 261.5f),
        PointF(176, 261.8f), PointF(192, 261.0f), PointF(210, 258.4f), PointF(226, 251.2f), PointF(236, 241.6f),
        PointF(236.6f, 230), PointF(229, 219), PointF(215, 210), PointF(200, 203)
    }, 0.42f);
    FillVGrad(g, skirt, 203.0f, 262.0f, C(255, 84, 80, 106), C(255, 54, 52, 76));
    GraphicsState cs = g.Save();
    g.SetClip(&skirt);
    // 裙面明暗：左侧略亮、右侧略暗，纵向褶线
    Stroke(g, Open({ PointF(128, 218), PointF(116, 236), PointF(112, 256) }, 0.5f), C(74, 100, 108, 148), 2.6f);
    Stroke(g, Open({ PointF(214, 218), PointF(228, 236), PointF(234, 252) }, 0.5f), C(70, 92, 102, 140), 2.6f);
    Stroke(g, Open({ PointF(156, 220), PointF(148, 244), PointF(144, 262) }, 0.5f), C(60, 24, 26, 54), 2.2f);
    Stroke(g, Open({ PointF(184, 220), PointF(192, 244), PointF(198, 262) }, 0.5f), C(60, 24, 26, 54), 2.2f);
    // 裙底暗带（荷叶边上方）
    OverlayBand(g, 250.0f, 262.0f, C(0, 18, 18, 34), C(120, 16, 16, 32));
    g.Restore(cs);
    Stroke(g, skirt, kDressLine, 1.45f);

    // ---- 细金线花边与金色纹样（沿裙摆下方一条弧线）
    Stroke(g, Open({ PointF(110, 239.2f), PointF(126, 247.6f), PointF(146, 252.0f), PointF(170.5f, 253.4f), PointF(195, 252.2f), PointF(216, 247.8f), PointF(232, 240.2f) }, 0.5f), Hs(kGold, 190), 1.15f);
    Stroke(g, Open({ PointF(114, 234.6f), PointF(130, 242.4f), PointF(148, 246.2f), PointF(170.5f, 247.4f), PointF(193, 246.4f), PointF(212, 242.4f), PointF(228, 235.2f) }, 0.5f), Hs(kGold, 120), 0.9f);
    Star4(g, 138, 243.4f, 1.6f, Hs(kGoldLight, 220), 12.0f);
    Star4(g, 203, 243.0f, 1.7f, Hs(kGoldLight, 220), -10.0f);
    Star4(g, 155, 248.6f, 1.35f, Hs(kGoldLight, 200), 15.0f);
    Star4(g, 188, 248.4f, 1.35f, Hs(kGoldLight, 200), 0.0f);
    FillEllipseC(g, 146, 246.4f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 166, 249.6f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 178, 249.5f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 196, 246.2f, 0.85f, 0.85f, Hs(kGold, 180));
    FillEllipseC(g, 124, 240.6f, 0.85f, 0.85f, Hs(kGold, 170));
    FillEllipseC(g, 219, 240.4f, 0.85f, 0.85f, Hs(kGold, 170));

    // ---- 金色小蝴蝶结（裙摆左右各一）
    auto goldBow = [&](float bx, float by, float rot, float sz) {
        GraphicsState st = g.Save();
        g.TranslateTransform(bx, by);
        g.RotateTransform(rot);
        g.ScaleTransform(sz, sz);
        GraphicsPath t1, t2;
        t1.AddPolygon((const PointF[]){ PointF(-1.6f, 1.5f), PointF(-4.4f, 12.5f), PointF(-1.2f, 11.2f), PointF(0.6f, 13.6f), PointF(1.4f, 1.8f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(1.4f, 1.8f), PointF(11.0f, 12.2f), PointF(8.2f, 12.6f), PointF(7.2f, 15.0f), PointF(-1.2f, 1.6f) }, 5);
        FillSolid(g, t1, Hs(kGold, 200)); Stroke(g, t1, kGoldDark, 0.8f);
        FillSolid(g, t2, Hs(kGold, 200)); Stroke(g, t2, kGoldDark, 0.8f);
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.0f, 0.6f), PointF(-8.2f, -5.2f), PointF(-11.6f, -1.4f), PointF(-9.6f, 4.6f), PointF(-1.8f, 2.2f) }, 0.5f);
        AddClosed(l2, { PointF(1.0f, 0.6f), PointF(8.2f, -5.2f), PointF(11.6f, -1.4f), PointF(9.6f, 4.6f), PointF(1.8f, 2.2f) }, 0.5f);
        FillSolid(g, l1, Hs(kGold, 225)); Stroke(g, l1, kGoldDark, 0.9f);
        FillSolid(g, l2, Hs(kGold, 225)); Stroke(g, l2, kGoldDark, 0.9f);
        Stroke(g, Open({ PointF(-2.2f, 0.8f), PointF(-7.0f, -2.8f) }, 0.5f), kGoldDark, 0.8f);
        Stroke(g, Open({ PointF(2.2f, 0.8f), PointF(7.0f, -2.8f) }, 0.5f), kGoldDark, 0.8f);
        DrawCircle(g, 0.0f, 1.2f, 2.0f, Hs(kGold, 235), kGoldDark, 0.8f);
        g.Restore(st);
    };
    goldBow(126.0f, 234.0f, 10.0f, 0.62f);
    goldBow(213.0f, 234.4f, -11.0f, 0.62f);
}

// ---------------------------------------------------------------- 5. 围裙（大圆角白围裙 + 一圈荷叶边 + 小鲸鱼刺绣）
inline void DrawApron(Graphics& g) {
    // 荷叶边（沿围裙边缘一圈大圆齿）
    {
        const PointF edge[18] = {
            PointF(146.5f, 204.5f), PointF(140.6f, 208.6f), PointF(137.2f, 215.2f), PointF(136.4f, 222.6f),
            PointF(138.8f, 230.2f), PointF(143.6f, 236.8f), PointF(150.4f, 242.0f), PointF(158.6f, 245.6f),
            PointF(167.4f, 247.6f), PointF(176.6f, 247.2f), PointF(185.6f, 245.2f), PointF(193.4f, 241.8f),
            PointF(199.4f, 236.8f), PointF(203.6f, 230.4f), PointF(205.4f, 223.2f), PointF(203.6f, 215.6f),
            PointF(199.6f, 209.4f), PointF(194.5f, 204.5f)
        };
        for (int i = 0; i < 17; ++i) {
            const float dx = edge[i + 1].X - edge[i].X, dy = edge[i + 1].Y - edge[i].Y;
            const float seg = std::sqrt(dx * dx + dy * dy);
            const int n = (int)(seg / 4.5f) + 1;
            for (int k = 0; k < n; ++k) {
                const float u = ((float)k + 0.5f) / (float)n;
                DrawCircle(g, edge[i].X + dx * u, edge[i].Y + dy * u, 4.1f, kLaceFill, kLaceLine, 0.95f);
            }
        }
    }
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(148, 204), PointF(192, 204), PointF(198.5f, 208.5f), PointF(203.6f, 215.5f), PointF(205.4f, 222.5f),
        PointF(203.6f, 229.5f), PointF(198.4f, 236), PointF(191, 241.2f), PointF(182.4f, 245.2f), PointF(173.4f, 247.2f),
        PointF(166.4f, 247.4f), PointF(158, 245.6f), PointF(150, 241.6f), PointF(143.4f, 235.6f), PointF(138.8f, 228.6f),
        PointF(137.4f, 221.4f), PointF(139.6f, 213.4f), PointF(144, 207.4f)
    }, 0.42f);
    FillVGrad(g, ap, 204.0f, 248.0f, kApronTop, kApronBot);
    Stroke(g, ap, kApronLine, 1.15f);
    Stroke(g, Open({ PointF(148, 205.4f), PointF(169.6f, 207.0f), PointF(191.4f, 205.4f) }, 0.5f), C(140, 184, 178, 192), 1.1f);
    // 褶皱软阴影
    Stroke(g, Open({ PointF(148.4f, 210), PointF(144.6f, 224), PointF(147.4f, 239) }, 0.5f), C(62, 194, 188, 202), 1.9f);
    Stroke(g, Open({ PointF(190.4f, 209), PointF(194.6f, 223), PointF(191.4f, 238) }, 0.5f), C(62, 194, 188, 202), 1.9f);
    Stroke(g, Open({ PointF(169.8f, 208), PointF(169.8f, 217) }, 0.5f), C(52, 194, 188, 202), 1.3f);
    Stroke(g, Open({ PointF(158, 211), PointF(156, 221) }, 0.5f), C(40, 196, 190, 204), 1.3f);
    Stroke(g, Open({ PointF(182, 211), PointF(184, 221) }, 0.5f), C(40, 196, 190, 204), 1.3f);

    // ---- 小鲸鱼刺绣（偏右下，约 14x14，头朝左、尾朝右上翘）
    {
        GraphicsState ws = g.Save();
        g.TranslateTransform(178.0f, 227.4f);
        g.ScaleTransform(0.74f, 0.74f);
        // 喷水小水柱
        Stroke(g, Open({ PointF(-7.4f, -7.6f), PointF(-8.4f, -10.6f) }, 0.5f), Hs(kWhaleInk, 205), 1.05f);
        Stroke(g, Open({ PointF(-6.0f, -8.0f), PointF(-6.0f, -11.2f) }, 0.5f), Hs(kWhaleInk, 205), 1.05f);
        Stroke(g, Open({ PointF(-4.6f, -7.6f), PointF(-3.6f, -10.4f) }, 0.5f), Hs(kWhaleInk, 205), 1.05f);
        GraphicsPath body;
        AddClosed(body, {
            PointF(-9.6f, 1.6f), PointF(-9.0f, -2.4f), PointF(-5.8f, -4.8f), PointF(-1.2f, -5.2f),
            PointF(2.8f, -4.0f), PointF(5.4f, -2.0f), PointF(6.6f, -3.8f), PointF(10.6f, -8.2f),
            PointF(10.4f, -4.6f), PointF(11.6f, -2.0f), PointF(7.8f, 1.2f), PointF(5.6f, 3.6f),
            PointF(1.8f, 6.2f), PointF(-2.6f, 6.8f), PointF(-6.6f, 5.8f), PointF(-8.8f, 3.6f)
        }, 0.48f);
        FillVGrad(g, body, -7.0f, 7.2f, C(255, 108, 114, 142), C(255, 88, 94, 124));
        Stroke(g, body, C(220, 58, 66, 98), 0.95f);
        g.SetClip(&body);
        FillEllipseC(g, -2.2f, 5.3f, 7.2f, 2.9f, C(236, 238, 243, 249));
        FillEllipseC(g, -1.6f, 1.0f, 6.8f, 1.5f, C(50, 76, 90, 120));
        g.Restore(ws);
        FillEllipseC(g, 174.0f, 227.0f, 0.75f, 0.8f, C(255, 30, 38, 68));
        FillEllipseC(g, 172.9f, 228.4f, 1.0f, 0.62f, C(120, 240, 178, 172));
    }
}

// ---------------------------------------------------------------- 6. 上身：白衬衫 + 深蓝肩带 + 束腰带（2×2 白扣）
inline void DrawBodice(Graphics& g) {
    // 白衬衫主体（领口→束腰之间）
    GraphicsPath bl;
    AddClosed(bl, {
        PointF(151, 160), PointF(170, 158), PointF(189, 160), PointF(188.5f, 176), PointF(188, 191),
        PointF(152, 191), PointF(151.5f, 176)
    }, 0.25f);
    FillVGrad(g, bl, 158.0f, 192.0f, C(255, 243, 238, 233), C(255, 224, 219, 222));
    // 中缝 + 2 颗小纽扣
    Stroke(g, Open({ PointF(169.4f, 168), PointF(169.4f, 180), PointF(169.4f, 190) }, 0.4f), C(140, 190, 184, 198), 1.0f);
    for (int i = 0; i < 2; ++i)
        FillEllipseC(g, 169.4f, 180.8f + (float)i * 5.6f, 1.45f, 1.45f, C(255, 62, 66, 96));
    // 深蓝肩带（自肩头斜向束腰）
    {
        GraphicsPath s1, s2;
        s1.AddPolygon((const PointF[]){ PointF(150.6f, 159.6f), PointF(158.6f, 159.6f), PointF(157.0f, 191), PointF(148.0f, 191) }, 4);
        s2.AddPolygon((const PointF[]){ PointF(181.4f, 159.6f), PointF(189.4f, 159.6f), PointF(192.4f, 191), PointF(183.6f, 191) }, 4);
        FillVGrad(g, s1, 158.0f, 192.0f, kDressTop, kDressMid); Stroke(g, s1, kDressLine, 1.15f);
        FillVGrad(g, s2, 158.0f, 192.0f, kDressTop, kDressMid); Stroke(g, s2, kDressLine, 1.15f);
        Stroke(g, Open({ PointF(153.0f, 162), PointF(150.8f, 188) }, 0.3f), C(90, 98, 132, 150), 1.2f);
        Stroke(g, Open({ PointF(186.6f, 162), PointF(189.6f, 188) }, 0.3f), C(90, 98, 132, 150), 1.2f);
    }
    // 深蓝束腰带（x 144.6..202.6, y 190..202），2×2 浅扣
    GraphicsPath bd;
    AddClosed(bd, {
        PointF(145.4f, 190.0f), PointF(201.6f, 190.0f), PointF(202.6f, 196.0f), PointF(201.8f, 202.0f),
        PointF(145.2f, 202.0f), PointF(144.6f, 196.0f)
    }, 0.2f);
    FillVGrad(g, bd, 189.0f, 203.0f, kDressTop, kDressMid);
    Stroke(g, bd, kDressLine, 1.35f);
    Stroke(g, Open({ PointF(147, 191.8f), PointF(173.5f, 191.4f), PointF(200.4f, 191.8f) }, 0.5f), Hs(kGold, 125), 0.9f);
    Stroke(g, Open({ PointF(146.4f, 200.4f), PointF(173.5f, 200.8f), PointF(201.0f, 200.4f) }, 0.5f), C(120, 18, 20, 40), 1.1f);
    {
        const float bx[2] = { 164.0f, 174.4f };
        for (int i = 0; i < 2; ++i) {
            FillEllipseC(g, bx[i] - 0.4f, 194.2f, 1.3f, 1.3f, C(255, 214, 210, 222));
            FillEllipseC(g, bx[i] + 0.4f, 198.2f, 1.3f, 1.3f, C(255, 214, 210, 222));
        }
    }
}

// ---------------------------------------------------------------- 7. 手臂（深蓝短泡袖 + 浅色袖口 + 握拳小手举在胸前）
inline void DrawArms(Graphics& g, const Pose& p, float arm) {
    (void)p;
    GraphicsState st = g.Save();
    g.TranslateTransform(170.0f, 190.0f);
    g.RotateTransform(arm * 3.0f);
    g.TranslateTransform(-170.0f, -190.0f + arm * 2.0f);

    // ---- 左泡袖（深蓝圆鼓，包住拳头外侧与上方）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(129.0f, 174.0f), PointF(139.5f, 172.4f), PointF(148.5f, 176.6f), PointF(152.4f, 185.0f),
            PointF(150.6f, 194.4f), PointF(144.6f, 201.2f), PointF(135.4f, 204.0f), PointF(126.4f, 201.0f),
            PointF(120.6f, 193.0f), PointF(119.6f, 184.0f), PointF(122.4f, 177.2f)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 204.0f, C(255, 62, 60, 92), kDressDark);
        Stroke(g, Open({ PointF(124.6f, 180.0f), PointF(121.6f, 187.6f), PointF(122.4f, 196.0f) }, 0.5f), C(92, 100, 136, 160), 2.2f);
        Stroke(g, Open({ PointF(131.4f, 199.6f), PointF(137.6f, 202.2f), PointF(144.6f, 199.4f) }, 0.5f), C(70, 20, 22, 44), 1.8f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 右泡袖
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(210.0f, 174.0f), PointF(199.5f, 172.4f), PointF(190.5f, 176.6f), PointF(186.6f, 185.0f),
            PointF(188.4f, 194.4f), PointF(194.4f, 201.2f), PointF(203.6f, 204.0f), PointF(212.6f, 201.0f),
            PointF(218.4f, 193.0f), PointF(219.4f, 184.0f), PointF(216.6f, 177.2f)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 204.0f, C(255, 62, 60, 92), kDressDark);
        Stroke(g, Open({ PointF(214.4f, 180.0f), PointF(217.4f, 187.6f), PointF(216.6f, 196.0f) }, 0.5f), C(92, 100, 136, 160), 2.2f);
        Stroke(g, Open({ PointF(207.6f, 199.6f), PointF(201.4f, 202.2f), PointF(194.4f, 199.4f) }, 0.5f), C(70, 20, 22, 44), 1.8f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 袖口（浅灰蓝细环，套在手腕外，只露一圈）
    auto cuff = [&](float hx, float hy, float rot, float s) {
        GraphicsState cs = g.Save();
        g.TranslateTransform(hx, hy);
        g.RotateTransform(rot);
        GraphicsPath cf;
        AddClosed(cf, {
            PointF(-12.2f * s, -1.8f * s), PointF(-9.8f * s, -9.0f * s), PointF(-2.6f * s, -12.4f * s), PointF(5.6f * s, -11.8f * s),
            PointF(11.2f * s, -7.0f * s), PointF(12.8f * s, 0.6f * s), PointF(10.4f * s, 8.2f * s), PointF(3.4f * s, 12.2f * s),
            PointF(-4.6f * s, 11.8f * s), PointF(-10.4f * s, 7.4f * s)
        }, 0.46f);
        FillVGrad(g, cf, -12.0f * s, 12.0f * s, C(255, 168, 172, 200), C(255, 118, 122, 156));
        Stroke(g, cf, C(255, 36, 40, 64), 1.2f);
        g.Restore(cs);
    };
    cuff(139.5f, 189.5f, -8.0f, 0.72f);
    cuff(199.5f, 188.0f, 8.0f, 0.72f);

    // ---- 左手（握拳小圆手，举在胸前）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(139.5f, 189.5f);
        g.RotateTransform(-6.0f);
        g.ScaleTransform(0.80f, 0.80f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.2f, -1.8f), PointF(-7.0f, -7.0f), PointF(-1.6f, -9.5f), PointF(4.4f, -8.8f),
            PointF(8.8f, -4.1f), PointF(9.6f, 2.2f), PointF(6.8f, 7.4f), PointF(1.2f, 9.6f), PointF(-4.6f, 8.4f),
            PointF(-8.8f, 4.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 253, 238, 230), C(255, 243, 214, 202));
        Stroke(g, hd, C(255, 196, 154, 142), 1.5f);
        Stroke(g, Open({ PointF(-3.0f, -5.2f), PointF(-3.8f, -0.4f), PointF(-2.6f, 4.2f) }, 0.5f), C(175, 204, 152, 140), 1.2f);
        Stroke(g, Open({ PointF(1.4f, -4.6f), PointF(0.6f, 0.4f), PointF(1.6f, 4.8f) }, 0.5f), C(175, 204, 152, 140), 1.2f);
        FillEllipseC(g, -3.4f, -5.2f, 3.0f, 1.8f, C(120, 254, 246, 236));
        g.Restore(hs);
    }
    // ---- 右手（握拳小圆手）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(199.5f, 188.0f);
        g.RotateTransform(6.0f);
        g.ScaleTransform(0.80f, 0.80f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.0f, -4.1f), PointF(-4.4f, -8.8f), PointF(1.6f, -9.5f), PointF(7.0f, -7.0f),
            PointF(9.4f, -1.8f), PointF(8.8f, 4.2f), PointF(4.6f, 8.4f), PointF(-1.2f, 9.6f), PointF(-6.8f, 7.4f),
            PointF(-9.6f, 2.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 253, 238, 230), C(255, 243, 214, 202));
        Stroke(g, hd, C(255, 196, 154, 142), 1.5f);
        Stroke(g, Open({ PointF(3.0f, -5.2f), PointF(3.8f, -0.4f), PointF(2.6f, 4.2f) }, 0.5f), C(175, 204, 152, 140), 1.2f);
        Stroke(g, Open({ PointF(-1.4f, -4.6f), PointF(-0.6f, 0.4f), PointF(-1.6f, 4.8f) }, 0.5f), C(175, 204, 152, 140), 1.2f);
        FillEllipseC(g, 3.2f, -5.2f, 3.0f, 1.8f, C(120, 254, 246, 236));
        g.Restore(hs);
    }
    g.Restore(st);
}

// ---------------------------------------------------------------- 8. 领口：白色荷叶翻领 + 深蓝蝴蝶结 + 青色菱形宝石
inline void DrawCollar(Graphics& g) {
    // 白色荷叶立领（左右两串圆瓣）
    auto ruffle = [&](float sx) {
        // sx: -1 左 / +1 右，中心线 x = 169 + sx*24.4 附近
        const float c = 169.0f + sx * 24.4f;
        DrawCircle(g, c + sx * 0.4f, 161.0f, 6.0f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c + sx * 2.2f, 167.0f, 6.2f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c + sx * 3.0f, 173.4f, 6.0f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c + sx * 2.0f, 179.4f, 5.6f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c - sx * 0.6f, 184.4f, 5.0f, kLaceFill, kLaceLine, 1.0f);
        // 抹平内部接缝，读作一整块荷叶布
        FillEllipseC(g, c + sx * 1.0f, 173.0f, 5.0f, 11.6f, kLaceFill);
        Stroke(g, Open({ PointF(c + sx * 1.6f, 161.4f), PointF(c + sx * 5.4f, 167.4f), PointF(c + sx * 5.8f, 174.4f), PointF(c + sx * 3.2f, 180.8f) }, 0.5f), C(116, 188, 182, 198), 1.1f);
        Stroke(g, Open({ PointF(c + sx * 0.6f, 170.0f), PointF(c + sx * 1.4f, 176.6f), PointF(c + sx * 0.6f, 183.0f) }, 0.5f), C(120, 196, 190, 204), 0.9f);
    };
    ruffle(-1.0f);
    ruffle(1.0f);

    // 深蓝蝴蝶结（中心 168.8, 169.2，放大到参考比例）
    {
        GraphicsState bs = g.Save();
        g.TranslateTransform(168.8f, 169.0f);
        g.ScaleTransform(1.06f, 1.06f);
        g.TranslateTransform(-168.8f, -169.0f);
        GraphicsPath tl, tr, t1, t2;
        AddClosed(tl, { PointF(167.4f, 166.0f), PointF(161, 162.0f), PointF(156.8f, 163.4f), PointF(155.6f, 168.8f), PointF(157.6f, 174.4f), PointF(162.8f, 175.2f), PointF(167.6f, 171.6f) }, 0.5f);
        AddClosed(tr, { PointF(170.0f, 166.0f), PointF(176.4f, 162.0f), PointF(180.6f, 163.4f), PointF(181.8f, 168.8f), PointF(179.8f, 174.4f), PointF(174.6f, 175.2f), PointF(169.8f, 171.6f) }, 0.5f);
        t1.AddPolygon((const PointF[]){ PointF(165.4f, 171.8f), PointF(162.0f, 178.2f), PointF(165.2f, 176.8f), PointF(166.6f, 179.0f), PointF(168.0f, 173.0f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(172.0f, 171.8f), PointF(175.4f, 178.2f), PointF(172.2f, 176.8f), PointF(170.8f, 179.0f), PointF(169.4f, 173.0f) }, 5);
        FillVGrad(g, t1, 172.0f, 179.0f, kNeckBowTop, kNeckBowBot); Stroke(g, t1, kDressLine, 1.1f);
        FillVGrad(g, t2, 172.0f, 179.0f, kNeckBowTop, kNeckBowBot); Stroke(g, t2, kDressLine, 1.1f);
        FillVGrad(g, tl, 162.0f, 176.0f, kNeckBowTop, kNeckBowBot); Stroke(g, tl, kDressLine, 1.3f);
        FillVGrad(g, tr, 162.0f, 176.0f, kNeckBowTop, kNeckBowBot); Stroke(g, tr, kDressLine, 1.3f);
        Stroke(g, Open({ PointF(165.8f, 166.6f), PointF(159.6f, 164.6f) }, 0.5f), C(100, 114, 148, 180), 1.1f);
        Stroke(g, Open({ PointF(171.6f, 166.6f), PointF(177.8f, 164.6f) }, 0.5f), C(100, 114, 148, 180), 1.1f);
        // 灰青色菱形宝石
        GraphicsPath gem;
        gem.AddPolygon((const PointF[]){ PointF(168.8f, 161.6f), PointF(173.4f, 166.2f), PointF(168.8f, 170.8f), PointF(164.2f, 166.2f) }, 4);
        FillVGrad(g, gem, 161.0f, 171.0f, C(255, 126, 176, 172), C(255, 64, 124, 128));
        Stroke(g, gem, C(222, 32, 64, 72), 1.0f);
        FillEllipseC(g, 167.4f, 164.0f, 1.3f, 1.5f, C(190, 224, 240, 246));
        g.Restore(bs);
    }
}

// ---------------------------------------------------------------- 9. 眼睛（竖椭圆大眼：上深靛 → 下亮天蓝，左上大高光）
inline void DrawEye(Graphics& g, float cx, float cy, float dir, const Pose& p) {
    const float rx = 13.0f, ry = 14.5f;
    const bool closed = (p.sleep > 0.5f) || (p.blink > 0.5f);
    if (p.sleep > 0.5f || p.happy > 0.5f || closed) {
        FillEllipseC(g, cx, cy + 0.4f, rx + 1.0f, ry + 0.4f, C(255, 252, 236, 224));
        if (p.sleep > 0.5f) {
            Stroke(g, Open({ PointF(cx - dir * 10.6f, cy + 0.4f), PointF(cx - dir * 4.2f, cy + 5.0f), PointF(cx + dir * 4.4f, cy + 5.0f), PointF(cx + dir * 11.0f, cy + 1.0f) }, 0.55f), kLash, 2.7f);
            Stroke(g, Open({ PointF(cx + dir * 8.0f, cy + 3.8f), PointF(cx + dir * 9.9f, cy + 6.6f) }, 0.5f), kLash, 1.6f);
            Stroke(g, Open({ PointF(cx + dir * 3.0f, cy + 4.8f), PointF(cx + dir * 4.0f, cy + 7.6f) }, 0.5f), kLash, 1.3f);
            Stroke(g, Open({ PointF(cx - dir * 9.6f, cy - 4.0f), PointF(cx, cy - 6.0f), PointF(cx + dir * 9.6f, cy - 4.0f) }, 0.5f), C(150, 212, 166, 152), 1.3f);
        } else if (p.happy > 0.5f) {
            Stroke(g, Open({ PointF(cx - dir * 11.4f, cy + 5.2f), PointF(cx - dir * 5.2f, cy - 4.6f), PointF(cx + dir * 5.2f, cy - 4.6f), PointF(cx + dir * 11.8f, cy + 5.6f) }, 0.55f), kLash, 3.0f);
            Stroke(g, Open({ PointF(cx - dir * 11.6f, cy + 5.6f), PointF(cx - dir * 13.6f, cy + 7.8f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx + dir * 12.0f, cy + 5.8f), PointF(cx + dir * 14.0f, cy + 7.6f) }, 0.5f), kLash, 1.7f);
            Stroke(g, Open({ PointF(cx - dir * 8.6f, cy - 1.0f), PointF(cx, cy - 7.4f), PointF(cx + dir * 8.6f, cy - 1.0f) }, 0.5f), C(140, 212, 166, 152), 1.2f);
        } else {
            Stroke(g, Open({ PointF(cx - dir * 12.2f, cy + 1.2f), PointF(cx - dir * 4.4f, cy + 5.6f), PointF(cx + dir * 4.6f, cy + 5.6f), PointF(cx + dir * 12.2f, cy + 1.6f) }, 0.55f), kLash, 2.8f);
            Stroke(g, Open({ PointF(cx + dir * 12.2f, cy + 1.6f), PointF(cx + dir * 14.6f, cy - 0.8f) }, 0.5f), kLash, 1.9f);
            Stroke(g, Open({ PointF(cx + dir * 8.2f, cy + 4.6f), PointF(cx + dir * 10.1f, cy + 7.2f) }, 0.5f), kLash, 1.6f);
            Stroke(g, Open({ PointF(cx - dir * 10.4f, cy - 2.6f), PointF(cx, cy - 4.8f), PointF(cx + dir * 10.4f, cy - 2.6f) }, 0.5f), C(150, 212, 166, 152), 1.2f);
        }
        return;
    }

    // ---------------- 睁眼：眼白
    {
        GraphicsPath white;
        white.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        FillVGrad(g, white, cy - ry, cy + ry, C(255, 252, 250, 250), C(255, 236, 234, 242));
        GraphicsState cs = g.Save();
        g.SetClip(&white);
        // 上眼睑投在眼白上的淡影
        FillEllipseC(g, cx, cy - ry + 1.0f, rx + 2.0f, 4.0f, C(70, 96, 104, 140));
        g.Restore(cs);
        Stroke(g, white, C(190, 104, 96, 150), 1.1f);
    }
    // ---------------- 虹膜
    {
        GraphicsPath clip;
        clip.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&clip);
        const float gx = cx + Sat(p.lookX, -1.0f, 1.0f) * 2.4f + dir * 0.4f;
        const float gy = cy + 0.3f + Sat(p.lookY, -1.0f, 1.0f) * 1.8f;
        const float irx = 11.2f, iry = 13.0f;
        GraphicsPath iris;
        iris.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillVGrad(g, iris, gy - iry, gy + iry, C(255, 56, 66, 108), C(255, 178, 210, 240));
        // 中部中蓝过渡
        FillEllipseC(g, gx, gy + iry * 0.16f, irx * 0.94f, iry * 0.54f, C(120, 96, 132, 182));
        // 中下部亮天蓝带
        FillEllipseC(g, gx, gy + iry * 0.58f, irx * 0.82f, iry * 0.38f, C(180, 170, 208, 242));
        // 顶部深色（眼睑投影，参考图虹膜上半明显偏深）
        FillEllipseC(g, gx, gy - iry * 0.80f, irx * 0.98f, iry * 0.50f, C(110, 36, 42, 76));
        Stroke(g, iris, kIrisRim, 1.5f);
        // 高光（左上大圆 + 右下小点）
        FillEllipseC(g, gx - 5.2f, gy - 5.6f, 4.1f, 3.7f, C(252, 255, 255, 255));
        FillEllipseC(g, gx + 4.8f, gy + 6.6f, 2.1f, 1.7f, C(236, 238, 250, 250));
        g.Restore(cs);
    }
    // ---------------- 上睫毛 + 下睫毛
    {
        GraphicsPath lash;
        AddClosed(lash, {
            PointF(cx - dir * (rx - 0.4f), cy + 0.3f),
            PointF(cx - dir * (rx - 1.0f), cy - ry * 0.52f),
            PointF(cx - dir * 5.6f, cy - ry - 2.1f),
            PointF(cx + dir * 2.6f, cy - ry - 2.7f),
            PointF(cx + dir * (rx - 2.2f), cy - ry * 0.62f),
            PointF(cx + dir * (rx + 4.4f), cy - ry * 0.14f),
            PointF(cx + dir * (rx + 0.4f), cy + 1.8f),
            PointF(cx + dir * (rx - 3.0f), cy - ry * 0.34f),
            PointF(cx + dir * 2.0f, cy - ry + 1.9f),
            PointF(cx - dir * 5.6f, cy - ry + 2.2f),
            PointF(cx - dir * (rx - 2.8f), cy - ry * 0.34f),
            PointF(cx - dir * (rx - 2.2f), cy + 1.0f)
        }, 0.44f);
        FillSolid(g, lash, kLash);
        Stroke(g, Open({
            PointF(cx - dir * (rx - 1.4f), cy - ry * 0.48f),
            PointF(cx - dir * 5.8f, cy - ry - 2.2f),
            PointF(cx + dir * 2.8f, cy - ry - 2.8f),
            PointF(cx + dir * (rx - 2.6f), cy - ry * 0.60f),
            PointF(cx + dir * (rx + 4.2f), cy - ry * 0.16f)
        }, 0.5f), kLash, 3.0f);
        // 下睫毛细线 + 双眼皮
        Stroke(g, Open({ PointF(cx - dir * 8.6f, cy + ry * 0.84f), PointF(cx, cy + ry - 0.1f), PointF(cx + dir * 8.8f, cy + ry * 0.80f) }, 0.5f), C(170, 66, 70, 130), 1.3f);
        Stroke(g, Open({ PointF(cx - dir * 9.6f, cy - ry - 4.2f), PointF(cx, cy - ry - 5.4f), PointF(cx + dir * 9.8f, cy - ry - 3.6f) }, 0.5f), C(150, 176, 144, 110), 1.1f);
    }
}

// ---------------------------------------------------------------- 10. 头部（发箍、脸、五官、鬓发、刘海、蝴蝶结、呆毛）
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    // ---- 0. 呆毛（粗弯叶：自头顶向左上弯出、尖端下勾；根部藏在发箍荷叶边后）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(148.0f, 40.0f);
        g.RotateTransform(hairSway * 4.5f);
        g.TranslateTransform(-148.0f, -40.0f);
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(152.0f, 42.0f), PointF(148.0f, 31.0f), PointF(140.5f, 22.6f), PointF(130.5f, 18.0f),
            PointF(120.0f, 19.0f), PointF(111.5f, 24.4f), PointF(106.5f, 31.6f), PointF(105.0f, 38.0f),
            PointF(109.4f, 34.0f), PointF(114.0f, 28.4f), PointF(120.5f, 24.6f), PointF(128.5f, 23.4f),
            PointF(136.0f, 26.4f), PointF(141.5f, 32.4f), PointF(145.0f, 43.0f)
        }, 0.5f);
        FillVGrad(g, ah, 18.0f, 44.0f, C(255, 92, 109, 158), C(255, 74, 88, 134));
        Stroke(g, Open({ PointF(146, 33), PointF(138.6f, 24.6f), PointF(129, 20.6f), PointF(119, 22) }, 0.5f), C(130, 150, 170, 200), 1.2f);
        Stroke(g, ah, C(160, 38, 48, 86), 1.3f);
        g.Restore(st);
    }

    // ---- 0b. 发箍外圈荷叶褶边（沿外基线排一圈圆瓣：先铺深色剪影再铺白填充，瓣间不留环线，只在瓣谷画折线）
    {
        const int NS = 28;
        auto frillPt = [&](float u) {
            const float deg = 166.0f + u * 208.0f;
            const float rad = deg * kPi / 180.0f;
            return PointF(167.0f + 75.5f * std::cos(rad), 90.0f + 66.5f * std::sin(rad));
        };
        for (int pass = 0; pass < 2; ++pass) {
            for (int i = 0; i <= NS; ++i) {
                const PointF c = frillPt((float)i / (float)NS);
                const float r = 5.6f + (pass == 0 ? 1.1f : 0.0f);
                DrawCircle(g, c.X, c.Y, r, pass == 0 ? kLaceLine : kLaceFill, pass == 0 ? kLaceLine : kLaceFill, 0.0f);
            }
        }
        // 瓣谷处的褶皱折线
        for (int i = 0; i < NS; ++i) {
            const PointF a = frillPt(((float)i + 0.5f) / (float)NS);
            const float dx = a.X - 167.0f, dy = a.Y - 90.0f;
            const float len = std::sqrt(dx * dx + dy * dy);
            const float nx = dx / len, ny = dy / len;
            StrokeStraight(g, a.X + nx * 3.0f, a.Y + ny * 3.0f, a.X + nx * 0.2f, a.Y + ny * 0.2f, C(150, 168, 162, 180), 1.2f);
        }
    }

    // ---- 1. 脸（宽圆小脸：左缘 123.6，右缘 213.6，下巴 y 163.2）
    GraphicsPath face;
    AddClosed(face, {
        PointF(129, 106), PointF(125, 118), PointF(123.6f, 130), PointF(125, 140), PointF(130, 148),
        PointF(138, 155), PointF(149, 160.4f), PointF(159, 163), PointF(169, 163.6f), PointF(179, 163),
        PointF(189, 160.4f), PointF(200, 155), PointF(208, 148), PointF(213.4f, 139), PointF(213.6f, 128),
        PointF(210.6f, 114), PointF(204, 102), PointF(195, 94), PointF(170, 90), PointF(144, 94)
    }, 0.45f);
    FillVGrad(g, face, 92.0f, 164.0f, kSkinTop, kSkinBot);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        FillEllipseC(g, 126.0f, 138.0f, 8.0f, 22.0f, C(44, 238, 196, 182));
        FillEllipseC(g, 212.0f, 138.0f, 8.0f, 22.0f, C(44, 238, 196, 182));
        // 刘海投在额头的阴影
        FillEllipseC(g, 168.0f, 96.0f, 46.0f, 12.0f, C(52, 216, 182, 178));
        FillEllipseC(g, 169.0f, 163.4f, 40.0f, 5.6f, C(36, 234, 190, 176));
        g.Restore(cs);
    }
    Stroke(g, face, kSkinLine, 1.25f);

    // ---- 2. 腮红（柔和大椭圆，位于眼下方脸颊）
    FillEllipseC(g, 133.0f, 146.0f, 12.6f, 7.0f, C(160, 244, 178, 178));
    FillEllipseC(g, 133.0f, 146.0f, 8.2f, 4.6f, C(92, 250, 170, 166));
    FillEllipseC(g, 198.6f, 144.0f, 12.6f, 6.6f, C(160, 244, 178, 178));
    FillEllipseC(g, 198.6f, 144.0f, 8.2f, 4.4f, C(92, 250, 170, 166));
    FillEllipseC(g, 127.4f, 143.0f, 2.6f, 1.4f, C(76, 255, 242, 236));
    FillEllipseC(g, 204.4f, 141.0f, 2.6f, 1.4f, C(76, 255, 242, 236));

    // ---- 3. 眼睛
    DrawEye(g, 143.5f, 133.0f, -1.0f, p);
    DrawEye(g, 191.5f, 131.5f, 1.0f, p);

    // ---- 4. 嘴（张开的圆润 D 形，能看到小舌头；位于鼻下 y≈149）
    {
        const float open = Sat(p.mouth, 0.0f, 1.0f);
        if (p.sleep > 0.5f) {
            DrawEllipse(g, 168.5f, 149.4f, 2.8f, 3.0f, 0.0f, C(255, 200, 150, 142), C(255, 130, 66, 70), 1.2f);
            FillEllipseC(g, 168.5f, 150.8f, 1.7f, 1.2f, C(255, 240, 194, 180));
        } else {
            const float mx = 168.5f, my = 146.5f;
            const float mw = 9.0f + open * 1.0f;
            const float mh = 8.6f + open * 2.2f;
            GraphicsPath mo;
            AddClosed(mo, {
                PointF(mx - mw, my - 3.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.9f),
                PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 3.6f),
                PointF(mx + mw * 0.96f, my + 0.6f), PointF(mx + mw * 0.68f, my + mh * 0.52f),
                PointF(mx + mw * 0.34f, my + mh * 0.86f), PointF(mx, my + mh * 0.94f),
                PointF(mx - mw * 0.34f, my + mh * 0.86f), PointF(mx - mw * 0.68f, my + mh * 0.52f),
                PointF(mx - mw * 0.96f, my + 0.6f)
            }, 0.46f);
            FillVGrad(g, mo, my - 5.0f, my + mh, C(255, 188, 138, 132), C(255, 208, 158, 152));
            Stroke(g, mo, C(200, 150, 96, 94), 1.1f);
            Stroke(g, Open({ PointF(mx - mw, my - 3.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.9f), PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 3.6f) }, 0.5f), C(214, 148, 92, 96), 1.4f);
        }
    }
    // 小鼻点
    FillEllipseC(g, 168.4f, 138.4f, 1.0f, 0.75f, C(96, 206, 156, 144));


    // ---- 5. 两侧贴颊鬓发（顺脸侧垂下，发尖内扣贴在脸颊上）
    auto sideLock = [&](bool right) {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 106.0f);
        g.RotateTransform(hairSway * (right ? 2.2f : 1.8f));
        g.TranslateTransform(-170.0f, -106.0f);
        GraphicsPath lk;
        if (!right) {
            // 贴颊鬓发：上端收在发箍下，外缘顺势垂下，发尖在下端向内勾
            AddClosed(lk, {
                PointF(100, 90), PointF(94, 104), PointF(90.5f, 120), PointF(89, 136), PointF(89, 150),
                PointF(92, 162), PointF(98, 171), PointF(107, 177), PointF(118, 180), PointF(129, 179),
                PointF(137.5f, 174),
                PointF(142, 166), PointF(140, 159), PointF(136, 154), PointF(133, 148), PointF(131, 141),
                PointF(129.6f, 132), PointF(130, 122), PointF(131, 112), PointF(131, 104), PointF(128, 97),
                PointF(120, 92), PointF(110, 91)
            }, 0.44f);
        } else {
            AddClosed(lk, {
                PointF(212, 90), PointF(228, 92), PointF(238, 100), PointF(245, 112), PointF(249, 126),
                PointF(251, 140), PointF(250, 153), PointF(245, 164), PointF(237, 172), PointF(226, 177),
                PointF(214, 178), PointF(203, 175), PointF(194, 169), PointF(185, 162),
                PointF(192, 157), PointF(198, 153), PointF(203, 150), PointF(205.6f, 143),
                PointF(206.4f, 134), PointF(206, 124), PointF(204, 114), PointF(200, 105), PointF(194, 97),
                PointF(188, 92)
            }, 0.44f);
        }
        FillVGrad(g, lk, 90.0f, 180.0f, C(255, 84, 101, 150), C(255, 80, 96, 142));
        GraphicsState cs = g.Save();
        g.SetClip(&lk);
        OverlayBand(g, 156.0f, 182.0f, C(0, 96, 132, 176), C(150, 118, 156, 200));
        if (!right) {
            // 贴脸侧暗面 + 头顶耳鳍下的投影
            Stroke(g, Open({ PointF(131, 104), PointF(130.6f, 120), PointF(130.4f, 136), PointF(133.4f, 148), PointF(139, 158) }, 0.5f), C(90, 54, 68, 110), 5.0f);
            FillEllipseC(g, 100.0f, 100.0f, 13.0f, 9.0f, C(44, 42, 56, 90));
        } else {
            Stroke(g, Open({ PointF(200, 104), PointF(204.6f, 118), PointF(205.4f, 136), PointF(203, 148), PointF(194, 157) }, 0.5f), C(90, 54, 68, 110), 5.0f);
            FillEllipseC(g, 232.0f, 99.0f, 15.0f, 9.0f, C(44, 42, 56, 90));
        }
        g.Restore(cs);
        Stroke(g, lk, C(160, 40, 50, 88), 1.3f);
        if (!right) {
            Stroke(g, Open({ PointF(104, 98), PointF(100, 128), PointF(102, 158), PointF(112, 174) }, 0.5f), Hs(kHairShine, 110), 2.4f);
            Stroke(g, Open({ PointF(112, 96), PointF(108, 124), PointF(111, 152), PointF(122, 170) }, 0.5f), Hs(kHairLine, 110), 1.15f);
            Stroke(g, Open({ PointF(97, 108), PointF(94, 132), PointF(96, 156), PointF(104, 170) }, 0.5f), Hs(kHairLine, 90), 1.0f);
            Stroke(g, Open({ PointF(120, 176), PointF(129, 175.6f), PointF(136, 170.4f) }, 0.5f), C(150, 158, 190, 200), 1.8f);
        } else {
            Stroke(g, Open({ PointF(232, 100), PointF(238, 128), PointF(237, 156), PointF(227, 172) }, 0.5f), Hs(kHairShine, 110), 2.4f);
            Stroke(g, Open({ PointF(221, 96), PointF(227, 124), PointF(225, 152), PointF(214, 168) }, 0.5f), Hs(kHairLine, 110), 1.15f);
            Stroke(g, Open({ PointF(241, 108), PointF(246, 132), PointF(244, 156), PointF(236, 168) }, 0.5f), Hs(kHairLine, 90), 1.0f);
            Stroke(g, Open({ PointF(218, 174), PointF(206, 173.6f), PointF(195, 167) }, 0.5f), C(150, 158, 190, 200), 1.8f);
        }
        g.Restore(st);
    };

    // ---- 6. 刘海（头顶整片：中央一缕垂到两眼之间，左右各一处额头缺口；两侧鬓发随后压在它上面）
    {
        GraphicsPath bg;
        AddClosed(bg, {
            // 头顶外框（上缘藏进发箍；左侧贴太阳穴顺下）
            PointF(96, 104), PointF(97.4f, 93), PointF(104, 78), PointF(116, 62), PointF(132, 49.4f),
            PointF(148, 40.2f), PointF(166, 36.2f), PointF(184, 38.8f), PointF(200, 46), PointF(214, 58),
            PointF(224, 70), PointF(230, 82), PointF(233.6f, 92),
            // 右侧刘海：顺右鬓角垂下，底缘盖到右眼外上方（大半被右鬓发压住）
            PointF(237, 100), PointF(235.6f, 110), PointF(232, 118), PointF(226, 123.4f), PointF(218, 125.6f),
            PointF(210, 124.6f), PointF(203.6f, 119.6f), PointF(198, 112), PointF(193, 104), PointF(188.4f, 97.4f),
            PointF(184, 92.6f),
            // 右缺口顶点 → 中央发缕右缘
            PointF(181, 98), PointF(179.6f, 105), PointF(179, 112), PointF(179.4f, 119), PointF(178, 124),
            PointF(175, 127), PointF(170, 128.4f), PointF(165, 128), PointF(160, 128.4f), PointF(155, 127),
            PointF(151.4f, 123.4f), PointF(148.4f, 118), PointF(146, 112), PointF(143.4f, 106), PointF(140.4f, 101),
            PointF(137.4f, 98),
            // 左缺口顶点 → 左侧刘海底缘（顺着左鬓发内缘向下，随后被鬓发盖住）
            PointF(135, 102), PointF(133, 107), PointF(131.4f, 112), PointF(130.4f, 118), PointF(130, 124),
            PointF(129.4f, 130), PointF(126, 132), PointF(118, 130), PointF(108, 124), PointF(100, 116)
        }, 0.30f);
        FillVGrad(g, bg, 32.0f, 128.0f, C(255, 84, 101, 149), C(255, 88, 107, 156));
        GraphicsState cs = g.Save();
        g.SetClip(&bg);

        // ---- 发缝（偏右上，一道略斜的软缝把头顶分成左右两大片）
        Stroke(g, Open({ PointF(184, 92.6f), PointF(186.0f, 84.0f), PointF(189.4f, 75.0f), PointF(194, 66.4f), PointF(198.6f, 60.0f) }, 0.5f), C(96, 38, 46, 50), 3.2f);
        Stroke(g, Open({ PointF(184.2f, 92.6f), PointF(186.2f, 84.0f), PointF(189.6f, 75.0f), PointF(194.2f, 66.4f), PointF(198.8f, 60.0f) }, 0.5f), C(150, 34, 42, 46), 1.3f);
        // ---- 两片柔和的受光亮斑（左上、右上）
        FillEllipseC(g, 132.0f, 74.0f, 26.0f, 10.0f, C(52, 116, 140, 190));
        FillEllipseC(g, 132.0f, 73.0f, 17.0f, 5.6f, C(58, 142, 168, 212));
        FillEllipseC(g, 192.0f, 70.0f, 24.0f, 9.0f, C(52, 116, 140, 190));
        FillEllipseC(g, 192.0f, 69.0f, 16.0f, 5.0f, C(58, 142, 168, 212));
        // ---- 头顶/右侧暗面（体积）
        FillEllipseC(g, 226.0f, 90.0f, 12.0f, 26.0f, C(50, 46, 64, 110));
        FillEllipseC(g, 101.0f, 98.0f, 7.4f, 14.0f, C(46, 48, 66, 96));
        // ---- 中央发缕下半的浅色晕（参考 #7E89AC：越靠近发尖越浅）
        FillEllipseC(g, 162.0f, 116.0f, 15.0f, 12.0f, C(140, 126, 138, 172));
        FillEllipseC(g, 163.0f, 121.0f, 11.0f, 7.0f, C(130, 134, 146, 180));
        // ---- 中央发缕下缘的浅色带（参考 #7E89AC）+ 底缘内侧暗边
        Stroke(g, Open({
            PointF(181, 98), PointF(179.6f, 105), PointF(179, 112), PointF(179.4f, 119), PointF(178, 124),
            PointF(175, 127), PointF(170, 128.4f), PointF(165, 128), PointF(160, 128.4f), PointF(155, 127),
            PointF(151.4f, 123.4f), PointF(148.4f, 118), PointF(146, 112), PointF(143.4f, 106), PointF(140.4f, 101)
        }, 0.30f), C(110, 126, 138, 150), 3.4f);
        Stroke(g, Open({
            PointF(180, 100), PointF(178.6f, 108), PointF(178, 116), PointF(177, 123),
            PointF(172, 127), PointF(165, 127.4f), PointF(158, 127), PointF(152.6f, 122),
            PointF(149, 115), PointF(146.4f, 108), PointF(143.6f, 102)
        }, 0.30f), C(130, 150, 160, 190), 1.8f);
        // ---- 两处缺口边缘的暗边（让刘海有厚度）
        Stroke(g, Open({ PointF(137.4f, 98), PointF(135, 102), PointF(133, 107), PointF(131.4f, 112), PointF(130.4f, 118), PointF(130, 124) }, 0.30f), C(70, 40, 52, 90), 3.0f);
        Stroke(g, Open({ PointF(184, 92.6f), PointF(188.4f, 97.4f), PointF(193, 104), PointF(198, 112), PointF(203.6f, 119.6f) }, 0.30f), C(70, 40, 52, 90), 3.0f);
        g.Restore(cs);

        // ---- 外轮廓
        Stroke(g, bg, C(176, 40, 50, 88), 1.3f);

        // ---- 发流丝线（自头顶向两侧/向下散开，弧度贴合头型）
        Stroke(g, Open({ PointF(183, 88), PointF(172, 76), PointF(156, 66), PointF(138, 62), PointF(120, 70), PointF(108, 84) }, 0.5f), Hs(kHairLine, 100), 1.1f);
        Stroke(g, Open({ PointF(184, 88), PointF(170, 84), PointF(154, 88), PointF(140, 98), PointF(132, 110) }, 0.5f), Hs(kHairLine, 96), 1.05f);
        Stroke(g, Open({ PointF(184, 90), PointF(174, 94), PointF(166, 104), PointF(162, 116), PointF(160, 126) }, 0.5f), Hs(kHairLine, 104), 1.1f);
        Stroke(g, Open({ PointF(183, 90), PointF(176, 100), PointF(172, 112), PointF(170, 124) }, 0.5f), Hs(kHairLine, 104), 1.1f);
        Stroke(g, Open({ PointF(185, 88), PointF(196, 80), PointF(210, 76), PointF(224, 84), PointF(232, 100) }, 0.5f), Hs(kHairLine, 100), 1.1f);
        Stroke(g, Open({ PointF(186, 90), PointF(196, 96), PointF(204, 108), PointF(208, 120) }, 0.5f), Hs(kHairLine, 96), 1.05f);
        Stroke(g, Open({ PointF(160, 44), PointF(146, 48), PointF(132, 58), PointF(120, 72) }, 0.5f), Hs(kHairLine, 90), 1.0f);
        Stroke(g, Open({ PointF(190, 46), PointF(204, 54), PointF(218, 66), PointF(226, 82) }, 0.5f), Hs(kHairLine, 90), 1.0f);
        // ---- 发丝高光（细而柔的亮线，顺着头顶弧面）
        Stroke(g, Open({ PointF(150, 70), PointF(140, 72), PointF(128, 78), PointF(118, 88) }, 0.5f), C(80, 150, 176, 190), 1.4f);
        Stroke(g, Open({ PointF(196, 66), PointF(206, 70), PointF(216, 78), PointF(222, 90) }, 0.5f), C(80, 150, 176, 190), 1.4f);
    }

    // ---- 6b. 两侧鬓发压在刘海之上（发尖内扣、发尾泛青）
    sideLock(false);
    sideLock(true);

    // ---- 7. 发箍前带（月牙形白缎带：外缘接荷叶褶边，内缘压在发顶上，带内缘灰蓝细线）
    {
        auto ellPt = [&](float deg, float cx, float cy, float rx, float ry) {
            const float rad = deg * kPi / 180.0f;
            return PointF(cx + rx * std::cos(rad), cy + ry * std::sin(rad));
        };
        const float a0 = 166.0f, a1 = 374.0f;
        const int N = 40;
        std::vector<PointF> outer, inner, all;
        for (int i = 0; i <= N; ++i) {
            const float deg = a0 + (a1 - a0) * (float)i / (float)N;
            outer.push_back(ellPt(deg, 167.0f, 90.0f, 75.0f, 66.0f));
            inner.push_back(ellPt(deg, 167.0f, 88.0f, 70.0f, 48.0f));
        }
        for (int i = 0; i <= N; ++i) all.push_back(outer[i]);
        for (int i = N; i >= 0; --i) all.push_back(inner[i]);
        GraphicsPath band;
        band.AddCurve(all.data(), (INT)all.size(), 0.5f);
        band.CloseFigure();
        FillVGrad(g, band, 24.0f, 104.0f, C(255, 252, 249, 246), C(255, 232, 228, 236));
        // 带面柔和的褶皱（径向短线）
        for (int i = 2; i < N - 1; i += 3) {
            StrokeStraight(g, Lerp(inner[i].X, outer[i].X, 0.20f), Lerp(inner[i].Y, outer[i].Y, 0.20f),
                           Lerp(inner[i].X, outer[i].X, 0.60f), Lerp(inner[i].Y, outer[i].Y, 0.60f),
                           C(90, 196, 190, 206), 1.0f);
        }
        // 内缘灰蓝细线 + 外缘描边
        GraphicsPath innerLine;
        innerLine.AddCurve(inner.data(), N + 1, 0.5f);
        Stroke(g, innerLine, C(170, 150, 160, 196), 1.5f);
        GraphicsPath outerLine;
        outerLine.AddCurve(outer.data(), N + 1, 0.5f);
        Stroke(g, outerLine, C(200, 150, 146, 160), 1.4f);
    }

    // ---- 8. 右侧浅蓝蝴蝶结（戴在发箍右端、耳鳍根部上方）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(245.6f, 93.6f);
        g.RotateTransform(-10.0f + hairSway * 2.2f);
        // 飘带（结下两小段）
        GraphicsPath t1, t2;
        AddClosed(t1, { PointF(-2.6f, 2.2f), PointF(-6.8f, 11.2f), PointF(-2.8f, 9.8f), PointF(-1.2f, 12.4f), PointF(0.6f, 3.0f) }, 0.4f);
        AddClosed(t2, { PointF(1.8f, 2.4f), PointF(6.6f, 10.2f), PointF(2.8f, 9.4f), PointF(1.6f, 12.2f), PointF(-0.4f, 3.2f) }, 0.4f);
        FillVGrad(g, t1, 2.0f, 12.6f, kBowTop, kBowBot); Stroke(g, t1, kBowLine, 1.1f);
        FillVGrad(g, t2, 2.0f, 12.6f, kBowTop, kBowBot); Stroke(g, t2, kBowLine, 1.1f);
        // 左右环
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.2f, -1.2f), PointF(-5.8f, -9.4f), PointF(-10.4f, -8.6f), PointF(-12.2f, -3.2f), PointF(-10.2f, 3.4f), PointF(-5.2f, 5.2f), PointF(-1.4f, 2.4f) }, 0.5f);
        AddClosed(l2, { PointF(1.2f, -1.2f), PointF(5.8f, -9.2f), PointF(10.6f, -8.2f), PointF(12.2f, -2.6f), PointF(10.0f, 3.8f), PointF(5.0f, 5.4f), PointF(1.4f, 2.4f) }, 0.5f);
        FillVGrad(g, l1, -10.0f, 6.0f, kBowTop, kBowBot);
        FillVGrad(g, l2, -10.0f, 6.0f, kBowTop, kBowBot);
        Stroke(g, l1, kBowLine, 1.3f);
        Stroke(g, l2, kBowLine, 1.3f);
        Stroke(g, Open({ PointF(-2.4f, 0.6f), PointF(-8.6f, -3.6f) }, 0.5f), kBowLine, 0.9f);
        Stroke(g, Open({ PointF(2.4f, 0.6f), PointF(8.8f, -3.8f) }, 0.5f), kBowLine, 0.9f);
        FillEllipseC(g, -7.8f, -4.6f, 2.6f, 1.7f, C(105, 206, 226, 244));
        FillEllipseC(g, 8.0f, -4.8f, 2.6f, 1.7f, C(105, 206, 226, 244));
        // 结心
        DrawEllipse(g, 0.0f, 1.0f, 4.0f, 4.2f, 4.0f, C(255, 140, 180, 216), kBowLine, 1.3f);
        FillEllipseC(g, -1.2f, -0.4f, 1.5f, 1.3f, C(195, 255, 255, 255));
        g.Restore(st);
    }

}

// ---------------------------------------------------------------- 11. 鲸鳍耳（贴鬓宽根：深蓝翼片 + 下缘浅灰紫扇贝腹褶）
inline void DrawFins(Graphics& g, float finWig) {
    // ---- 右耳鳍：根部 (232,104..146) → 鳍尖 (279.5,127.5)，浅腹褶垂在翼下
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(238.0f, 116.0f);
        g.RotateTransform(finWig * 6.0f);
        g.TranslateTransform(-238.0f, -116.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(238, 104), PointF(254, 107), PointF(270, 114), PointF(284, 124), PointF(296, 136), PointF(303, 147),
            PointF(292, 151), PointF(280, 153), PointF(266, 155), PointF(252, 156), PointF(240, 154),
            PointF(236, 140), PointF(235, 120)
        }, 0.44f);
        FillVGrad(g, fin, 104.0f, 156.0f, kFinTop, kFinBot);
        Stroke(g, fin, kFinLine, 1.7f);
        // 浅腹褶（沿下缘扇贝形，略超出翼缘）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(243, 146), PointF(256, 143), PointF(270, 141), PointF(284, 140), PointF(296, 141), PointF(302.4f, 146.6f),
            PointF(296, 152), PointF(284, 154), PointF(270, 155.4f), PointF(256, 156), PointF(243, 155)
        }, 0.40f);
        FillVGrad(g, belly, 140.0f, 156.0f, kFinBelly, C(255, 134, 136, 168));
        Stroke(g, belly, C(232, 112, 114, 146), 1.1f);
        Stroke(g, Open({ PointF(246, 149), PointF(262, 146), PointF(280, 145), PointF(296, 146) }, 0.5f), C(110, 96, 118, 170), 1.0f);
        Stroke(g, Open({ PointF(240, 110), PointF(258, 115), PointF(276, 124), PointF(292, 136) }, 0.5f), C(150, 160, 176, 206), 2.2f);
        Stroke(g, Open({ PointF(246, 128), PointF(262, 132), PointF(278, 138) }, 0.5f), C(120, 120, 140, 176), 1.4f);
        g.Restore(st);
    }
    // ---- 左耳鳍：根部 (94,112..148) → 鳍尖 (65.5,138.5)，浅腹褶沿下缘
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(96.0f, 118.0f);
        g.RotateTransform(-finWig * 6.0f);
        g.TranslateTransform(-96.0f, -118.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(99, 114), PointF(88, 118), PointF(77, 126), PointF(68, 136), PointF(61, 147),
            PointF(70, 151), PointF(81, 154), PointF(91, 156), PointF(98.6f, 153), PointF(98.4f, 134),
            PointF(98.8f, 120)
        }, 0.44f);
        FillVGrad(g, fin, 112.0f, 157.0f, kFinTop, kFinBot);
        Stroke(g, fin, kFinLine, 1.7f);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(63, 145), PointF(70, 147.6f), PointF(79, 150), PointF(88, 152.6f), PointF(96.6f, 154.4f),
            PointF(97.4f, 150), PointF(88, 148), PointF(79, 145), PointF(70, 141.6f), PointF(62.6f, 142.4f)
        }, 0.40f);
        FillVGrad(g, belly, 140.0f, 156.0f, C(255, 152, 154, 186), C(255, 132, 134, 166));
        Stroke(g, belly, C(232, 112, 114, 146), 1.1f);
        Stroke(g, Open({ PointF(95, 148), PointF(82, 145), PointF(68, 142) }, 0.5f), C(110, 96, 118, 168), 1.0f);
        Stroke(g, Open({ PointF(94, 119), PointF(82, 124), PointF(70, 134) }, 0.5f), C(150, 160, 176, 206), 2.2f);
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

    // ---- 1. 鲸尾（在裙后、头发后）
    DrawTail(g, tailWag);

    // ---- 2. 后发（两侧长卷发，发梢压在尾巴前面；跟着头和呼吸轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 110.0f);
        g.RotateTransform(p.headTilt * 0.35f);
        g.TranslateTransform(-170.0f, -110.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 3. 双腿白袜 + 玛丽珍鞋（裙下只露一小截）
    DrawLeg(g, 160.0f, false);
    DrawLeg(g, 194.0f, true);

    // ---- 4. 身体（呼吸时腰腹轻微鼓起）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 232.0f);
        g.ScaleTransform(1.0f + 0.010f * br * amp, 1.0f + 0.007f * br * amp);
        g.TranslateTransform(-170.0f, -232.0f + bodyDy * 0.35f);
        DrawSkirt(g);
        DrawApron(g);
        DrawBodice(g);
        DrawArms(g, p, arm);
        DrawCollar(g);
        g.Restore(st);
    }

    // ---- 5. 鲸鳍耳（从两鬓发际伸出，压在侧发之上）
    DrawFins(g, finWig);

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 165.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-170.0f, -165.0f + bodyDy);
        DrawHead(g, p, hairSway);
        g.Restore(st);
    }

    // ---- 7. 睡着时飘出的 Zzz
    if (p.sleep > 0.5f) {
        for (int i = 0; i < 2; ++i) {
            const float ph = std::fmod(t * 0.45f + (float)i * 0.5f, 1.0f);
            const float a = std::sin(kPi * ph) * 0.75f;
            if (a <= 0.05f) continue;
            const float zx = 252.0f + ph * 14.0f + (float)i * 6.0f;
            const float zy = 70.0f - ph * 22.0f - (float)i * 4.0f;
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
