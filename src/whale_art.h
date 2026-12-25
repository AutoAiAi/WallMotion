#pragma once
// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量角色（不依赖任何位图素材，全部由代码绘制）
//
// 坐标系与桌宠逻辑画布一致：340 x 310，角色脚底中心站在 (170, 297)。
// 角色分为：后发 → 鲸尾 → 腿/鞋 → 女仆裙 → 围裙 → 袖子/手/咖啡杯 → 头部（脸、眼、嘴、刘海、
// 侧发、女仆发箍、鲸鳍耳、蝴蝶结、呆毛）。所有可动部件都由 Pose 参数驱动，可以任意调节动画。
//
// 用法：
//   whaleart::Pose p; p.t = time; p.amp = 1.0f; ...
//   whaleart::Draw(g, p);     // g 的坐标系就是 340x310 逻辑画布
// 动画开关/幅度由调用方（pet.cpp）根据用户在面板里调整的动画配置填进 Pose。

#include <gdiplus.h>
#include <cmath>
#include <cstddef>
#include <vector>
#include <initializer_list>

namespace whaleart {

using namespace Gdiplus;

static const float kCX = 170.0f;
static const float kBaseY = 297.0f;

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

// ---- 路径：通过控制点生成贯穿的样条（闭合时首尾自动衔接）
typedef std::initializer_list<PointF> Pts;

inline void AddClosed(GraphicsPath& p, Pts pts, float tension = 0.55f) {
    std::vector<PointF> v(pts);
    v.push_back(v.front());
    p.AddCurve(v.data(), (INT)v.size(), tension);
    p.CloseFigure();
}
inline void AddOpen(GraphicsPath& p, Pts pts, float tension = 0.55f) {
    std::vector<PointF> v(pts);
    p.AddCurve(v.data(), (INT)v.size(), tension);
}


inline void FillSolid(Graphics& g, const GraphicsPath& p, Color c) {
    SolidBrush b(c);
    g.FillPath(&b, &p);
}
inline void FillSolid(Graphics& g, const GraphicsPath& p, Brush* b) {
    g.FillPath(b, &p);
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
inline OpenRef Open(std::initializer_list<PointF> pts, float tension = 0.55f) {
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
inline void StrokeSolid(Graphics& g, const GraphicsPath& p, Brush* b, float w) {
    Pen pen(b, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    g.DrawPath(&pen, &p);
}

// 垂直渐变填充（y0 顶部色 → y1 底部色）
inline void FillVGrad(Graphics& g, const GraphicsPath& p, float y0, float y1, Color c0, Color c1) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), c0, c1);
    g.FillPath(&br, &p);
}
// 对角渐变（左上 → 右下）
inline void FillDGrad(Graphics& g, const GraphicsPath& p, float x0, float y0, float x1, float y1,
                      Color c0, Color c1) {
    if (x1 <= x0) x1 = x0 + 1.0f;
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(x0, y0), PointF(x1, y1), c0, c1);
    g.FillPath(&br, &p);
}
inline void FillEllipseC(Graphics& g, float cx, float cy, float rx, float ry, Color c) {
    SolidBrush b(c);
    g.FillEllipse(&b, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
}
inline void FillEllipseGradC(Graphics& g, float cx, float cy, float rx, float ry, Color cTop, Color cBot) {
    LinearGradientBrush br(PointF(cx, cy - ry), PointF(cx, cy + ry), cTop, cBot);
    g.FillEllipse(&br, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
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


// 角色配色（蓝发 + 深海蓝女仆装 + 白色蕾丝）
static const Color kHairTop       = C(255, 56, 76, 134);
static const Color kHairMid       = C(255, 78, 108, 178);
static const Color kHairLow       = C(255, 130, 174, 226);
static const Color kHairTip       = C(255, 168, 208, 240);
static const Color kHairLine      = C(200, 36, 50, 98);
static const Color kHairShine     = C(150, 176, 212, 244);
static const Color kSkinTop       = C(255, 255, 238, 228);
static const Color kSkinBot       = C(255, 255, 219, 202);
static const Color kSkinShade     = C(120, 232, 168, 148);
static const Color kSkinLine      = C(190, 214, 148, 128);
static const Color kDressTop      = C(255, 58, 70, 112);
static const Color kDressMid      = C(255, 43, 52, 88);
static const Color kDressBot      = C(255, 30, 37, 66);
static const Color kDressLight    = C(255, 84, 102, 152);
static const Color kApronTop      = C(255, 255, 255, 255);
static const Color kApronBot      = C(255, 224, 233, 245);
static const Color kLaceLine      = C(200, 196, 212, 232);
static const Color kGold          = C(235, 218, 178, 108);
static const Color kGoldLight     = C(255, 240, 214, 152);
static const Color kBowTop        = C(255, 112, 172, 236);
static const Color kBowBot        = C(255, 58, 108, 192);
static const Color kBowLine       = C(220, 38, 74, 142);
static const Color kFinTop        = C(255, 62, 84, 138);
static const Color kFinBot        = C(255, 104, 134, 190);
static const Color kFinBelly      = C(210, 190, 214, 242);
static const Color kTailTop       = C(255, 74, 92, 140);
static const Color kTailBot       = C(255, 140, 166, 206);
static const Color kTailBelly     = C(150, 196, 216, 240);
static const Color kWhite         = C(255, 255, 255, 255);
static const Color kShadow        = C(46, 26, 32, 70);

// ---- 单层绘制 -------------------------------------------------------------

// 后发（大块长发，垂到腰下，发梢渐变成浅蓝）
static void DrawBackHair(Graphics& g, const Pose& p, float sway) {
    const float s = sway;
    GraphicsPath hair;
    AddClosed(hair, {
        PointF(170.0f, 46.0f),
        PointF(205.0f, 50.0f), PointF(236.0f, 68.0f), PointF(252.0f, 98.0f),
        PointF(261.0f, 130.0f), PointF(269.0f, 162.0f), PointF(279.0f, 192.0f),
        PointF(288.0f + s * 7.0f, 218.0f), PointF(280.0f + s * 9.0f, 240.0f),
        PointF(264.0f + s * 5.0f, 252.0f),
        PointF(258.0f, 234.0f), PointF(248.0f, 214.0f), PointF(232.0f, 236.0f),
        PointF(200.0f, 246.0f), PointF(170.0f, 248.0f), PointF(140.0f, 246.0f),
        PointF(108.0f, 236.0f), PointF(92.0f, 214.0f), PointF(82.0f, 234.0f),
        PointF(76.0f + s * 5.0f, 252.0f),
        PointF(60.0f + s * 9.0f, 240.0f), PointF(52.0f + s * 7.0f, 218.0f),
        PointF(61.0f, 192.0f), PointF(71.0f, 162.0f), PointF(79.0f, 130.0f),
        PointF(88.0f, 98.0f), PointF(104.0f, 68.0f), PointF(135.0f, 50.0f),
    }, 0.5f);
    // 发根 → 发梢的渐变（裁剪后叠半透明渐变层，避免出现横向色带）
    FillVGrad(g, hair, 46.0f, 252.0f, kHairTop, kHairMid);
    {
        GraphicsState st = g.Save();
        g.SetClip(&hair, CombineModeIntersect);
        LinearGradientBrush tip(PointF(0.0f, 146.0f), PointF(0.0f, 250.0f), C(0, 118, 162, 216), C(236, 160, 202, 240));
        g.FillRectangle(&tip, 30.0f, 146.0f, 280.0f, 116.0f);
        g.Restore(st);
    }
    Stroke(g, hair, kHairLine, 2.0f);
    // 发丝走向线
    {
        GraphicsPath a; AddOpen(a, { PointF(86.0f, 148.0f), PointF(72.0f, 188.0f), PointF(66.0f + s * 6.0f, 222.0f) }, 0.5f);
        Stroke(g, a, C(110, 36, 52, 100), 2.0f);
        GraphicsPath b; AddOpen(b, { PointF(254.0f, 148.0f), PointF(268.0f, 188.0f), PointF(274.0f + s * 6.0f, 222.0f) }, 0.5f);
        Stroke(g, b, C(110, 36, 52, 100), 2.0f);
        GraphicsPath c; AddOpen(c, { PointF(96.0f, 214.0f), PointF(86.0f, 230.0f), PointF(78.0f + s * 6.0f, 244.0f) }, 0.5f);
        Stroke(g, c, C(150, 190, 220, 246), 2.2f);
        GraphicsPath d; AddOpen(d, { PointF(244.0f, 214.0f), PointF(256.0f, 230.0f), PointF(264.0f + s * 6.0f, 244.0f) }, 0.5f);
        Stroke(g, d, C(150, 190, 220, 246), 2.2f);
    }
}

// 鲸尾（从裙摆右后方伸出，尾鳍向上翘起，随 tail 左右摆动）
static void DrawTail(Graphics& g, float tail) {
    GraphicsState st = g.Save();
    g.TranslateTransform(208.0f, 254.0f);
    g.RotateTransform(tail * 9.0f);
    g.TranslateTransform(-208.0f, -254.0f);
    // 尾柄
    GraphicsPath stem;
    AddClosed(stem, {
        PointF(194.0f, 236.0f), PointF(216.0f, 252.0f), PointF(244.0f, 266.0f),
        PointF(272.0f, 270.0f), PointF(296.0f, 260.0f), PointF(296.0f, 244.0f),
        PointF(270.0f, 254.0f), PointF(242.0f, 252.0f), PointF(216.0f, 240.0f),
        PointF(200.0f, 224.0f),
    }, 0.5f);
    FillDGrad(g, stem, 200.0f, 228.0f, 290.0f, 272.0f, C(255, 100, 122, 172), kTailTop);
    Stroke(g, stem, C(170, 40, 52, 96), 2.0f);
    // 尾鳍（鲸鱼尾鳍：上叶 + 下叶，中间一个凹口）
    GraphicsPath fluke;
    AddClosed(fluke, {
        PointF(288.0f, 248.0f),
        PointF(294.0f, 226.0f), PointF(310.0f, 208.0f), PointF(328.0f, 202.0f),
        PointF(330.0f, 213.0f), PointF(318.0f, 234.0f), PointF(307.0f, 249.0f),
        PointF(302.0f, 254.0f),
        PointF(315.0f, 255.0f), PointF(333.0f, 260.0f), PointF(339.0f, 271.0f),
        PointF(331.0f, 279.0f), PointF(312.0f, 277.0f), PointF(294.0f, 266.0f),
    }, 0.5f);
    FillDGrad(g, fluke, 296.0f, 202.0f, 330.0f, 280.0f, kFinTop, kTailBot);
    Stroke(g, fluke, C(170, 40, 52, 96), 2.0f);
    // 尾鳍高光
    GraphicsPath hl; AddOpen(hl, { PointF(300.0f, 228.0f), PointF(312.0f, 214.0f), PointF(324.0f, 209.0f) }, 0.5f);
    Stroke(g, hl, C(140, 190, 220, 246), 2.4f);
    GraphicsPath hl2; AddOpen(hl2, { PointF(312.0f, 264.0f), PointF(324.0f, 266.0f), PointF(331.0f, 270.0f) }, 0.5f);
    Stroke(g, hl2, C(120, 178, 206, 240), 2.0f);
    // 腹部浅色
    GraphicsPath belly; AddOpen(belly, { PointF(222.0f, 256.0f), PointF(252.0f, 265.0f), PointF(282.0f, 263.0f) }, 0.5f);
    Stroke(g, belly, kTailBelly, 3.0f);
    g.Restore(st);
}

// 腿 / 袜子 / 鞋
static void DrawLegs(Graphics& g, float dx) {
    for (int side = 0; side < 2; ++side) {
        const float sx = side == 0 ? 153.0f : 187.0f;
        const float ox = sx - 170.0f;
        const float lx = sx + dx * ox * 0.06f;
        // 袜子
        GraphicsPath sock; AddRoundRect(sock, lx - 9.0f, 272.0f, 18.0f, 18.0f, 5.0f);
        FillVGrad(g, sock, 272.0f, 290.0f, kWhite, C(255, 226, 233, 244));
        Stroke(g, sock, C(150, 176, 190, 214), 1.4f);
        // 鞋（玛丽珍）
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(lx - 13.5f, 291.0f), PointF(lx - 11.5f, 284.0f), PointF(lx - 2.0f, 281.0f),
            PointF(lx + 10.0f, 283.0f), PointF(lx + 14.5f, 290.0f), PointF(lx + 12.5f, 297.0f),
            PointF(lx - 11.5f, 297.0f),
        }, 0.5f);
        FillVGrad(g, shoe, 280.0f, 298.0f, C(255, 62, 74, 116), C(255, 30, 36, 64));
        Stroke(g, shoe, C(210, 22, 27, 50), 1.6f);
        // 鞋面亮光
        GraphicsPath shl; AddOpen(shl, { PointF(lx - 8.0f, 287.0f), PointF(lx - 1.0f, 285.0f), PointF(lx + 5.0f, 286.5f) }, 0.5f);
        Stroke(g, shl, C(150, 142, 168, 214), 2.0f);
        // 鞋带 + 金色搭扣
        GraphicsPath strap; AddOpen(strap, { PointF(lx - 10.0f, 289.0f), PointF(lx, 287.5f), PointF(lx + 10.0f, 289.0f) }, 0.5f);
        Stroke(g, strap, C(235, 26, 32, 58), 2.2f);
        FillEllipseC(g, lx + 5.5f, 288.6f, 2.2f, 2.2f, kGoldLight);
        FillEllipseC(g, lx + 5.5f, 288.6f, 1.0f, 1.0f, C(255, 176, 128, 62));
    }
}

// 女仆裙（深蓝钟形裙 + 白色蕾丝裙边 + 金色滚边与小蝴蝶结）
static void DrawDress(Graphics& g, const Pose& p) {
    const float hemLift = 1.0f + 0.006f * p.amp * (p.breath ? std::sin(p.t * 2.1f) : 0.0f);
    (void)hemLift;
    // 裙摆下的白色蕾丝（先画一条连续的波浪衬带，再叠扇贝圆边，最后裙身盖住上半）
    {
        GraphicsPath laceBand; AddOpen(laceBand, { PointF(114.0f, 261.0f), PointF(142.0f, 269.0f), PointF(170.0f, 272.0f),
                                                   PointF(198.0f, 269.0f), PointF(226.0f, 261.0f) }, 0.5f);
        Pen bandPen(C(255, 250, 252, 255), 13.0f);
        bandPen.SetStartCap(LineCapRound);
        bandPen.SetEndCap(LineCapRound);
        g.DrawPath(&bandPen, &laceBand);
    }
    for (int i = 0; i < 15; ++i) {
        const float u = (float)i / 14.0f;
        const float x = 114.0f + u * 112.0f;
        const float dip = std::sin(u * 3.1415926f);
        const float y = 265.0f + dip * 12.0f;
        const float r = 7.2f + 1.2f * dip;
        FillEllipseC(g, x, y, r, r, kWhite);
        GraphicsPath ring;
        ring.AddEllipse(x - r, y - r, r * 2.0f, r * 2.0f);
        Stroke(g, ring, kLaceLine, 1.2f);
    }
    // 裙身
    GraphicsPath dress;
    AddClosed(dress, {
        PointF(150.0f, 178.0f), PointF(132.0f, 186.0f), PointF(121.0f, 202.0f),
        PointF(128.0f, 222.0f), PointF(140.0f, 236.0f), PointF(124.0f, 254.0f),
        PointF(111.0f, 268.0f), PointF(120.0f, 276.0f), PointF(146.0f, 281.0f),
        PointF(170.0f, 283.5f), PointF(194.0f, 281.0f), PointF(220.0f, 276.0f),
        PointF(229.0f, 268.0f), PointF(216.0f, 254.0f), PointF(200.0f, 236.0f),
        PointF(212.0f, 222.0f), PointF(219.0f, 202.0f), PointF(208.0f, 186.0f),
        PointF(190.0f, 178.0f),
    }, 0.5f);
    FillVGrad(g, dress, 178.0f, 285.0f, kDressMid, kDressBot);
    // 胸前上缘略亮
    GraphicsPath glow;
    AddClosed(glow, {
        PointF(150.0f, 180.0f), PointF(136.0f, 190.0f), PointF(130.0f, 204.0f),
        PointF(154.0f, 212.0f), PointF(186.0f, 212.0f), PointF(210.0f, 204.0f),
        PointF(204.0f, 190.0f), PointF(190.0f, 180.0f),
    }, 0.45f);
    FillVGrad(g, glow, 178.0f, 212.0f, kDressTop, C(0, 58, 70, 112));
    Stroke(g, dress, C(220, 20, 25, 48), 2.0f);
    // 裙摆褶线
    {
        GraphicsPath f1; AddOpen(f1, { PointF(142.0f, 238.0f), PointF(128.0f, 256.0f), PointF(118.0f, 270.0f) }, 0.5f);
        Stroke(g, f1, C(110, 20, 26, 50), 2.0f);
        GraphicsPath f2; AddOpen(f2, { PointF(198.0f, 238.0f), PointF(212.0f, 256.0f), PointF(222.0f, 270.0f) }, 0.5f);
        Stroke(g, f2, C(110, 20, 26, 50), 2.0f);
        GraphicsPath f3; AddOpen(f3, { PointF(170.0f, 242.0f), PointF(170.0f, 262.0f), PointF(170.0f, 280.0f) }, 0.5f);
        Stroke(g, f3, C(70, 20, 26, 50), 2.0f);
    }
    // 金色滚边
    {
        GraphicsPath trim; AddOpen(trim, { PointF(118.0f, 267.0f), PointF(144.0f, 276.0f), PointF(170.0f, 278.5f),
                                   PointF(196.0f, 276.0f), PointF(222.0f, 267.0f) }, 0.5f);
        Stroke(g, trim, kGold, 2.2f);
        GraphicsPath trim2; AddOpen(trim2, { PointF(131.0f, 232.0f), PointF(136.0f, 240.0f), PointF(142.0f, 247.0f) }, 0.5f);
        Stroke(g, trim2, C(180, 218, 178, 108), 1.6f);
        GraphicsPath trim3; AddOpen(trim3, { PointF(209.0f, 232.0f), PointF(204.0f, 240.0f), PointF(198.0f, 247.0f) }, 0.5f);
        Stroke(g, trim3, C(180, 218, 178, 108), 1.6f);
    }
    // 裙上金色小蝴蝶结（左右各一）
    for (int side = 0; side < 2; ++side) {
        const float bx = side == 0 ? 139.0f : 201.0f;
        const float by = 249.0f;
        GraphicsPath bw;
        AddClosed(bw, { PointF(bx - 1.5f, by), PointF(bx - 9.0f, by - 6.0f), PointF(bx - 9.5f, by + 4.0f),
                        PointF(bx - 1.0f, by + 1.5f) }, 0.4f);
        FillSolid(g, bw, kGold);
        GraphicsPath bw2;
        AddClosed(bw2, { PointF(bx + 1.5f, by), PointF(bx + 9.0f, by - 6.0f), PointF(bx + 9.5f, by + 4.0f),
                         PointF(bx + 1.0f, by + 1.5f) }, 0.4f);
        FillSolid(g, bw2, kGold);
        FillEllipseC(g, bx, by + 0.5f, 2.4f, 2.6f, kGoldLight);
        // 蝴蝶结飘带
        Stroke(g, Open({ PointF(bx - 2.0f, by + 2.0f), PointF(bx - 6.0f, by + 10.0f) }, 0.3f), kGold, 2.0f);
        Stroke(g, Open({ PointF(bx + 2.0f, by + 2.0f), PointF(bx + 6.0f, by + 10.0f) }, 0.3f), kGold, 2.0f);
    }
    // 裙上金色小星点
    for (int i = 0; i < 6; ++i) {
        static const float px[6] = { 124.0f, 146.0f, 192.0f, 214.0f, 160.0f, 180.0f };
        static const float py[6] = { 242.0f, 253.0f, 253.0f, 242.0f, 225.0f, 225.0f };
        FillEllipseC(g, px[i], py[i], 1.2f, 1.2f, C(180, 230, 196, 124));
    }
}

// 白色围裙（蕾丝边 + 小鲸鱼刺绣）
static void DrawApron(Graphics& g, const Pose& p) {
    // 蕾丝花边小圆
    struct LacePt { float x, y; };
    static const LacePt pts[] = {
        { 136.0f, 250.0f }, { 131.0f, 259.0f }, { 127.0f, 268.0f }, { 131.0f, 274.0f },
        { 142.0f, 277.0f }, { 154.0f, 279.0f }, { 170.0f, 280.5f }, { 186.0f, 279.0f },
        { 198.0f, 277.0f }, { 209.0f, 274.0f }, { 213.0f, 268.0f }, { 209.0f, 259.0f },
        { 204.0f, 250.0f },
    };
    for (size_t i = 0; i < sizeof(pts) / sizeof(pts[0]); ++i) {
        FillEllipseC(g, pts[i].x, pts[i].y, 5.4f, 5.4f, kWhite);
        GraphicsPath ring;
        ring.AddEllipse(pts[i].x - 5.4f, pts[i].y - 5.4f, 10.8f, 10.8f);
        Stroke(g, ring, kLaceLine, 1.1f);
    }
    // 围裙主体
    GraphicsPath apron;
    AddClosed(apron, {
        PointF(150.0f, 197.0f), PointF(190.0f, 197.0f), PointF(199.0f, 220.0f),
        PointF(205.0f, 246.0f), PointF(210.0f, 266.0f), PointF(196.0f, 272.0f),
        PointF(170.0f, 274.5f), PointF(144.0f, 272.0f), PointF(130.0f, 266.0f),
        PointF(135.0f, 246.0f), PointF(141.0f, 220.0f),
    }, 0.5f);
    FillVGrad(g, apron, 197.0f, 276.0f, kApronTop, kApronBot);
    Stroke(g, apron, kLaceLine, 1.5f);
    // 围裙上的褶皱阴影
    Stroke(g, Open({ PointF(146.0f, 208.0f), PointF(143.0f, 232.0f), PointF(139.0f, 256.0f) }, 0.5f), C(110, 178, 198, 226), 2.2f);
    Stroke(g, Open({ PointF(194.0f, 208.0f), PointF(197.0f, 232.0f), PointF(201.0f, 256.0f) }, 0.5f), C(110, 178, 198, 226), 2.2f);
    // ---- 围裙上的小鲸鱼刺绣（胖身体 + 白肚皮 + 翘尾 + 水花）
    {
        const float bob = 0.45f * std::sin(p.t * 2.4f) * p.amp;
        const float wx = 170.0f, wy = 241.0f + bob;
        GraphicsPath body;
        AddClosed(body, {
            PointF(wx - 13.0f, wy + 1.0f), PointF(wx - 8.0f, wy - 6.0f), PointF(wx + 3.0f, wy - 7.0f),
            PointF(wx + 11.0f, wy - 3.0f), PointF(wx + 13.0f, wy + 3.0f), PointF(wx + 6.0f, wy + 7.0f),
            PointF(wx - 6.0f, wy + 6.5f),
        }, 0.55f);
        FillSolid(g, body, C(255, 62, 108, 182));
        // 白肚皮
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(wx - 8.0f, wy + 3.5f), PointF(wx + 1.0f, wy + 4.0f), PointF(wx + 8.0f, wy + 2.0f),
            PointF(wx + 6.0f, wy + 6.5f), PointF(wx - 5.0f, wy + 6.5f),
        }, 0.5f);
        FillSolid(g, belly, C(240, 222, 240, 252));
        // 翘起的尾巴
        GraphicsPath tail;
        AddClosed(tail, { PointF(wx + 9.0f, wy - 2.0f), PointF(wx + 15.0f, wy - 8.0f), PointF(wx + 19.5f, wy - 9.0f),
                          PointF(wx + 16.0f, wy - 3.5f), PointF(wx + 12.0f, wy + 1.0f) }, 0.45f);
        FillSolid(g, tail, C(255, 62, 108, 182));
        // 眼睛
        FillEllipseC(g, wx - 6.2f, wy - 1.4f, 1.4f, 1.5f, C(255, 26, 42, 82));
        // 头顶水花
        GraphicsPath sp; AddOpen(sp, { PointF(wx - 1.0f, wy - 7.5f), PointF(wx - 2.5f, wy - 11.5f), PointF(wx - 5.0f, wy - 12.5f) }, 0.5f);
        Stroke(g, sp, C(220, 70, 126, 196), 1.6f);
        GraphicsPath sp2; AddOpen(sp2, { PointF(wx - 1.0f, wy - 7.5f), PointF(wx + 1.0f, wy - 12.0f), PointF(wx + 3.5f, wy - 13.0f) }, 0.5f);
        Stroke(g, sp2, C(220, 70, 126, 196), 1.6f);
        // 小水珠
        FillEllipseC(g, 178.0f, wy - 15.0f + std::sin(p.t * 3.1f) * 1.2f, 1.3f, 1.3f, C(200, 90, 148, 212));
    }
}

// 袖子 / 手臂 / 咖啡杯 / 手
static void DrawArmsAndCup(Graphics& g, const Pose& p) {
    const float armY = p.arm * 2.6f;
    // 围裙肩带
    Stroke(g, Open({ PointF(150.0f, 198.0f), PointF(146.0f, 186.0f), PointF(152.0f, 178.0f) }, 0.5f), kApronTop, 6.0f);
    Stroke(g, Open({ PointF(190.0f, 198.0f), PointF(194.0f, 186.0f), PointF(188.0f, 178.0f) }, 0.5f), kApronTop, 6.0f);
    Stroke(g, Open({ PointF(150.0f, 198.0f), PointF(146.0f, 186.0f), PointF(152.0f, 178.0f) }, 0.5f), kLaceLine, 1.0f);
    Stroke(g, Open({ PointF(190.0f, 198.0f), PointF(194.0f, 186.0f), PointF(188.0f, 178.0f) }, 0.5f), kLaceLine, 1.0f);

    // ---- 咖啡杯（先画杯，再画手把杯子捧住）
    {
        const float cx = 170.0f, top = 207.0f + armY, bot = 239.0f + armY;
        // 热气
        if (p.steamOn) {
            for (int i = 0; i < 2; ++i) {
                const float ph = p.t * 2.2f + (float)i * 1.9f;
                const float hx = cx - 6.0f + (float)i * 13.0f;
                const float a = p.steam * (0.45f + 0.35f * std::sin(ph * 0.7f));
                if (a > 0.05f) {
                    const float wob = std::sin(ph) * 3.0f;
                    GraphicsPath st; AddOpen(st, { PointF(hx, top - 4.0f), PointF(hx + wob, top - 13.0f),
                                             PointF(hx - wob * 0.8f, top - 23.0f) }, 0.6f);
                    Stroke(g, st, C((int)(Sat(a, 0.0f, 1.0f) * 190.0f), 255, 255, 255), 2.4f);
                }
            }
        }
        // 杯身
        GraphicsPath cup; AddRoundRect(cup, cx - 16.5f, top, 33.0f, bot - top, 5.5f);
        FillVGrad(g, cup, top, bot, C(255, 255, 253, 249), C(255, 226, 232, 242));
        Stroke(g, cup, C(180, 168, 182, 206), 1.4f);
        // 杯身阴影与竖条装饰
        Stroke(g, Open({ PointF(cx + 10.0f, top + 7.0f), PointF(cx + 10.5f, (top + bot) * 0.5f), PointF(cx + 9.0f, bot - 6.0f) }, 0.5f),
               C(120, 168, 182, 208), 2.4f);
        // 把手（右侧）
        GraphicsPath handle;
        handle.AddArc(cx + 12.0f, top + 9.0f, 14.0f, 16.0f, -80.0f, 200.0f);
        Stroke(g, handle, C(255, 214, 222, 236), 4.2f);
        Stroke(g, handle, C(170, 160, 176, 202), 1.2f);
        // 杯口
        FillEllipseC(g, cx, top + 0.5f, 16.5f, 5.2f, kWhite);
        GraphicsPath rim;
        rim.AddEllipse(cx - 16.5f, top - 4.7f, 33.0f, 10.4f);
        Stroke(g, rim, C(180, 168, 182, 206), 1.3f);
        // 咖啡液面（轻轻晃动）
        const float cw = 1.0f + 0.03f * std::sin(p.t * 2.8f) * p.amp;
        FillEllipseC(g, cx, top + 1.2f, 12.5f * cw, 3.4f, C(255, 168, 106, 58));
        FillEllipseC(g, cx - 2.0f, top + 0.6f, 7.5f * cw, 1.7f, C(180, 226, 178, 132));
        FillEllipseC(g, cx + 5.0f, top + 1.8f, 2.2f, 0.9f, C(160, 246, 228, 200));
        // 杯身小鲸鱼 logo
        FillEllipseC(g, cx - 2.0f, top + 16.0f, 5.6f, 3.6f, C(210, 88, 134, 198));
        FillEllipseC(g, cx - 2.0f, top + 17.6f, 4.4f, 2.0f, C(220, 236, 244, 252));
        FillEllipseC(g, cx - 5.0f, top + 15.0f, 0.9f, 0.9f, C(255, 30, 48, 92));
        Stroke(g, Open({ PointF(cx + 3.0f, top + 14.5f), PointF(cx + 6.0f, top + 11.5f), PointF(cx + 8.0f, top + 12.2f) }, 0.45f),
               C(230, 88, 134, 198), 1.6f);
    }
    // ---- 左右袖子（泡泡袖）与手
    for (int side = 0; side < 2; ++side) {
        const float dir = side == 0 ? -1.0f : 1.0f;
        const float sx = 170.0f + dir * 36.0f;
        const float sy = 199.0f + armY * 0.3f;
        GraphicsPath slv;
        AddClosed(slv, {
            PointF(sx + dir * -15.0f, sy - 13.0f), PointF(sx + dir * 4.0f, sy - 16.0f),
            PointF(sx + dir * 17.0f, sy - 6.0f), PointF(sx + dir * 18.0f, sy + 8.0f),
            PointF(sx + dir * 6.0f, sy + 16.0f), PointF(sx + dir * -10.0f, sy + 12.0f),
            PointF(sx + dir * -18.0f, sy),
        }, 0.55f);
        FillVGrad(g, slv, sy - 16.0f, sy + 16.0f, kDressLight, kDressMid);
        Stroke(g, slv, C(210, 20, 25, 48), 1.8f);
        // 袖口白边（小圆花边）
        for (int k = -1; k <= 1; ++k) {
            FillEllipseC(g, sx + dir * 8.0f + (float)k * 6.0f * 0.8f, sy + 15.5f + (float)k * 1.2f,
                         4.4f, 4.4f, kWhite);
        }
        // 前臂（肤色）
        GraphicsPath arm;
        AddClosed(arm, {
            PointF(sx + dir * 2.0f, sy + 8.0f), PointF(sx + dir * 11.0f, sy + 20.0f),
            PointF(sx + dir * 6.0f, sy + 34.0f), PointF(sx + dir * -6.0f, sy + 31.0f),
            PointF(sx + dir * -9.0f, sy + 18.0f),
        }, 0.5f);
        FillVGrad(g, arm, sy + 6.0f, sy + 36.0f, kSkinTop, kSkinBot);
        Stroke(g, arm, kSkinLine, 1.3f);
        // 袖口金边
        Stroke(g, Open({ PointF(sx + dir * -7.0f, sy + 13.0f), PointF(sx + dir * 8.0f, sy + 18.0f) }, 0.3f), kGold, 1.8f);
    }
    // 双手（捧在杯子两侧，随 arm 一起动）
    for (int side = 0; side < 2; ++side) {
        const float dir = side == 0 ? -1.0f : 1.0f;
        const float hx = 170.0f + dir * 19.0f;
        const float hy = 228.0f + armY;
        GraphicsPath hand;
        AddClosed(hand, {
            PointF(hx + dir * -8.0f, hy - 2.0f), PointF(hx + dir * -2.0f, hy - 8.0f),
            PointF(hx + dir * 7.0f, hy - 6.0f), PointF(hx + dir * 9.0f, hy + 2.0f),
            PointF(hx + dir * 3.0f, hy + 8.0f), PointF(hx + dir * -6.0f, hy + 6.0f),
        }, 0.55f);
        FillVGrad(g, hand, hy - 8.0f, hy + 9.0f, kSkinTop, kSkinBot);
        Stroke(g, hand, kSkinLine, 1.4f);
        // 手指分缝
        Stroke(g, Open({ PointF(hx + dir * 1.0f, hy - 5.0f), PointF(hx + dir * 4.0f, hy - 1.0f),
                         PointF(hx + dir * 3.0f, hy + 4.0f) }, 0.5f), kSkinLine, 1.2f);
    }
}

// 单只眼睛
static void DrawEye(Graphics& g, float cx, float cy, float dir, const Pose& p) {
    // dir: -1 左眼（外眼角在左），+1 右眼
    if (p.happy > 0.5f) {
        GraphicsPath a; AddOpen(a, { PointF(cx - 14.0f, cy + 5.0f), PointF(cx, cy - 10.0f), PointF(cx + 14.0f, cy + 5.0f) }, 0.55f);
        Stroke(g, a, C(255, 38, 40, 70), 4.6f);
        return;
    }
    if (p.sleep > 0.5f) {
        GraphicsPath a; AddOpen(a, { PointF(cx - 14.0f, cy - 1.0f), PointF(cx, cy + 7.0f), PointF(cx + 14.0f, cy - 1.0f) }, 0.55f);
        Stroke(g, a, C(255, 38, 40, 70), 4.2f);
        return;
    }
    const float open = Sat(1.0f - p.blink, 0.0f, 1.0f);
    const float lx = p.lookX * 3.4f, ly = p.lookY * 2.6f;
    const float rx = 17.6f, ry = 20.0f;
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.ScaleTransform(1.0f, std::max(0.10f, open));
    g.TranslateTransform(-cx, -cy);

    // 眼白
    GraphicsPath sclera;
    sclera.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
    FillSolid(g, sclera, C(255, 253, 252, 250));

    // 眼白内部裁剪，画虹膜
    g.SetClip(&sclera, CombineModeIntersect);
    {
        const float ix = cx + lx, iy = cy + 1.5f + ly;
        GraphicsPath iris;
        iris.AddEllipse(ix - 15.0f, iy - 18.4f, 30.0f, 36.8f);
        FillVGrad(g, iris, iy - 18.4f, iy + 18.4f, C(255, 36, 66, 142), C(255, 110, 182, 238));
        // 虹膜下半亮环
        GraphicsPath low;
        low.AddEllipse(ix - 10.5f, iy + 1.0f, 21.0f, 13.0f);
        FillSolid(g, low, C(110, 186, 234, 255));
        // 竖向纹理
        for (int k = -2; k <= 2; ++k) {
            if (k == 0) continue;
            GraphicsPath ray; AddOpen(ray, { PointF(ix + (float)k * 1.6f, iy + 6.0f), PointF(ix + (float)k * 5.4f, iy + 16.0f) }, 0.3f);
            Stroke(g, ray, C(80, 40, 70, 140), 1.6f);
        }
        // 瞳孔
        FillEllipseC(g, ix, iy - 0.5f, 7.2f, 9.0f, C(255, 20, 34, 70));
        FillEllipseC(g, ix, iy + 8.0f, 8.5f, 4.6f, C(150, 190, 234, 255));
        // 虹膜描边
        GraphicsPath ring;
        ring.AddEllipse(ix - 15.0f, iy - 18.4f, 30.0f, 36.8f);
        Stroke(g, ring, C(230, 26, 44, 92), 2.2f);
        // 高光
        FillEllipseC(g, ix - 5.4f, iy - 8.6f, 5.0f, 5.6f, kWhite);
        FillEllipseC(g, ix + 6.6f, iy + 7.6f, 2.5f, 2.5f, C(235, 255, 255, 255));
        FillEllipseC(g, ix - 8.6f, iy + 4.2f, 1.5f, 1.6f, C(200, 255, 255, 255));
    }
    g.Restore(st);

    // 上睫毛（粗弧线 + 外眼角小翘）
    {
        GraphicsPath lash; AddOpen(lash, { PointF(cx - dir * -18.0f + dir * 0.0f, cy - 3.0f),
                                   PointF(cx - 15.0f, cy - 17.0f), PointF(cx, cy - 22.5f),
                                   PointF(cx + 15.0f, cy - 17.0f), PointF(cx + 18.0f, cy - 3.0f) }, 0.55f);
        Stroke(g, lash, C(255, 34, 38, 68), 4.2f);
        // 外眼角睫毛翘起
        const float ox = cx + dir * 17.0f;
        GraphicsPath flick;
        AddClosed(flick, { PointF(ox - dir * 5.0f, cy - 9.0f), PointF(ox + dir * 6.0f, cy - 13.0f),
                           PointF(ox + dir * 1.0f, cy - 4.0f) }, 0.35f);
        FillSolid(g, flick, C(255, 34, 38, 68));
        // 下睫毛
        GraphicsPath lower; AddOpen(lower, { PointF(cx - 11.0f, cy + 17.5f), PointF(cx, cy + 20.5f), PointF(cx + 11.0f, cy + 17.5f) }, 0.5f);
        Stroke(g, lower, C(150, 100, 106, 148), 1.5f);
    }
}

// 头部（脸、五官、刘海、侧发、发箍、耳鳍、蝴蝶结、呆毛）
static void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    const float t = p.t;
    const float br = p.breath ? std::sin(t * 2.1f) : 0.0f;

    // ---- 鲸鳍耳（在脸和侧发后面；会随 fin 扇动）
    for (int side = 0; side < 2; ++side) {
        const float dir = side == 0 ? -1.0f : 1.0f;
        GraphicsState st = g.Save();
        const float bx = 170.0f + dir * 58.0f, by = 150.0f;
        g.TranslateTransform(bx, by);
        g.RotateTransform(dir * p.fin * 5.0f + dir * (0.8f * std::sin(t * 1.35f) * p.amp));
        g.TranslateTransform(-bx, -by);
        auto mx = [dir](float x) { return 170.0f + dir * (170.0f - x); };
        GraphicsPath ear;
        AddClosed(ear, {
            PointF(mx(119.0f), 140.0f), PointF(mx(98.0f), 133.0f), PointF(mx(72.0f), 136.0f),
            PointF(mx(50.0f), 148.0f), PointF(mx(55.0f), 162.0f), PointF(mx(82.0f), 166.0f),
            PointF(mx(111.0f), 160.0f),
        }, 0.55f);
        FillDGrad(g, ear, mx(120.0f), 134.0f, mx(50.0f), 166.0f, kFinTop, kFinBot);
        Stroke(g, ear, C(200, 30, 44, 86), 2.0f);
        // 鳍面高光条 + 浅色腹面 + 鳍根折痕
        GraphicsPath earHl; AddOpen(earHl, { PointF(mx(104.0f), 142.0f), PointF(mx(80.0f), 140.0f), PointF(mx(60.0f), 148.0f) }, 0.5f);
        Stroke(g, earHl, C(120, 120, 156, 212), 2.4f);
        GraphicsPath und; AddOpen(und, { PointF(mx(57.0f), 159.0f), PointF(mx(82.0f), 162.0f), PointF(mx(109.0f), 156.0f) }, 0.5f);
        Stroke(g, und, kFinBelly, 2.6f);
        GraphicsPath fold; AddOpen(fold, { PointF(mx(112.0f), 144.0f), PointF(mx(100.0f), 150.0f), PointF(mx(108.0f), 156.0f) }, 0.5f);
        Stroke(g, fold, C(140, 190, 210, 240), 1.8f);
        g.Restore(st);
    }

    // ---- 脸
    GraphicsPath face;
    AddClosed(face, {
        PointF(170.0f, 74.0f), PointF(206.0f, 82.0f), PointF(227.0f, 106.0f),
        PointF(228.0f, 136.0f), PointF(210.0f, 162.0f), PointF(187.0f, 176.0f),
        PointF(170.0f, 179.0f), PointF(153.0f, 176.0f), PointF(130.0f, 162.0f),
        PointF(112.0f, 136.0f), PointF(113.0f, 106.0f), PointF(134.0f, 82.0f),
    }, 0.5f);
    FillVGrad(g, face, 74.0f, 180.0f, kSkinTop, kSkinBot);
    Stroke(g, face, kSkinLine, 1.6f);

    // 腮红（在眼睛下面、脸的两侧）
    for (int side = 0; side < 2; ++side) {
        const float bx = side == 0 ? 122.0f : 218.0f;
        FillEllipseC(g, bx, 154.0f, 12.5f, 6.2f, C(105, 255, 150, 156));
        FillEllipseC(g, bx, 154.0f, 7.5f, 3.6f, C(90, 255, 120, 132));
        for (int k = -1; k <= 1; ++k) {
            Stroke(g, Open({ PointF(bx + (float)k * 4.2f - 1.4f, 151.0f), PointF(bx + (float)k * 4.2f + 1.4f, 157.0f) }, 0.2f),
                   C(140, 244, 128, 140), 1.4f);
        }
    }

    // ---- 鼻子
    Stroke(g, Open({ PointF(168.6f, 147.0f), PointF(170.0f, 148.4f), PointF(171.4f, 147.0f) }, 0.4f),
           C(200, 222, 156, 140), 1.8f);

    // ---- 嘴巴（随呼吸/张嘴/开心变化）
    {
        const float open = Sat(0.78f + 0.20f * br * p.amp + 0.5f * p.mouth + 0.22f * p.happy, 0.35f, 1.6f);
        if (p.sleep > 0.5f) {
            FillEllipseC(g, 170.0f, 165.0f, 4.0f, 3.4f, C(255, 140, 70, 90));
        } else {
            const float w = 1.0f + 0.16f * p.happy;
            GraphicsState st = g.Save();
            g.TranslateTransform(170.0f, 159.0f);
            g.ScaleTransform(w, open);
            g.TranslateTransform(-170.0f, -159.0f);
            GraphicsPath m;
            AddClosed(m, {
                PointF(155.0f, 157.0f), PointF(170.0f, 157.6f), PointF(185.0f, 157.0f),
                PointF(180.0f, 168.0f), PointF(170.0f, 173.5f), PointF(160.0f, 168.0f),
            }, 0.45f);
            FillSolid(g, m, C(255, 158, 66, 86));
            // 口腔深色 + 舌头
            GraphicsPath inner;
            AddClosed(inner, {
                PointF(161.0f, 159.0f), PointF(179.0f, 159.0f), PointF(174.0f, 166.0f), PointF(166.0f, 166.0f),
            }, 0.5f);
            FillSolid(g, inner, C(190, 110, 38, 58));
            GraphicsPath tongue;
            tongue.AddEllipse(162.2f, 164.6f, 15.6f, 8.0f);
            FillSolid(g, tongue, C(255, 242, 144, 158));
            Stroke(g, m, C(220, 122, 48, 68), 1.8f);
            g.Restore(st);
        }
    }

    // ---- 眼睛（先画，再让刘海压住一点点上缘）
    DrawEye(g, 141.0f, 134.0f, -1.0f, p);
    DrawEye(g, 199.0f, 134.0f, 1.0f, p);

    // ---- 眉毛
    {
        const float browDy = p.sleep > 0.5f ? 2.5f : 0.0f;
        Stroke(g, Open({ PointF(126.0f, 107.0f + browDy), PointF(139.0f, 102.0f + browDy), PointF(153.0f, 104.0f + browDy) }, 0.5f),
               C(190, 68, 86, 138), 2.6f);
        Stroke(g, Open({ PointF(187.0f, 104.0f + browDy), PointF(201.0f, 102.0f + browDy), PointF(214.0f, 107.0f + browDy) }, 0.5f),
               C(190, 68, 86, 138), 2.6f);
    }

    // ---- 刘海（头顶发盖 + 尖尖的碎发）
    {
        GraphicsPath bang;
        AddClosed(bang, {
            PointF(110.0f, 134.0f), PointF(108.0f, 106.0f), PointF(120.0f, 80.0f),
            PointF(142.0f, 62.0f), PointF(170.0f, 54.0f), PointF(198.0f, 62.0f),
            PointF(220.0f, 80.0f), PointF(232.0f, 106.0f), PointF(230.0f, 134.0f),
            // 下缘：从左到右一排尖尖的碎发
            PointF(220.0f, 116.0f), PointF(212.0f, 128.0f), PointF(204.0f, 112.0f),
            PointF(194.0f, 126.0f), PointF(184.0f, 112.0f), PointF(172.0f, 128.0f),
            PointF(162.0f, 112.0f), PointF(150.0f, 127.0f), PointF(140.0f, 112.0f),
            PointF(130.0f, 128.0f), PointF(120.0f, 114.0f),
        }, 0.38f);
        FillVGrad(g, bang, 54.0f, 132.0f, C(255, 60, 82, 142), C(255, 84, 118, 184));
        Stroke(g, bang, kHairLine, 1.8f);
        // 发丝高光（两道弧形亮带）
        GraphicsPath sh1; AddOpen(sh1, { PointF(124.0f, 100.0f), PointF(140.0f, 82.0f), PointF(164.0f, 74.0f) }, 0.55f);
        Stroke(g, sh1, kHairShine, 5.0f);
        GraphicsPath sh2; AddOpen(sh2, { PointF(180.0f, 74.0f), PointF(202.0f, 82.0f), PointF(218.0f, 98.0f) }, 0.55f);
        Stroke(g, sh2, kHairShine, 4.2f);
        GraphicsPath sh3; AddOpen(sh3, { PointF(132.0f, 104.0f), PointF(146.0f, 90.0f), PointF(162.0f, 84.0f) }, 0.55f);
        Stroke(g, sh3, C(110, 214, 234, 255), 2.2f);
        // 分缝线
        Stroke(g, Open({ PointF(172.0f, 56.0f), PointF(170.0f, 76.0f), PointF(167.0f, 94.0f) }, 0.5f), C(150, 40, 56, 104), 1.8f);
        Stroke(g, Open({ PointF(158.0f, 96.0f), PointF(156.0f, 106.0f), PointF(155.0f, 113.0f) }, 0.5f), C(130, 40, 56, 104), 1.5f);
        Stroke(g, Open({ PointF(184.0f, 96.0f), PointF(186.0f, 106.0f), PointF(187.0f, 113.0f) }, 0.5f), C(130, 40, 56, 104), 1.5f);
    }

    // ---- 脸颊两侧的长侧发（垂到肩下，发梢随 hairSway 飘动）
    for (int side = 0; side < 2; ++side) {
        const float dir = side == 0 ? -1.0f : 1.0f;
        auto mx = [dir](float x) { return 170.0f + dir * (170.0f - x); };
        const float sw = hairSway * (side == 0 ? 1.0f : 0.85f);
        GraphicsPath lock;
        AddClosed(lock, {
            PointF(mx(114.0f), 96.0f), PointF(mx(99.0f), 124.0f), PointF(mx(89.0f), 152.0f),
            PointF(mx(91.0f + sw * 1.5f), 180.0f), PointF(mx(83.0f + sw * 4.5f), 207.0f),
            PointF(mx(69.0f + sw * 8.0f), 231.0f), PointF(mx(53.0f + sw * 12.0f), 247.0f),
            PointF(mx(69.0f + sw * 9.5f), 238.0f), PointF(mx(89.0f + sw * 6.5f), 219.0f),
            PointF(mx(103.0f + sw * 3.5f), 196.0f), PointF(mx(108.0f + sw * 1.5f), 170.0f),
            PointF(mx(106.0f), 146.0f), PointF(mx(116.0f), 120.0f), PointF(mx(126.0f), 100.0f),
        }, 0.5f);
        FillVGrad(g, lock, 96.0f, 250.0f, C(255, 56, 78, 138), C(255, 108, 150, 206));
        {
            // 发梢浅蓝渐变（裁剪后叠加，避免硬边色块）
            GraphicsState stt = g.Save();
            g.SetClip(&lock, CombineModeIntersect);
            LinearGradientBrush tg(PointF(0.0f, 186.0f), PointF(0.0f, 250.0f), C(0, 130, 174, 226), C(225, 172, 212, 246));
            g.FillRectangle(&tg, 30.0f, 186.0f, 280.0f, 70.0f);
            g.Restore(stt);
        }
        Stroke(g, lock, kHairLine, 1.7f);
        // 发丝线
        Stroke(g, Open({ PointF(mx(108.0f), 116.0f), PointF(mx(100.0f + sw * 1.2f), 158.0f),
                         PointF(mx(92.0f + sw * 4.0f), 198.0f), PointF(mx(74.0f + sw * 9.0f), 234.0f) }, 0.5f),
               C(120, 36, 52, 100), 1.9f);
        Stroke(g, Open({ PointF(mx(112.0f), 132.0f), PointF(mx(98.0f), 146.0f), PointF(mx(96.0f), 164.0f) }, 0.5f),
               C(130, 160, 198, 238), 2.0f);
    }

    // ---- 女仆发箍（白色荷叶边）
    {
        const float hx = 170.0f, hy = 116.0f;
        const float R = 62.0f;
        // 外层扇贝花边
        const int kFrills = 9;
        for (int i = 0; i < kFrills; ++i) {
            const float u = (float)i / (float)(kFrills - 1);
            const float a = (204.0f + u * 132.0f) * 3.1415926f / 180.0f;
            const float fx = hx + std::cos(a) * R;
            const float fy = hy + std::sin(a) * R;
            FillEllipseC(g, fx, fy, 11.0f, 11.0f, kWhite);
            GraphicsPath ring;
            ring.AddEllipse(fx - 11.0f, fy - 11.0f, 22.0f, 22.0f);
            Stroke(g, ring, C(220, 190, 204, 228), 1.5f);
            // 花边内的小圆
            FillEllipseC(g, fx, fy, 5.4f, 5.4f, C(110, 208, 220, 242));
        }
        // 发箍主体
        GraphicsPath band;
        band.AddArc(hx - 53.0f, hy - 53.0f, 106.0f, 106.0f, 198.0f, 144.0f);
        {
            Pen pen(C(255, 250, 252, 255), 17.0f);
            pen.SetStartCap(LineCapRound);
            pen.SetEndCap(LineCapRound);
            g.DrawPath(&pen, &band);
        }
        GraphicsPath bandEdge;
        bandEdge.AddArc(hx - 44.0f, hy - 44.0f, 88.0f, 88.0f, 198.0f, 144.0f);
        Stroke(g, bandEdge, C(150, 188, 202, 228), 1.8f);
        // 发箍上的小蓝点装饰
        for (int i = 0; i < 5; ++i) {
            const float u = (float)i / 4.0f;
            const float a = (216.0f + u * 108.0f) * 3.1415926f / 180.0f;
            FillEllipseC(g, hx + std::cos(a) * 53.0f, hy + std::sin(a) * 53.0f, 1.8f, 1.8f, C(200, 96, 134, 206));
        }
    }

    // ---- 蓝色蝴蝶结（发箍右侧）
    {
        const float bx = 244.0f, by = 118.0f;
        const float wob = 1.6f * std::sin(t * 2.2f) * p.amp;
        GraphicsPath tail1;
        AddClosed(tail1, { PointF(bx - 2.0f, by + 5.0f), PointF(bx - 12.0f + wob, by + 24.0f),
                           PointF(bx - 5.0f, by + 25.0f), PointF(bx + 2.0f, by + 6.0f) }, 0.4f);
        FillSolid(g, tail1, kBowBot);
        GraphicsPath tail2;
        AddClosed(tail2, { PointF(bx + 4.0f, by + 5.0f), PointF(bx + 12.0f - wob, by + 23.0f),
                           PointF(bx + 6.0f, by + 24.0f), PointF(bx + 1.0f, by + 6.0f) }, 0.4f);
        FillSolid(g, tail2, kBowBot);
        GraphicsPath w1;
        AddClosed(w1, { PointF(bx - 2.0f, by), PointF(bx - 18.0f - wob, by - 16.0f), PointF(bx - 26.0f - wob, by - 8.0f),
                        PointF(bx - 16.0f, by + 5.0f), PointF(bx - 3.0f, by + 3.0f) }, 0.5f);
        FillVGrad(g, w1, by - 16.0f, by + 6.0f, kBowTop, kBowBot);
        Stroke(g, w1, kBowLine, 1.7f);
        GraphicsPath w2;
        AddClosed(w2, { PointF(bx + 2.0f, by), PointF(bx + 16.0f + wob, by - 17.0f), PointF(bx + 27.0f + wob, by - 9.0f),
                        PointF(bx + 17.0f, by + 5.0f), PointF(bx + 3.0f, by + 3.0f) }, 0.5f);
        FillVGrad(g, w2, by - 17.0f, by + 6.0f, kBowTop, kBowBot);
        Stroke(g, w2, kBowLine, 1.7f);
        // 蝴蝶结褶皱
        Stroke(g, Open({ PointF(bx - 8.0f, by - 1.0f), PointF(bx - 18.0f - wob, by - 8.0f) }, 0.4f), C(150, 40, 76, 148), 1.6f);
        Stroke(g, Open({ PointF(bx + 8.0f, by - 1.0f), PointF(bx + 18.0f + wob, by - 8.0f) }, 0.4f), C(150, 40, 76, 148), 1.6f);
        // 结
        FillEllipseGradC(g, bx, by + 1.0f, 6.8f, 7.6f, kBowTop, kBowBot);
        GraphicsPath knot;
        knot.AddEllipse(bx - 6.8f, by - 6.6f, 13.6f, 15.2f);
        Stroke(g, knot, kBowLine, 1.7f);
        FillEllipseC(g, bx - 2.0f, by - 2.0f, 2.0f, 2.4f, C(190, 226, 242, 255));
    }

    // ---- 呆毛（头顶翘起的一撮，随动画左右晃）
    {
        const float w = std::sin(t * 2.6f) * p.amp;
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(176.0f, 62.0f), PointF(172.0f + w * 1.5f, 42.0f), PointF(156.0f + w * 4.0f, 26.0f),
            PointF(130.0f + w * 8.0f, 17.0f), PointF(124.0f + w * 8.0f, 23.0f), PointF(146.0f + w * 5.0f, 32.0f),
            PointF(167.0f + w * 2.0f, 47.0f), PointF(188.0f, 60.0f),
        }, 0.55f);
        FillVGrad(g, ah, 17.0f, 64.0f, C(255, 104, 140, 200), C(255, 58, 80, 142));
        Stroke(g, ah, kHairLine, 1.8f);
        Stroke(g, Open({ PointF(170.0f, 44.0f), PointF(152.0f, 28.0f), PointF(132.0f + w * 7.0f, 21.0f) }, 0.5f),
               C(150, 184, 216, 248), 1.8f);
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
    // 以脚底为轴的倾斜 + 起跳压扁/拉长
    g.TranslateTransform(kCX, kBaseY);
    g.RotateTransform(p.tilt);
    g.ScaleTransform(1.0f - p.squash * 0.55f, 1.0f + p.squash);
    g.TranslateTransform(-kCX, -kBaseY);

    // 呼吸：胸口以上轻微上下/鼓动（用整体纵向位移模拟）
    const float bodyDy = br * 1.1f * amp;
    // 头发飘动量（-1..1）
    const float hairSway = p.hairOn ? (p.hair != 0.0f ? p.hair : std::sin(t * 1.6f)) * amp : 0.0f;
    const float tailWag = p.tailOn ? (p.tail != 0.0f ? p.tail : std::sin(t * 2.2f + 0.6f)) * amp : 0.0f;

    // ---- 1. 后发（不用随头部歪太多，只跟着轻轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 180.0f);
        g.RotateTransform(p.headTilt * 0.45f);
        g.TranslateTransform(-170.0f, -180.0f + bodyDy * 0.3f);
        DrawBackHair(g, p, hairSway);
        g.Restore(st);
    }

    // ---- 2. 鲸尾
    DrawTail(g, tailWag);

    // ---- 3. 腿和鞋
    DrawLegs(g, 1.0f);

    // ---- 4. 裙身
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 240.0f);
        g.ScaleTransform(1.0f + 0.012f * br * amp, 1.0f + 0.010f * br * amp);
        g.TranslateTransform(-170.0f, -240.0f + bodyDy * 0.4f);
        DrawDress(g, p);
        DrawApron(g, p);
        DrawArmsAndCup(g, p);
        g.Restore(st);
    }

    // ---- 5. 脖子
    {
        GraphicsPath neck; AddRoundRect(neck, 159.0f, 168.0f + bodyDy * 0.6f, 22.0f, 18.0f, 5.0f);
        FillVGrad(g, neck, 168.0f, 188.0f, C(255, 250, 224, 212), C(255, 240, 202, 184));
        Stroke(g, neck, kSkinLine, 1.3f);
    }

    // ---- 6. 领口荷叶边 + 领结
    {
        const float dy = bodyDy * 0.68f;
        for (int i = 0; i < 5; ++i) {
            const float u = (float)i / 4.0f;
            const float fx = 147.0f + u * 46.0f;
            const float fy = 184.0f + std::sin(u * 3.1415926f) * 6.0f + dy;
            FillEllipseC(g, fx, fy, 6.4f, 6.0f, kWhite);
            GraphicsPath ring;
            ring.AddEllipse(fx - 6.4f, fy - 6.0f, 12.8f, 12.0f);
            Stroke(g, ring, kLaceLine, 1.1f);
        }
        // 领结
        const float bx = 170.0f, by = 192.0f + dy;
        GraphicsPath wing1;
        AddClosed(wing1, { PointF(bx - 2.0f, by), PointF(bx - 18.0f, by - 9.0f), PointF(bx - 20.0f, by + 4.0f),
                           PointF(bx - 3.0f, by + 4.0f) }, 0.45f);
        FillVGrad(g, wing1, by - 9.0f, by + 5.0f, C(255, 52, 62, 104), C(255, 28, 34, 62));
        Stroke(g, wing1, C(210, 16, 20, 38), 1.5f);
        GraphicsPath wing2;
        AddClosed(wing2, { PointF(bx + 2.0f, by), PointF(bx + 18.0f, by - 9.0f), PointF(bx + 20.0f, by + 4.0f),
                           PointF(bx + 3.0f, by + 4.0f) }, 0.45f);
        FillVGrad(g, wing2, by - 9.0f, by + 5.0f, C(255, 52, 62, 104), C(255, 28, 34, 62));
        Stroke(g, wing2, C(210, 16, 20, 38), 1.5f);
        // 蝴蝶结宝石
        FillEllipseGradC(g, bx, by + 0.5f, 5.4f, 5.4f, C(255, 130, 196, 248), C(255, 62, 118, 198));
        GraphicsPath gem;
        gem.AddEllipse(bx - 5.4f, by - 4.9f, 10.8f, 10.8f);
        Stroke(g, gem, C(220, 28, 50, 96), 1.5f);
        FillEllipseC(g, bx - 1.8f, by - 1.6f, 1.6f, 1.6f, C(235, 255, 255, 255));
    }

    // ---- 7. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 186.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-170.0f, -186.0f + bodyDy);
        DrawHead(g, p, hairSway);
        g.Restore(st);
    }

    g.Restore(root);
}

}  // namespace whaleart
