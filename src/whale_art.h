// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
//
// 坐标体系：把原版角色截图整幅等比缩放后与 340x310 画布逐像素对齐量测（脚底 y 297、
// 发箍顶 y 22、发顶 y 44、眼中心 (137.5/195, 131.5)、下巴 y 175、领结 y 178、
// 束腰 y 202..212、围裙 y 209..258、裙摆 y 274、衬裙荷叶边到 y 281、鞋 y 279..296），
// 两侧耳鳍为宽根大翼形（左尖 (57,145)、右尖 (291,135)），后发两侧为大 S 卷发束。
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

// ================================================================ 配色（取自对齐后的原版截图取样）
static const Color kHairTop    = C(255, 74, 90, 138);
static const Color kHairMid    = C(255, 86, 106, 156);
static const Color kHairLow    = C(255, 108, 142, 188);
static const Color kHairTip    = C(255, 134, 176, 216);
static const Color kHairDeep   = C(255, 58, 72, 114);
static const Color kHairLine   = C(196, 40, 52, 94);
static const Color kHairShine  = C(165, 142, 172, 216);
static const Color kSkinTop    = C(255, 253, 233, 225);
static const Color kSkinBot    = C(255, 247, 217, 205);
static const Color kSkinLine   = C(200, 198, 148, 134);
static const Color kBlush      = C(100, 247, 162, 154);
static const Color kDressTop   = C(255, 60, 68, 102);
static const Color kDressMid   = C(255, 48, 54, 84);
static const Color kDressDark  = C(255, 36, 40, 66);
static const Color kDressLine  = C(215, 26, 29, 52);
static const Color kApronTop   = C(255, 251, 248, 247);
static const Color kApronBot   = C(255, 233, 228, 232);
static const Color kLaceFill   = C(255, 250, 246, 246);
static const Color kLaceLine   = C(205, 192, 188, 204);
static const Color kApronLine  = C(185, 183, 177, 192);
static const Color kGold       = C(235, 190, 162, 122);
static const Color kGoldLight  = C(255, 224, 202, 168);
static const Color kGoldDark   = C(220, 116, 98, 72);
static const Color kBowTop     = C(255, 158, 194, 230);
static const Color kBowBot     = C(255, 100, 142, 190);
static const Color kBowLine    = C(220, 52, 88, 136);
static const Color kFinTop     = C(255, 80, 86, 124);
static const Color kFinBot     = C(255, 50, 54, 86);
static const Color kFinBelly   = C(250, 186, 184, 214);
static const Color kFinBellySh = C(236, 146, 144, 178);
static const Color kFinLine    = C(228, 24, 28, 52);
static const Color kTailTop    = C(255, 80, 90, 132);
static const Color kTailBot    = C(255, 50, 56, 88);
static const Color kTailBelly  = C(236, 140, 144, 176);
static const Color kTailLine   = C(222, 24, 28, 52);
static const Color kShoe       = C(255, 60, 64, 98);
static const Color kShoeDark   = C(255, 38, 41, 66);
static const Color kShoeLine   = C(235, 22, 24, 42);
static const Color kLash       = C(255, 56, 42, 44);
static const Color kIrisRim    = C(255, 40, 48, 82);
static const Color kWhaleInk   = C(255, 88, 118, 170);
static const Color kWhaleInkD  = C(255, 58, 84, 136);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 1. 后发（两侧大 S 卷长发束：上段灰蓝、下段渐青）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 120.0f ? 0.0f : (y - 120.0f) / 130.0f;
        return x + sway * w * w * 8.0f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };
    GraphicsPath hair;
    AddClosed(hair, {
        P(170, 46), P(190, 48), P(208, 58), P(224, 74), P(236, 96), P(242, 118),
        P(246, 142), P(257, 152), P(270, 164), P(282, 178), P(274, 187), P(284, 198),
        P(281, 208), P(287, 218), P(278, 228), P(268, 238), P(264, 248), P(252, 254),
        P(240, 250), P(228, 258), P(214, 260), P(200, 256), P(188, 262), P(174, 260),
        P(160, 262), P(146, 258), P(132, 260), P(118, 256), P(104, 252), P(92, 252),
        P(82, 246), P(70, 250), P(58, 244), P(50, 234), P(44, 224), P(52, 214),
        P(42, 206), P(48, 196), P(58, 190), P(54, 180), P(62, 172), P(74, 166), P(86, 158),
        P(92, 146), P(94, 132), P(98, 110), P(106, 90), P(120, 70), P(140, 54), P(156, 48)
    }, 0.50f);
    FillVGrad(g, hair, 60.0f, 250.0f, kHairTop, C(255, 92, 120, 164));

    GraphicsState cs = g.Save();
    g.SetClip(&hair);
    // 下段青色渐变（发尾泛青蓝，只在下半段）
    OverlayBand(g, 190.0f, 262.0f, C(0, 100, 134, 180), C(130, 126, 166, 208));
    // 身体后面的内层暗部（把两侧头发分层）
    {
        GraphicsPath dk;
        AddClosed(dk, {
            P(130, 100), P(126, 150), P(130, 200), P(138, 258), P(206, 258), P(212, 200),
            P(214, 150), P(208, 100)
        }, 0.5f);
        FillSolid(g, dk, C(64, 54, 64, 106));
    }
    // ---- 发束分簇：宽软高光带（卷发的亮面）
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
    // 左：四绺 S 形发卷 —— 每绺先画较亮的发束体，再压深色分界与青色亮丝
    clump({ PointF(102, 146), PointF(84, 162), PointF(68, 172), PointF(58, 184) }, 0.5f, 13.0f, C(120, 98, 118, 164));
    clump({ PointF(70, 186), PointF(56, 200), PointF(46, 212), PointF(44, 226) }, 0.5f, 15.0f, C(130, 112, 146, 190));
    clump({ PointF(84, 200), PointF(76, 216), PointF(72, 234), PointF(74, 248) }, 0.5f, 15.0f, C(140, 122, 162, 204));
    clump({ PointF(84, 244), PointF(98, 250), PointF(112, 255) }, 0.5f, 11.0f, C(150, 138, 180, 220));
    // 右：四绺 S 形发卷
    clump({ PointF(238, 148), PointF(254, 162), PointF(268, 174), PointF(276, 188) }, 0.5f, 13.0f, C(120, 98, 118, 164));
    clump({ PointF(262, 190), PointF(276, 202), PointF(280, 216), PointF(274, 228) }, 0.5f, 15.0f, C(130, 112, 146, 190));
    clump({ PointF(244, 208), PointF(254, 224), PointF(256, 240), PointF(250, 250) }, 0.5f, 15.0f, C(140, 122, 162, 204));
    clump({ PointF(250, 246), PointF(238, 252), PointF(224, 257) }, 0.5f, 11.0f, C(150, 138, 180, 220));
    // ---- 发卷分界线（深靛蓝，较粗，把发束一绺绺分开）
    Stroke(g, Open({ P(96, 150), P(78, 170), P(68, 184), P(60, 198) }, 0.5f), C(150, 38, 50, 92), 2.1f);
    Stroke(g, Open({ P(78, 198), P(62, 214), P(56, 232), P(60, 246) }, 0.5f), C(155, 38, 50, 92), 2.1f);
    Stroke(g, Open({ P(94, 196), P(86, 222), P(86, 244), P(90, 253) }, 0.5f), C(150, 38, 50, 92), 1.9f);
    Stroke(g, Open({ P(86, 160), P(66, 176), P(52, 190), P(44, 206) }, 0.5f), C(120, 40, 52, 94), 1.6f);
    Stroke(g, Open({ P(244, 158), P(262, 174), P(274, 188), P(282, 200) }, 0.5f), C(150, 38, 50, 92), 2.1f);
    Stroke(g, Open({ P(252, 196), P(266, 212), P(270, 228), P(262, 242) }, 0.5f), C(155, 38, 50, 92), 2.1f);
    Stroke(g, Open({ P(232, 204), P(240, 226), P(242, 246), P(240, 253) }, 0.5f), C(150, 38, 50, 92), 1.9f);
    Stroke(g, Open({ P(262, 168), P(280, 186), P(283, 206) }, 0.5f), C(120, 40, 52, 94), 1.6f);
    // ---- 青色亮丝（每绺发卷的受光脊线，细而亮）
    Stroke(g, Open({ P(100, 154), P(84, 170), P(70, 181) }, 0.5f), C(165, 128, 164, 200), 2.2f);
    Stroke(g, Open({ P(61, 202), P(51, 214), P(49, 226) }, 0.5f), C(170, 138, 178, 214), 2.2f);
    Stroke(g, Open({ P(79, 216), P(73, 234), P(75, 246) }, 0.5f), C(180, 150, 190, 222), 2.2f);
    Stroke(g, Open({ P(60, 238), P(74, 248), P(96, 251) }, 0.5f), C(180, 160, 200, 230), 2.2f);
    Stroke(g, Open({ P(240, 156), P(256, 170), P(272, 186) }, 0.5f), C(165, 128, 164, 200), 2.2f);
    Stroke(g, Open({ P(268, 196), P(277, 208), P(277, 220) }, 0.5f), C(170, 138, 178, 214), 2.2f);
    Stroke(g, Open({ P(248, 214), P(254, 230), P(250, 244) }, 0.5f), C(180, 150, 190, 222), 2.2f);
    Stroke(g, Open({ P(252, 247), P(238, 253), P(224, 257) }, 0.5f), C(180, 160, 200, 230), 2.2f);
    g.Restore(cs);
    // 外轮廓（细而柔）
    Stroke(g, hair, C(150, 44, 54, 96), 1.3f);
}

// ---------------------------------------------------------------- 2. 鲸鳍耳（宽根大翼形：背深蓝、腹浅灰紫褶边）
inline void DrawFins(Graphics& g, float finWig) {
    // ---- 右耳鳍：鳍根 (240,104..128) → 鳍尖 (291,135)
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(242.0f, 118.0f);
        g.RotateTransform(2.0f + finWig * 7.0f);
        g.TranslateTransform(-242.0f, -118.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(238, 100), PointF(254, 105), PointF(272, 114), PointF(287, 127),
            PointF(293, 135), PointF(286, 141), PointF(270, 144), PointF(253, 140), PointF(238, 132)
        }, 0.5f);
        FillVGrad(g, fin, 100.0f, 144.0f, C(255, 88, 94, 134), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        // 腹部浅色褶边（下半大面积浅灰紫 + 扇贝缺口）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(242, 118), PointF(258, 124), PointF(276, 132), PointF(291, 136),
            PointF(289, 144), PointF(280, 141), PointF(274, 146), PointF(264, 141),
            PointF(256, 145), PointF(248, 139), PointF(242, 133)
        }, 0.40f);
        FillVGrad(g, belly, 118.0f, 146.0f, C(255, 200, 198, 224), C(255, 140, 138, 176));
        Stroke(g, Open({ PointF(246, 124), PointF(262, 131), PointF(282, 137) }, 0.5f), C(110, 100, 124, 180), 1.1f);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.6f);
        Stroke(g, Open({ PointF(248, 107), PointF(266, 116), PointF(286, 131) }, 0.5f), C(140, 152, 194, 165), 1.9f);
        g.Restore(st);
    }
    // ---- 左耳鳍：鳍根 (100,102..128) → 鳍尖 (57,145)
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(98.0f, 118.0f);
        g.RotateTransform(-2.0f - finWig * 7.0f);
        g.TranslateTransform(-98.0f, -118.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(102, 102), PointF(88, 110), PointF(70, 124), PointF(59, 138),
            PointF(55, 146), PointF(63, 151), PointF(80, 153), PointF(96, 148), PointF(104, 132)
        }, 0.5f);
        FillVGrad(g, fin, 102.0f, 153.0f, C(255, 88, 94, 134), kFinBot);
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(100, 120), PointF(86, 128), PointF(72, 136), PointF(57, 144),
            PointF(62, 152), PointF(72, 148), PointF(80, 154), PointF(88, 149),
            PointF(96, 153), PointF(102, 142)
        }, 0.40f);
        FillVGrad(g, belly, 120.0f, 154.0f, C(255, 200, 198, 224), C(255, 140, 138, 176));
        Stroke(g, Open({ PointF(96, 130), PointF(80, 139), PointF(62, 146) }, 0.5f), C(110, 100, 124, 180), 1.1f);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.6f);
        Stroke(g, Open({ PointF(94, 109), PointF(76, 120), PointF(60, 136) }, 0.5f), C(140, 152, 194, 165), 1.9f);
        g.Restore(st);
    }
}

// ---------------------------------------------------------------- 3. 鲸尾（从裙后向右后方翘起的大尾鳍）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(228.0f, 258.0f);
    g.RotateTransform(wag * 5.0f);
    g.TranslateTransform(-228.0f, -258.0f);
    GraphicsPath tl;
    AddClosed(tl, {
        PointF(222, 264), PointF(230, 254), PointF(250, 240), PointF(270, 226), PointF(283, 213),
        PointF(287, 200), PointF(293, 188), PointF(301, 179), PointF(309, 176), PointF(312, 183),
        PointF(308, 195), PointF(299, 204), PointF(292, 208), PointF(299, 213), PointF(304, 222),
        PointF(301, 230), PointF(290, 229), PointF(282, 224), PointF(287, 228), PointF(271, 242),
        PointF(252, 256), PointF(232, 272), PointF(224, 276)
    }, 0.48f);
    FillVGrad(g, tl, 176.0f, 276.0f, kTailTop, kTailBot);
    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    // 浅灰紫腹带（沿尾身下缘 + 尾鳍下叶）
    Stroke(g, Open({ PointF(222, 270), PointF(250, 252), PointF(270, 238), PointF(286, 224), PointF(292, 214) }, 0.5f), kTailBelly, 4.6f);
    Stroke(g, Open({ PointF(288, 210), PointF(298, 216), PointF(302, 224), PointF(296, 227) }, 0.5f), kTailBelly, 3.8f);
    Stroke(g, Open({ PointF(236, 252), PointF(256, 238), PointF(276, 224), PointF(288, 210) }, 0.5f), C(56, 112, 142, 120), 2.4f);
    g.Restore(cs);
    Stroke(g, tl, kTailLine, 1.5f);
    Stroke(g, Open({ PointF(298, 186), PointF(306, 181) }, 0.5f), C(130, 148, 184, 180), 2.2f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 4. 腿：白袜 + 深蓝玛丽珍鞋（裙下只露一小截）
inline void DrawLeg(Graphics& g, float cx, bool right) {
    // 鞋口露出的白袜
    FillEllipseC(g, cx, 280.5f, 8.6f, 3.6f, C(255, 250, 248, 249));
    // 深蓝玛丽珍鞋（鞋口 y 279 → 鞋底 y 296）
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 8.6f, 288.0f), PointF(cx - 8.8f, 282.4f), PointF(cx - 5.0f, 278.8f),
            PointF(cx + 5.0f, 278.8f), PointF(cx + 8.8f, 282.4f), PointF(cx + 8.6f, 288.0f),
            PointF(cx + 9.6f, 292.0f), PointF(cx + 6.6f, 296.2f), PointF(cx - 6.6f, 296.2f),
            PointF(cx - 9.6f, 292.0f)
        }, 0.45f);
        FillVGrad(g, shoe, 279.0f, 297.0f, C(255, 76, 82, 118), kShoeDark);
        Stroke(g, shoe, kShoeLine, 1.4f);
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        // 鞋口白袜露出的亮面
        FillEllipseC(g, cx, 288.6f, 5.0f, 2.9f, C(255, 222, 220, 234));
        FillEllipseC(g, cx - 0.6f, 287.8f, 3.4f, 1.6f, C(200, 244, 242, 250));
        // 鞋头高光
        FillEllipseC(g, cx - 2.6f, 292.8f, 3.2f, 1.5f, C(90, 152, 176, 222));
        g.Restore(cs);
        // 鞋带（横跨鞋口）
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 9.2f, 284.6f), PointF(cx, 286.4f), PointF(cx + 9.2f, 284.6f),
            PointF(cx + 9.0f, 287.2f), PointF(cx, 288.8f), PointF(cx - 9.0f, 287.2f)
        }, 0.4f);
        FillSolid(g, strap, kShoe);
        Stroke(g, strap, kShoeLine, 1.0f);
        // 金色小圆扣
        DrawCircle(g, cx + (right ? -6.2f : 6.2f), 286.6f, 1.7f, kGold, kGoldDark, 0.8f);
    }
}

// ---------------------------------------------------------------- 5. 裙子（白色衬裙荷叶边 + 深蓝钟形裙 + 金色蝴蝶结/花纹）
inline void DrawSkirt(Graphics& g) {
    // ---- 白色衬裙荷叶边（连续白底 + 一圈菊花瓣状褶边）
    {
        const float ecx = 171.0f, ecy = 268.5f, erx = 62.5f, ery = 5.0f;
        GraphicsPath base;
        base.AddEllipse(ecx - 61.5f, ecy - 14.0f, 123.0f, 25.0f);
        FillSolid(g, base, kLaceFill);
        Stroke(g, base, kLaceLine, 1.0f);
        const int N = 17;
        for (int i = 0; i < N; ++i) {
            const float deg = 180.0f + ((float)i + 0.5f) * (180.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            const float x = ecx + erx * std::cos(rad), y = ecy + ery * std::sin(rad);
            DrawCircle(g, x, y + 1.4f, 7.0f, C(255, 236, 231, 240), C(190, 178, 174, 194), 0.95f);
        }
        for (int i = 0; i < N; ++i) {
            const float deg = 180.0f + ((float)i + 0.5f) * (180.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            const float x = ecx + erx * std::cos(rad), y = ecy + ery * std::sin(rad);
            DrawCircle(g, x, y, 7.0f, kLaceFill, kLaceLine, 1.0f);
            FillEllipseC(g, x, y + 3.0f, 4.4f, 2.0f, C(44, 204, 198, 210));
            StrokeStraight(g, x + 1.2f, y + 1.8f, x + 2.4f, y + 5.4f, C(66, 188, 182, 198), 0.95f);
        }
    }
    // ---- 深蓝钟形裙身
    GraphicsPath skirt;
    AddClosed(skirt, {
        PointF(141, 210), PointF(132, 220), PointF(120, 232), PointF(110, 244), PointF(104, 256),
        PointF(108, 264), PointF(122, 270), PointF(140, 274.2f), PointF(156, 275.6f), PointF(172, 275.8f),
        PointF(188, 275.4f), PointF(204, 274), PointF(222, 269), PointF(236, 262), PointF(240, 252),
        PointF(236, 240), PointF(226, 228), PointF(212, 218), PointF(202, 210)
    }, 0.45f);
    FillVGrad(g, skirt, 210.0f, 275.0f, kDressTop, kDressDark);
    Stroke(g, Open({ PointF(134, 224), PointF(120, 242), PointF(112, 262) }, 0.5f), C(74, 108, 118, 156), 2.6f);
    Stroke(g, Open({ PointF(206, 224), PointF(220, 242), PointF(228, 260) }, 0.5f), C(74, 108, 118, 156), 2.6f);
    Stroke(g, Open({ PointF(154, 222), PointF(146, 244), PointF(142, 266) }, 0.5f), C(60, 26, 28, 54), 2.2f);
    Stroke(g, Open({ PointF(188, 222), PointF(196, 244), PointF(200, 266) }, 0.5f), C(60, 26, 28, 54), 2.2f);
    Stroke(g, skirt, kDressLine, 1.4f);
    // ---- 细金线花边与金色纹样
    Stroke(g, Open({ PointF(112, 264), PointF(142, 270), PointF(172, 271.6f), PointF(202, 269.4f), PointF(230, 260) }, 0.5f), Hs(kGold, 185), 1.15f);
    Stroke(g, Open({ PointF(118, 256), PointF(146, 262.4f), PointF(172, 264), PointF(198, 261.6f), PointF(224, 252) }, 0.5f), Hs(kGold, 115), 0.9f);
    Star4(g, 140, 267.0f, 1.7f, Hs(kGoldLight, 225), 12.0f);
    Star4(g, 204, 265.6f, 1.8f, Hs(kGoldLight, 225), -10.0f);
    Star4(g, 156, 262.5f, 1.4f, Hs(kGoldLight, 200), 15.0f);
    Star4(g, 220, 257.0f, 1.5f, Hs(kGoldLight, 195), 0.0f);
    Star4(g, 124, 260.0f, 1.5f, Hs(kGoldLight, 195), 20.0f);
    FillEllipseC(g, 164, 267.0f, 0.9f, 0.9f, Hs(kGold, 200));
    FillEllipseC(g, 180, 267.2f, 0.9f, 0.9f, Hs(kGold, 200));
    FillEllipseC(g, 212, 261.5f, 0.8f, 0.8f, Hs(kGold, 170));
    FillEllipseC(g, 132, 263.5f, 0.8f, 0.8f, Hs(kGold, 170));
    // ---- 金色小蝴蝶结（左、右各一）
    auto goldBow = [&](float bx, float by, float rot, float sz) {
        GraphicsState st = g.Save();
        g.TranslateTransform(bx, by);
        g.RotateTransform(rot);
        g.ScaleTransform(sz, sz);
        GraphicsPath t1, t2;
        t1.AddPolygon((const PointF[]){ PointF(-1.6f, 1.5f), PointF(-4.4f, 12.5f), PointF(-1.2f, 11.2f), PointF(0.6f, 13.6f), PointF(1.4f, 1.8f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(1.4f, 1.8f), PointF(11.0f, 12.2f), PointF(8.2f, 12.6f), PointF(7.2f, 15.0f), PointF(-1.2f, 1.6f) }, 5);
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
    goldBow(125.6f, 241.6f, 10.0f, 0.56f);
    goldBow(221.0f, 242.6f, -10.0f, 0.56f);
}

// ---------------------------------------------------------------- 6. 上身：白衬衫 + 背带 + 深蓝束腰（2×4 白扣）
inline void DrawBodice(Graphics& g) {
    // ---- 白衬衫（x 148..194，y 178..204）
    GraphicsPath bl;
    AddClosed(bl, {
        PointF(148, 180), PointF(170, 178), PointF(193, 180), PointF(195, 192), PointF(197, 204),
        PointF(143, 204), PointF(146, 192)
    }, 0.28f);
    FillVGrad(g, bl, 178.0f, 204.0f, C(255, 251, 248, 249), C(255, 231, 226, 233));
    Stroke(g, bl, kApronLine, 1.0f);
    // 胸前中缝荷叶竖条 + 3 颗小纽扣
    Stroke(g, Open({ PointF(171.0f, 181.0f), PointF(170.6f, 192.0f), PointF(170.4f, 203.0f) }, 0.4f), C(150, 198, 192, 206), 1.1f);
    Stroke(g, Open({ PointF(166.6f, 183.0f), PointF(166.4f, 203.0f) }, 0.4f), C(120, 202, 196, 210), 0.9f);
    for (int i = 0; i < 3; ++i)
        FillEllipseC(g, 169.6f, 186.6f + (float)i * 4.8f, 1.35f, 1.35f, C(255, 66, 70, 98));
    // ---- 背带（自肩头斜向束腰）
    {
        GraphicsPath s1, s2;
        s1.AddPolygon((const PointF[]){ PointF(148, 178), PointF(156, 178), PointF(148.4f, 204), PointF(139.4f, 204) }, 4);
        s2.AddPolygon((const PointF[]){ PointF(185, 178), PointF(193, 178), PointF(201.6f, 204), PointF(192.6f, 204) }, 4);
        FillVGrad(g, s1, 178.0f, 204.0f, kDressTop, kDressMid); Stroke(g, s1, kDressLine, 1.15f);
        FillVGrad(g, s2, 178.0f, 204.0f, kDressTop, kDressMid); Stroke(g, s2, kDressLine, 1.15f);
        Stroke(g, Open({ PointF(152.4f, 180), PointF(144.6f, 202) }, 0.3f), C(76, 96, 130, 150), 1.2f);
        Stroke(g, Open({ PointF(188.6f, 180), PointF(196.8f, 202) }, 0.3f), C(76, 96, 130, 150), 1.2f);
    }
    // ---- 深蓝束腰（x 137..206, y 202.5..212.5），4×2 白扣
    GraphicsPath bd;
    AddClosed(bd, {
        PointF(138, 202.5f), PointF(205, 202.5f), PointF(206.5f, 212.5f), PointF(136.5f, 212.5f)
    }, 0.22f);
    FillVGrad(g, bd, 202.0f, 213.0f, kDressTop, kDressMid);
    Stroke(g, bd, kDressLine, 1.35f);
    Stroke(g, Open({ PointF(140, 205.0f), PointF(172, 204.6f), PointF(203, 205.0f) }, 0.5f), Hs(kGold, 130), 0.9f);
    Stroke(g, Open({ PointF(139, 210.8f), PointF(172, 211.2f), PointF(205, 210.8f) }, 0.5f), C(120, 20, 22, 42), 1.1f);
    {
        const float bx[4] = { 161.0f, 167.0f, 177.0f, 183.0f };
        for (int i = 0; i < 4; ++i) {
            FillEllipseC(g, bx[i] - 0.6f, 206.4f, 1.25f, 1.25f, C(255, 242, 238, 244));
            FillEllipseC(g, bx[i] + 0.6f, 209.2f, 1.25f, 1.25f, C(255, 242, 238, 244));
        }
    }
}

// ---------------------------------------------------------------- 7. 围裙（大圆角白围裙 + 一圈荷叶边 + 右下小鲸鱼刺绣）
inline void DrawApron(Graphics& g) {
    {
        const PointF edge[19] = {
            PointF(144, 210.5f), PointF(139.4f, 214.4f), PointF(136.8f, 222), PointF(136.2f, 230), PointF(137.6f, 237),
            PointF(141, 243), PointF(146.4f, 248), PointF(154, 252), PointF(163, 255), PointF(171, 256.2f),
            PointF(179, 255.6f), PointF(188, 253.2f), PointF(195.4f, 249.6f), PointF(200.6f, 244.8f), PointF(203.6f, 238),
            PointF(204.8f, 230), PointF(204.2f, 221), PointF(201.6f, 214.4f), PointF(198, 210.5f)
        };
        for (int i = 0; i < 18; ++i) {
            const float dx = edge[i + 1].X - edge[i].X, dy = edge[i + 1].Y - edge[i].Y;
            const float seg = std::sqrt(dx * dx + dy * dy);
            const int n = (int)(seg / 4.3f) + 1;
            for (int k = 0; k < n; ++k) {
                const float u = ((float)k + 0.2f) / (float)n;
                DrawCircle(g, edge[i].X + dx * u, edge[i].Y + dy * u, 3.9f, kLaceFill, kLaceLine, 0.9f);
            }
        }
    }
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(145.4f, 209.5f), PointF(197.0f, 209.5f), PointF(200.6f, 214), PointF(203.4f, 222), PointF(203.8f, 232),
        PointF(201, 242), PointF(194.4f, 249), PointF(184.4f, 254), PointF(171.0f, 257.4f), PointF(158, 255.6f),
        PointF(147.4f, 250.6f), PointF(141.6f, 243), PointF(138.8f, 233), PointF(138.8f, 222), PointF(141.6f, 214)
    }, 0.42f);
    FillVGrad(g, ap, 209.0f, 259.0f, kApronTop, kApronBot);
    Stroke(g, ap, kApronLine, 1.15f);
    Stroke(g, Open({ PointF(145, 211.6f), PointF(171, 213.2f), PointF(197, 211.6f) }, 0.5f), C(130, 186, 180, 194), 1.1f);
    // 褶皱软阴影
    Stroke(g, Open({ PointF(149, 216), PointF(145.4f, 234), PointF(147, 251) }, 0.5f), C(60, 190, 184, 198), 2.0f);
    Stroke(g, Open({ PointF(194, 216), PointF(197.4f, 234), PointF(195, 249) }, 0.5f), C(60, 190, 184, 198), 2.0f);
    Stroke(g, Open({ PointF(171, 215), PointF(171, 223) }, 0.5f), C(50, 194, 188, 202), 1.4f);
    Stroke(g, Open({ PointF(159, 218), PointF(157.4f, 228) }, 0.5f), C(40, 196, 190, 204), 1.4f);
    Stroke(g, Open({ PointF(184, 218), PointF(186, 228) }, 0.5f), C(40, 196, 190, 204), 1.4f);

    // ---- 小鲸鱼刺绣（右下，约 22 宽）
    {
        const float cx = 177.0f, cy = 237.0f;
        Stroke(g, Open({ PointF(cx - 3.6f, cy - 7.6f), PointF(cx - 4.8f, cy - 10.4f) }, 0.5f), Hs(kWhaleInk, 215), 1.0f);
        Stroke(g, Open({ PointF(cx - 2.0f, cy - 7.8f), PointF(cx - 2.0f, cy - 11.4f) }, 0.5f), Hs(kWhaleInk, 215), 1.0f);
        Stroke(g, Open({ PointF(cx - 0.4f, cy - 7.6f), PointF(cx + 0.8f, cy - 10.4f) }, 0.5f), Hs(kWhaleInk, 215), 1.0f);
        GraphicsPath body;
        AddClosed(body, {
            PointF(cx - 9.6f, cy + 0.8f), PointF(cx - 7.8f, cy - 3.8f), PointF(cx - 2.6f, cy - 5.6f),
            PointF(cx + 3.2f, cy - 4.8f), PointF(cx + 7.4f, cy - 2.0f), PointF(cx + 9.4f, cy - 5.2f),
            PointF(cx + 12.4f, cy - 7.8f), PointF(cx + 12.8f, cy - 4.0f), PointF(cx + 10.4f, cy + 0.8f),
            PointF(cx + 6.2f, cy + 4.2f), PointF(cx - 1.2f, cy + 5.4f), PointF(cx - 6.8f, cy + 4.0f)
        }, 0.5f);
        FillVGrad(g, body, cy - 8.0f, cy + 6.0f, C(255, 104, 136, 184), kWhaleInkD);
        Stroke(g, body, C(220, 44, 66, 112), 1.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&body);
        FillEllipseC(g, cx - 2.4f, cy + 4.8f, 7.6f, 3.2f, C(235, 244, 246, 250));
        g.Restore(cs);
        FillEllipseC(g, cx - 5.8f, cy - 0.4f, 1.0f, 1.0f, C(255, 36, 48, 84));
        FillEllipseC(g, cx - 7.2f, cy + 1.6f, 1.4f, 0.8f, C(110, 244, 176, 170));
    }
}

// ---------------------------------------------------------------- 8. 手臂（深蓝短泡袖 + 握拳于胸前）
inline void DrawArms(Graphics& g, const Pose& p, float arm) {
    (void)p;
    GraphicsState st = g.Save();
    g.TranslateTransform(170.0f, 186.0f);
    g.RotateTransform(arm * 3.0f);
    g.TranslateTransform(-170.0f, -186.0f + arm * 2.0f);

    // ---- 左泡袖（深蓝圆鼓，包住手腕）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(148, 186), PointF(140, 186.6f), PointF(133, 190), PointF(127.6f, 197), PointF(127, 205),
            PointF(131, 211), PointF(139, 212.6f), PointF(146, 210), PointF(150, 202)
        }, 0.5f);
        FillVGrad(g, sl, 182.0f, 214.0f, C(255, 78, 86, 122), kDressDark);
        Stroke(g, Open({ PointF(142, 186), PointF(131, 192), PointF(126, 202) }, 0.5f), C(80, 106, 140, 170), 2.6f);
        Stroke(g, Open({ PointF(146, 190), PointF(137, 196), PointF(133, 207) }, 0.5f), C(60, 26, 28, 54), 2.0f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 右泡袖
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(192, 186), PointF(200, 186.6f), PointF(207, 190), PointF(212.4f, 197), PointF(213, 205),
            PointF(209, 211), PointF(201, 212.6f), PointF(194, 210), PointF(190, 202)
        }, 0.5f);
        FillVGrad(g, sl, 182.0f, 214.0f, C(255, 78, 86, 122), kDressDark);
        Stroke(g, Open({ PointF(198, 186), PointF(209, 192), PointF(214, 202) }, 0.5f), C(80, 106, 140, 170), 2.6f);
        Stroke(g, Open({ PointF(194, 190), PointF(203, 196), PointF(207, 207) }, 0.5f), C(60, 26, 28, 54), 2.0f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 左手（握拳小圆手，r≈9.4，位于胸前 y≈196）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(139.0f, 196.0f);
        g.RotateTransform(-6.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.2f, -1.8f), PointF(-7.0f, -7.0f), PointF(-1.6f, -9.2f), PointF(4.4f, -8.4f),
            PointF(8.6f, -3.9f), PointF(9.4f, 2.1f), PointF(6.6f, 7.2f), PointF(1.2f, 9.4f), PointF(-4.6f, 8.2f),
            PointF(-8.8f, 4.1f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 254, 238, 229), C(255, 246, 212, 197));
        Stroke(g, hd, C(255, 202, 152, 138), 1.3f);
        Stroke(g, Open({ PointF(-3.2f, -5.0f), PointF(-4.0f, -0.4f), PointF(-2.8f, 4.2f) }, 0.5f), C(180, 200, 150, 136), 1.05f);
        Stroke(g, Open({ PointF(1.2f, -4.4f), PointF(0.4f, 0.4f), PointF(1.4f, 4.8f) }, 0.5f), C(180, 200, 150, 136), 1.05f);
        FillEllipseC(g, -3.6f, -5.0f, 3.2f, 1.9f, C(120, 255, 250, 240));
        g.Restore(hs);
    }
    // ---- 右手（握拳小圆手）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(199.0f, 195.4f);
        g.RotateTransform(6.0f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-8.8f, -4.1f), PointF(-4.4f, -8.4f), PointF(1.6f, -9.2f), PointF(7.0f, -7.0f),
            PointF(9.2f, -1.8f), PointF(8.8f, 4.1f), PointF(4.6f, 8.2f), PointF(-1.2f, 9.4f), PointF(-6.6f, 7.2f),
            PointF(-9.4f, 2.1f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 254, 238, 229), C(255, 246, 212, 197));
        Stroke(g, hd, C(255, 202, 152, 138), 1.3f);
        Stroke(g, Open({ PointF(3.2f, -5.0f), PointF(4.0f, -0.4f), PointF(2.8f, 4.2f) }, 0.5f), C(180, 200, 150, 136), 1.05f);
        Stroke(g, Open({ PointF(-1.2f, -4.4f), PointF(-0.4f, 0.4f), PointF(-1.4f, 4.8f) }, 0.5f), C(180, 200, 150, 136), 1.05f);
        FillEllipseC(g, 3.4f, -5.0f, 3.2f, 1.9f, C(120, 255, 250, 240));
        g.Restore(hs);
    }
    g.Restore(st);
}

// ---------------------------------------------------------------- 9. 领口：白色荷叶翻领 + 深蓝蝴蝶结 + 青色菱形宝石
inline void DrawCollar(Graphics& g) {
    // 白色立领荷叶边（左右各一串竖向圆瓣，夹着蝴蝶结）
    DrawCircle(g, 150.0f, 179.0f, 5.0f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 145.2f, 183.0f, 5.3f, kLaceFill, kLaceLine, 1.05f);
    DrawCircle(g, 144.6f, 189.0f, 5.1f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 147.6f, 193.6f, 4.4f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 193.0f, 179.0f, 5.0f, kLaceFill, kLaceLine, 0.95f);
    DrawCircle(g, 197.8f, 183.0f, 5.3f, kLaceFill, kLaceLine, 1.05f);
    DrawCircle(g, 198.4f, 189.0f, 5.1f, kLaceFill, kLaceLine, 1.0f);
    DrawCircle(g, 195.4f, 193.6f, 4.4f, kLaceFill, kLaceLine, 1.0f);
    // 把圆瓣内部接缝抹平，读作一整块荷叶布（只留外缘波浪）
    FillEllipseC(g, 146.8f, 186.0f, 4.4f, 9.6f, kLaceFill);
    FillEllipseC(g, 196.2f, 186.0f, 4.4f, 9.6f, kLaceFill);
    Stroke(g, Open({ PointF(147.4f, 180.4f), PointF(144.6f, 186.4f), PointF(146.6f, 191.8f) }, 0.5f), C(110, 190, 184, 200), 1.1f);
    Stroke(g, Open({ PointF(195.6f, 180.4f), PointF(198.4f, 186.4f), PointF(196.4f, 191.8f) }, 0.5f), C(110, 190, 184, 200), 1.1f);

    {
        GraphicsPath tl, tr, t1, t2;
        AddClosed(tl, { PointF(169, 181), PointF(160, 172), PointF(152, 174.6f), PointF(152.6f, 183.6f), PointF(161, 187.6f), PointF(169, 184.6f) }, 0.5f);
        AddClosed(tr, { PointF(175, 181), PointF(184, 172), PointF(192, 174.6f), PointF(191.4f, 183.6f), PointF(183, 187.6f), PointF(175, 184.6f) }, 0.5f);
        t1.AddPolygon((const PointF[]){ PointF(166.5f, 184.6f), PointF(160.4f, 197.4f), PointF(166.2f, 195.0f), PointF(168.2f, 198.2f), PointF(171.2f, 186.2f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(177.5f, 184.6f), PointF(183.6f, 197.4f), PointF(177.8f, 195.0f), PointF(175.8f, 198.2f), PointF(172.8f, 186.2f) }, 5);
        FillVGrad(g, t1, 184.0f, 198.0f, kDressTop, kDressDark); Stroke(g, t1, kDressLine, 1.1f);
        FillVGrad(g, t2, 184.0f, 198.0f, kDressTop, kDressDark); Stroke(g, t2, kDressLine, 1.1f);
        FillVGrad(g, tl, 172.0f, 188.0f, C(255, 78, 86, 122), kDressDark); Stroke(g, tl, kDressLine, 1.3f);
        FillVGrad(g, tr, 172.0f, 188.0f, C(255, 78, 86, 122), kDressDark); Stroke(g, tr, kDressLine, 1.3f);
        Stroke(g, Open({ PointF(166.6f, 181.6f), PointF(158.0f, 176.2f) }, 0.5f), C(92, 112, 146, 180), 1.1f);
        Stroke(g, Open({ PointF(177.4f, 181.6f), PointF(186.0f, 176.2f) }, 0.5f), C(92, 112, 146, 180), 1.1f);
        GraphicsPath gem;
        gem.AddPolygon((const PointF[]){ PointF(172, 171.2f), PointF(176.2f, 175.4f), PointF(172, 179.8f), PointF(167.8f, 175.4f) }, 4);
        FillVGrad(g, gem, 171.0f, 180.0f, C(255, 128, 192, 200), C(255, 56, 122, 138));
        Stroke(g, gem, C(220, 30, 70, 86), 1.0f);
        FillEllipseC(g, 170.8f, 173.8f, 1.2f, 1.5f, C(190, 226, 248, 250));
    }
}

// ---------------------------------------------------------------- 10. 眼睛（大圆虹膜：上深钢蓝 → 下亮天蓝，上左大高光）
inline void DrawEye(Graphics& g, float cx, float cy, float dir, const Pose& p) {
    const float rx = 15.6f, ry = 14.6f;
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
        FillVGrad(g, white, cy - ry, cy + ry, C(255, 251, 250, 253), C(255, 233, 233, 244));
        GraphicsState cs = g.Save();
        g.SetClip(&white);
        // 上眼睑投在眼白上的暗影
        FillEllipseC(g, cx, cy - ry + 1.2f, rx + 2.0f, 5.2f, C(95, 92, 96, 132));
        g.Restore(cs);
        Stroke(g, white, C(175, 130, 124, 150), 1.0f);
    }
    {
        GraphicsPath clip;
        clip.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&clip);
        const float gx = cx + Sat(p.lookX, -1.0f, 1.0f) * 2.8f - dir * 0.6f;
        const float gy = cy + 0.6f + Sat(p.lookY, -1.0f, 1.0f) * 2.0f;
        const float irx = 13.2f, iry = 13.2f;
        GraphicsPath iris;
        iris.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillVGrad(g, iris, gy - iry, gy + iry, C(255, 62, 78, 130), C(255, 172, 202, 232));
        // 下半部亮天蓝带
        FillEllipseC(g, gx, gy + iry * 0.52f, irx * 0.80f, iry * 0.42f, C(160, 184, 210, 240));
        FillEllipseC(g, gx, gy + iry * 0.70f, irx * 0.62f, iry * 0.24f, C(205, 146, 182, 220));
        // 上半部压暗
        GraphicsState s2 = g.Save();
        GraphicsPath top, darkHalf;
        top.AddEllipse(gx - irx, gy - iry - 1.0f, irx * 2.0f, iry * 1.10f);
        g.SetClip(&top);
        darkHalf.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillSolid(g, darkHalf, C(88, 48, 62, 108));
        g.Restore(s2);
        // 瞳孔
        FillEllipseC(g, gx, gy + 0.6f, 3.6f, 5.2f, C(255, 38, 46, 84));
        // 虹膜内环
        GraphicsPath ring;
        ring.AddEllipse(gx - 9.6f, gy - 9.8f, 19.2f, 19.6f);
        Stroke(g, ring, C(76, 86, 128, 110), 1.1f);
        Stroke(g, iris, kIrisRim, 1.8f);
        // 高光（左上大圆 + 小点）
        FillEllipseC(g, gx - 4.6f, gy - 5.4f, 3.7f, 3.5f, C(250, 255, 255, 255));
        FillEllipseC(g, gx + 4.8f, gy - 6.4f, 1.7f, 1.6f, C(230, 246, 255, 225));
        FillEllipseC(g, gx - 3.4f, gy + 7.0f, 2.3f, 1.5f, C(170, 226, 240, 250));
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
        Stroke(g, Open({ PointF(cx - dir * 8.6f, cy + ry * 0.86f), PointF(cx, cy + ry - 0.2f), PointF(cx + dir * 8.8f, cy + ry * 0.82f) }, 0.5f), C(150, 96, 100, 165), 1.05f);
        Stroke(g, Open({ PointF(cx - dir * 10.0f, cy - ry - 2.8f), PointF(cx, cy - ry - 4.2f), PointF(cx + dir * 10.4f, cy - ry - 2.4f) }, 0.5f), C(170, 200, 160, 140), 1.15f);
    }
}

// ---------------------------------------------------------------- 11. 头部
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    // ---- 0. 发箍外圈荷叶花瓣（在头发后面，只露出花边；中间大、两端小，更蓬松）
    {
        const int N = 12;
        for (int i = 0; i <= N; ++i) {
            const float u = (float)i / (float)N;
            const float deg = 186.0f + u * 168.0f;
            const float rad = deg * kPi / 180.0f;
            const float r = 11.6f - 2.6f * std::fabs(u - 0.5f) * 2.0f;
            const float x = 169.0f + 74.0f * std::cos(rad), y = 102.0f + 70.0f * std::sin(rad);
            DrawCircle(g, x, y, r, kLaceFill, kLaceLine, 1.1f);
            // 花瓣内侧折痕
            Stroke(g, Open({ PointF(x - std::cos(rad) * r * 0.55f, y - std::sin(rad) * r * 0.55f),
                             PointF(x, y - 1.0f),
                             PointF(x + std::cos(rad) * r * 0.55f, y + std::sin(rad) * r * 0.55f + 1.0f) }, 0.5f), C(90, 198, 192, 208), 1.0f);
        }
        for (int i = 0; i <= N; ++i) {
            const float u = (float)i / (float)N;
            const float deg = 190.0f + u * 160.0f;
            const float rad = deg * kPi / 180.0f;
            const float x = 169.0f + 71.0f * std::cos(rad), y = 102.0f + 66.0f * std::sin(rad);
            FillEllipseC(g, x, y + 1.5f, 7.4f, 5.0f, C(34, 196, 188, 204));
        }
    }

    // ---- 1. 脸（宽圆小脸：x 123..214，下巴 y 175.5）
    GraphicsPath face;
    AddClosed(face, {
        PointF(170, 98), PointF(196, 102), PointF(210, 116), PointF(214, 136), PointF(212, 152),
        PointF(203, 165), PointF(188, 172.5f), PointF(174, 175.5f), PointF(162, 175.5f), PointF(146, 171.5f),
        PointF(132, 164), PointF(124.5f, 152), PointF(123.5f, 138), PointF(128, 118), PointF(142, 103)
    }, 0.45f);
    FillVGrad(g, face, 96.0f, 176.0f, kSkinTop, kSkinBot);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        FillEllipseC(g, 126.0f, 150.0f, 9.0f, 23.0f, C(40, 236, 190, 174));
        FillEllipseC(g, 214.0f, 150.0f, 9.0f, 23.0f, C(40, 236, 190, 174));
        FillEllipseC(g, 170.0f, 108.0f, 46.0f, 12.0f, C(38, 214, 178, 172));
        FillEllipseC(g, 170.0f, 176.0f, 40.0f, 7.0f, C(34, 236, 188, 172));
        g.Restore(cs);
    }
    Stroke(g, face, kSkinLine, 1.3f);

    // ---- 2. 腮红（柔和大椭圆，无斜线）
    FillEllipseC(g, 131.0f, 152.0f, 10.4f, 5.6f, kBlush);
    FillEllipseC(g, 131.0f, 152.0f, 7.0f, 3.8f, C(70, 250, 168, 160));
    FillEllipseC(g, 206.0f, 152.0f, 10.4f, 5.6f, kBlush);
    FillEllipseC(g, 206.0f, 152.0f, 7.0f, 3.8f, C(70, 250, 168, 160));
    FillEllipseC(g, 126.4f, 149.6f, 2.5f, 1.4f, C(70, 255, 240, 232));
    FillEllipseC(g, 211.2f, 149.6f, 2.5f, 1.4f, C(70, 255, 240, 232));

    // ---- 3. 眼睛
    DrawEye(g, 137.5f, 132.0f, -1.0f, p);
    DrawEye(g, 195.0f, 131.2f, 1.0f, p);

    // ---- 4. 嘴（张开的圆润 D 形，能看到小舌头；位于鼻下 y≈155）
    {
        const float open = Sat(p.mouth, 0.0f, 1.0f);
        if (p.sleep > 0.5f) {
            DrawEllipse(g, 170.5f, 157.0f, 3.0f, 3.4f, 0.0f, C(255, 200, 100, 96), C(255, 124, 60, 66), 1.2f);
            FillEllipseC(g, 170.5f, 158.6f, 1.9f, 1.3f, C(255, 240, 152, 142));
        } else {
            const float mx = 170.5f, my = 155.0f;
            const float mw = 8.4f + open * 1.6f;
            const float mh = 8.0f + open * 3.2f;
            GraphicsPath mo;
            AddClosed(mo, {
                PointF(mx - mw, my - 5.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.2f),
                PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 5.6f),
                PointF(mx + mw * 0.94f, my - 1.0f), PointF(mx + mw * 0.66f, my + mh * 0.50f),
                PointF(mx + mw * 0.32f, my + mh * 0.86f), PointF(mx, my + mh * 0.94f),
                PointF(mx - mw * 0.32f, my + mh * 0.86f), PointF(mx - mw * 0.66f, my + mh * 0.50f),
                PointF(mx - mw * 0.94f, my - 1.0f)
            }, 0.46f);
            FillVGrad(g, mo, my - 6.0f, my + mh, C(255, 226, 150, 142), C(255, 243, 184, 168));
            GraphicsState cs = g.Save();
            g.SetClip(&mo);
            FillEllipseC(g, mx, my + mh * 0.66f, mw * 0.66f, mh * 0.46f, C(255, 248, 202, 186));
            g.Restore(cs);
            Stroke(g, mo, C(200, 158, 100, 100), 1.15f);
            Stroke(g, Open({ PointF(mx - mw, my - 5.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.2f), PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 5.6f) }, 0.5f), C(215, 150, 92, 94), 1.4f);
        }
    }
    FillEllipseC(g, 170.5f, 147.0f, 0.95f, 0.7f, C(110, 214, 148, 134));

    // ---- 5. 两侧贴颊长鬓发（上接鬓角、顺脸颊内收、发梢在下颌外侧收尖）
    auto sideLock = [&](bool right) {
        const float s = right ? 1.0f : -1.0f;
        auto Q = [&](float x, float y) { return PointF(169.5f + s * x, y); };
        GraphicsState st = g.Save();
        g.TranslateTransform(169.5f, 106.0f);
        g.RotateTransform(hairSway * (right ? 2.4f : 1.8f));
        g.TranslateTransform(-169.5f, -106.0f);
        GraphicsPath lk;
        AddClosed(lk, {
            Q(79, 100), Q(76, 122), Q(75, 140), Q(72, 155), Q(64, 168), Q(52, 178), Q(38, 181),
            Q(36, 170), Q(44, 158), Q(47, 142), Q(46, 124), Q(48, 108), Q(52, 96)
        }, 0.46f);
        FillVGrad(g, lk, 96.0f, 182.0f, kHairTop, C(255, 94, 120, 162));
        GraphicsState cs = g.Save();
        g.SetClip(&lk);
        OverlayBand(g, 132.0f, 186.0f, C(0, 106, 136, 178), C(160, 134, 178, 214));
        g.Restore(cs);
        Stroke(g, lk, C(180, 44, 54, 96), 1.3f);
        // 高光与发丝
        Stroke(g, Open({ Q(62, 106), Q(60, 126), Q(60, 144), Q(56, 160) }, 0.5f), Hs(kHairShine, 125), 2.8f);
        Stroke(g, Open({ Q(52, 164), Q(46, 172), Q(40, 176) }, 0.5f), C(120, 170, 208, 236), 2.2f);
        Stroke(g, Open({ Q(70, 110), Q(68, 132), Q(66, 150), Q(58, 166), Q(46, 176) }, 0.5f), Hs(kHairLine, 150), 1.15f);
        Stroke(g, Open({ Q(56, 116), Q(55, 140), Q(52, 158), Q(44, 172) }, 0.5f), Hs(kHairLine, 120), 1.05f);
        g.Restore(st);
    };
    sideLock(false);
    sideLock(true);

    // ---- 6. 刘海（偏分大刘海：两处额头缺口 + 中央垂到两眼之间的长尖）
    {
        GraphicsPath bg;
        AddClosed(bg, {
            PointF(92, 124), PointF(90, 104), PointF(94, 86), PointF(108, 68), PointF(128, 54),
            PointF(150, 47), PointF(172, 44), PointF(194, 46), PointF(214, 54), PointF(230, 68),
            PointF(242, 86), PointF(247, 106), PointF(245, 124), PointF(236, 132),
            PointF(230, 126), PointF(222, 120), PointF(214, 117), PointF(208, 122), PointF(203, 124),
            PointF(200, 114), PointF(198, 106), PointF(193, 99), PointF(188, 96), PointF(183, 101),
            PointF(181, 109), PointF(180, 115), PointF(178, 122), PointF(174, 127), PointF(166, 132),
            PointF(160, 128), PointF(155, 121), PointF(152, 113), PointF(147, 104), PointF(141, 99),
            PointF(137, 101), PointF(132, 108), PointF(128, 116), PointF(126, 122), PointF(121, 127),
            PointF(112, 125), PointF(100, 123)
        }, 0.26f);
        FillVGrad(g, bg, 44.0f, 132.0f, C(255, 74, 90, 140), C(255, 84, 102, 152));
        GraphicsState cs = g.Save();
        g.SetClip(&bg);
        // 头顶大块柔光（弧形高光，x 128..166, y 66..86）+ 抓状亮斑
        FillEllipseC(g, 146.0f, 76.0f, 26.0f, 8.6f, C(64, 132, 156, 204));
        FillEllipseC(g, 137.0f, 74.0f, 7.2f, 5.0f, C(110, 150, 190, 226));
        FillEllipseC(g, 148.0f, 76.5f, 7.4f, 5.4f, C(120, 156, 196, 232));
        FillEllipseC(g, 158.5f, 80.0f, 6.6f, 4.8f, C(105, 146, 186, 220));
        // 零散小亮斑
        FillEllipseC(g, 178.0f, 72.0f, 3.0f, 2.0f, C(120, 152, 192, 150));
        FillEllipseC(g, 187.0f, 68.0f, 2.4f, 1.5f, C(120, 152, 192, 130));
        FillEllipseC(g, 120.0f, 84.0f, 2.6f, 1.7f, C(120, 152, 192, 130));
        FillEllipseC(g, 198.0f, 82.0f, 2.4f, 1.4f, C(120, 152, 192, 110));
        // 右上暗面
        FillEllipseC(g, 240.0f, 104.0f, 12.0f, 26.0f, C(46, 52, 66, 112));
        // 刘海下缘发尖上的暗影（让发尖有厚度）
        FillEllipseC(g, 166.0f, 130.0f, 4.6f, 3.6f, C(56, 60, 96, 120));
        FillEllipseC(g, 146.0f, 102.0f, 4.0f, 3.4f, C(50, 60, 96, 100));
        FillEllipseC(g, 196.0f, 102.0f, 4.4f, 3.4f, C(50, 60, 96, 100));
        FillEllipseC(g, 122.0f, 125.0f, 4.4f, 3.2f, C(46, 60, 96, 96));
        FillEllipseC(g, 212.0f, 120.0f, 4.4f, 3.2f, C(46, 60, 96, 96));
        g.Restore(cs);
        Stroke(g, bg, C(176, 44, 54, 96), 1.3f);
        // 发束线（顺刘海的斜扫方向）
        Stroke(g, Open({ PointF(160, 54), PointF(140, 68), PointF(122, 92), PointF(114, 116) }, 0.5f), Hs(kHairLine, 130), 1.15f);
        Stroke(g, Open({ PointF(172, 50), PointF(152, 66), PointF(134, 92), PointF(126, 116) }, 0.5f), Hs(kHairLine, 120), 1.15f);
        Stroke(g, Open({ PointF(176, 52), PointF(196, 68), PointF(214, 90), PointF(224, 114) }, 0.5f), Hs(kHairLine, 130), 1.15f);
        Stroke(g, Open({ PointF(172, 56), PointF(186, 74), PointF(200, 96), PointF(206, 116) }, 0.5f), Hs(kHairLine, 120), 1.15f);
        Stroke(g, Open({ PointF(166, 58), PointF(168, 84), PointF(166, 110), PointF(166, 128) }, 0.5f), Hs(kHairLine, 110), 1.1f);
        Stroke(g, Open({ PointF(166, 48), PointF(148, 64), PointF(130, 88) }, 0.5f), Hs(kHairShine, 90), 2.2f);
        Stroke(g, Open({ PointF(186, 58), PointF(204, 76), PointF(218, 98) }, 0.5f), Hs(kHairShine, 80), 2.0f);
    }

    // ---- 7. 眉毛（细弧，露在刘海下方的额头缺口里）
    Stroke(g, Open({ PointF(118.0f, 121.0f), PointF(129.0f, 115.6f), PointF(141.0f, 116.4f) }, 0.5f), C(200, 74, 58, 66), 2.2f);
    Stroke(g, Open({ PointF(185.0f, 114.6f), PointF(197.0f, 110.8f), PointF(210.0f, 115.4f) }, 0.5f), C(200, 74, 58, 66), 2.2f);

    // ---- 8. 发箍前带（白色缎带压在头发上）
    {
        const int N = 20;
        PointF pts[21];
        for (int i = 0; i <= N; ++i) {
            const float deg = 187.0f + (float)i * (166.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            pts[i] = PointF(169.0f + 74.0f * std::cos(rad), 102.0f + 60.0f * std::sin(rad));
        }
        GraphicsPath band;
        band.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, band, C(255, 205, 200, 212), 9.0f);
        Stroke(g, band, C(255, 252, 249, 250), 7.0f);
        for (int i = 0; i <= N; ++i) {
            const float deg = 187.0f + (float)i * (166.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            pts[i] = PointF(169.0f + 70.8f * std::cos(rad), 102.0f + 56.6f * std::sin(rad));
        }
        GraphicsPath inner;
        inner.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, inner, C(160, 198, 196, 214), 1.1f);
        for (int i = 2; i < N; i += 3) {
            const float deg = 187.0f + (float)i * (166.0f / (float)N);
            const float rad = deg * kPi / 180.0f;
            const float x = 169.0f + 74.0f * std::cos(rad), y = 102.0f + 60.0f * std::sin(rad);
            const float nx = std::cos(rad), ny = std::sin(rad);
            StrokeStraight(g, x - nx * 3.4f, y - ny * 3.4f, x + nx * 3.4f, y + ny * 3.4f, C(80, 196, 192, 210), 1.0f);
        }
    }

    // ---- 9. 右侧浅蓝蝴蝶结（戴在发箍右端）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(247.0f, 95.0f);
        g.RotateTransform(-12.0f + hairSway * 2.4f);
        GraphicsPath t1, t2;
        AddClosed(t1, { PointF(-1.2f, 3.6f), PointF(-5.6f, 16.0f), PointF(-1.0f, 14.4f), PointF(1.0f, 17.0f), PointF(2.6f, 4.0f) }, 0.4f);
        AddClosed(t2, { PointF(1.8f, 3.8f), PointF(8.6f, 14.6f), PointF(4.6f, 13.8f), PointF(3.8f, 16.4f), PointF(-0.6f, 4.4f) }, 0.4f);
        FillVGrad(g, t1, 3.0f, 17.0f, C(255, 138, 176, 218), C(255, 92, 136, 184));
        FillVGrad(g, t2, 3.0f, 17.0f, C(255, 130, 170, 214), C(255, 86, 132, 180));
        Stroke(g, t1, kBowLine, 1.1f);
        Stroke(g, t2, kBowLine, 1.1f);
        GraphicsPath l1, l2;
        AddClosed(l1, { PointF(-1.6f, -0.6f), PointF(-12.6f, -8.6f), PointF(-19.0f, -3.4f), PointF(-16.4f, 6.2f), PointF(-2.4f, 3.2f) }, 0.5f);
        AddClosed(l2, { PointF(1.8f, -0.6f), PointF(12.6f, -9.4f), PointF(19.0f, -4.6f), PointF(17.6f, 5.0f), PointF(2.6f, 3.2f) }, 0.5f);
        FillVGrad(g, l1, -9.0f, 7.0f, kBowTop, kBowBot);
        FillVGrad(g, l2, -10.0f, 6.0f, kBowTop, kBowBot);
        Stroke(g, l1, kBowLine, 1.3f);
        Stroke(g, l2, kBowLine, 1.3f);
        Stroke(g, Open({ PointF(-3.4f, -0.2f), PointF(-11.4f, -4.8f) }, 0.5f), kBowLine, 0.9f);
        Stroke(g, Open({ PointF(3.6f, -0.4f), PointF(11.6f, -5.4f) }, 0.5f), kBowLine, 0.9f);
        FillEllipseC(g, -11.6f, -2.8f, 3.0f, 2.0f, C(90, 210, 230, 248));
        FillEllipseC(g, 12.0f, -3.4f, 3.2f, 2.1f, C(90, 210, 230, 248));
        DrawEllipse(g, 0.0f, 1.2f, 4.6f, 4.4f, 4.0f, C(255, 152, 192, 228), kBowLine, 1.3f);
        FillEllipseC(g, -1.4f, -0.4f, 1.6f, 1.3f, C(190, 255, 255, 255));
        g.Restore(st);
    }

    // ---- 10. 呆毛（细长弯钩，自头顶向左上弯出、尖端下勾，随风轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(155.0f, 40.0f);
        g.RotateTransform(hairSway * 5.0f);
        g.TranslateTransform(-155.0f, -40.0f);
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(160, 44), PointF(156, 28), PointF(148, 14), PointF(136, 8), PointF(123, 10),
            PointF(110, 23), PointF(119, 19), PointF(129, 17), PointF(139, 22), PointF(147, 32),
            PointF(153, 44)
        }, 0.55f);
        FillVGrad(g, ah, 8.0f, 44.0f, C(255, 78, 94, 140), C(255, 58, 72, 116));
        Stroke(g, ah, C(190, 40, 50, 92), 1.3f);
        Stroke(g, Open({ PointF(154, 30), PointF(145, 17), PointF(128, 13) }, 0.5f), Hs(kHairShine, 130), 1.8f);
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
        g.TranslateTransform(170.0f, 110.0f);
        g.RotateTransform(p.headTilt * 0.35f);
        g.TranslateTransform(-170.0f, -110.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 2. 鲸尾
    DrawTail(g, tailWag);

    // ---- 3. 双腿白袜 + 玛丽珍鞋（裙下只露一小截）
    DrawLeg(g, 156.0f, false);
    DrawLeg(g, 196.0f, true);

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

    // ---- 5. 鲸鳍耳（从两鬓发际伸出，压在侧发之后）
    DrawFins(g, finWig);

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 172.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-170.0f, -172.0f + bodyDy);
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