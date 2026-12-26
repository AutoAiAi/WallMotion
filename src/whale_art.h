// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
//
// 本版按全身正面参考立绘（444x517）重新映射到底图：X = 170 + (xr-205)*0.575、Y = 297 - (513-yr)*0.575。
// 关键锚点（画布坐标）：
//   头顶发箍外缘 y≈10（中心 (176,72) rx64 ry62，约 19 瓣白荷叶），左右蓝蝴蝶结 (119,63)/(240,80)
//   脸 x131..220 y54..121；左眼 (163,82) 右眼 (199,81) 虹膜 rx10.5 ry12；嘴 (174,104) 宽26 高15
//   左右耳鳍：左 (82..108, 62..86) / 右 (228..259, 94..122)
//   右臂袖口 (209,160) 手 (216..249, 146..173) / 左臂举起：袖口 (112,86) 手 (81..113, 38..80)
//   领结 (170,124)；腰封 y143..159 金扣 (158..166,148..155)；围裙主面 x130..208 y154..213，荷叶外圈至 x122..218 y150..220
//   鲸鱼刺绣 (169,182) / 裙 x94..238 y151..223，衬裙荷叶底 y≈230；金蝴蝶结 (111,174)/(210,188)
//   左腿 x131..157 y214..300（鞋 137..171, 267..300）/ 右腿抬起：大腿 (176..200,214..244) 鞋 (183..213,250..279)
//   鲸尾：尾根 (203,226) 尾鳍上叶尖 (289,198) 下叶尖 (286,266)；后发左片 (52..118, 88..210) 右片 (210..248, 96..216)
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
    float kick = 0.0f;       // 右腿踢出角度（度，0 = 站立，负值向右踢出）
    float angry = 0.0f;      // 生气鼓脸（>0.5 画 ＞＜ 眼 + 皱眉 + 嘟嘴）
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
inline void StrokePoly(Graphics& g, std::initializer_list<PointF> pts, Color c, float w) {
    std::vector<PointF> v(pts);
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    pen.SetLineJoin(LineJoinRound);
    g.DrawLines(&pen, v.data(), (INT)v.size());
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
// 多停靠点垂直渐变
inline void FillVGradN(Graphics& g, const GraphicsPath& p, float y0, float y1, std::initializer_list<Color> cs) {
    std::vector<Color> v(cs);
    if (v.size() < 2) { if (!v.empty()) FillSolid(g, p, v[0]); return; }
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), v.front(), v.back());
    std::vector<REAL> pos(v.size());
    for (size_t i = 0; i < v.size(); ++i) pos[i] = (REAL)i / (REAL)(v.size() - 1);
    br.SetInterpolationColors(v.data(), pos.data(), (INT)v.size());
    g.FillPath(&br, &p);
}
// 在指定纵向区间叠加一层透明渐变（配合已设置的剪切区，用于发尾青色、暗部等）
inline void OverlayBand(Graphics& g, float y0, float y1, Color c0, Color c1) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), c0, c1);
    br.SetWrapMode(WrapModeTileFlipY);
    g.FillRectangle(&br, -2000.0f, y0, 5000.0f, y1 - y0);
}
// 径向柔光（中心色 → 边缘色，全透明收边请把 c1 的 alpha 设 0）
inline void FillBlob(Graphics& g, float cx, float cy, float rx, float ry, Color c0, Color c1) {
    GraphicsPath p;
    p.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
    PathGradientBrush b(&p);
    b.SetCenterPoint(PointF(cx, cy));
    b.SetCenterColor(c0);
    int cnt = 1;
    b.SetSurroundColors(&c1, &cnt);
    g.FillPath(&b, &p);
}
inline void StrokeArc(Graphics& g, float cx, float cy, float rx, float ry, float startDeg, float sweepDeg, Color c, float w) {
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawArc(&pen, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f, startDeg, sweepDeg);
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

// ================================================================ 配色（取自参考立绘取样）
// 头发（深靛蓝上段 → 亮青蓝发梢）
static const Color kHairTop    = C(255, 66, 90, 152);
static const Color kHairMid    = C(255, 62, 92, 162);
static const Color kHairLow    = C(255, 84, 148, 224);
static const Color kHairTip    = C(255, 112, 190, 244);
static const Color kHairDeep   = C(255, 36, 52, 106);
static const Color kHairLine   = C(232, 24, 34, 70);
static const Color kHairShine  = C(165, 116, 168, 236);
static const Color kHairRidge  = C(185, 150, 204, 250);
// 皮肤
static const Color kSkinTop    = C(255, 255, 241, 230);
static const Color kSkinBot    = C(255, 248, 222, 208);
static const Color kSkinLine   = C(205, 150, 92, 82);
// 服装深藏青
static const Color kDressTop   = C(255, 56, 70, 124);
static const Color kDressMid   = C(255, 43, 55, 104);
static const Color kDressDark  = C(255, 29, 39, 82);
static const Color kDressLine  = C(240, 17, 22, 48);
// 白围裙 / 荷叶
static const Color kApronTop   = C(255, 253, 253, 254);
static const Color kApronBot   = C(255, 234, 236, 242);
static const Color kApronSh    = C(255, 208, 213, 228);
static const Color kLaceLine   = C(200, 118, 126, 158);
static const Color kGold       = C(255, 212, 166, 126);
static const Color kGoldLight  = C(255, 243, 204, 162);
static const Color kGoldDark   = C(240, 152, 108, 82);
// 蓝蝴蝶结
static const Color kBowTop     = C(255, 118, 190, 246);
static const Color kBowMid     = C(255, 78, 162, 232);
static const Color kBowDark    = C(255, 42, 116, 190);
static const Color kBowLine    = C(228, 22, 58, 122);
// 耳鳍
static const Color kFinTop     = C(255, 66, 82, 138);
static const Color kFinBot     = C(255, 40, 52, 100);
static const Color kFinBelly   = C(255, 204, 210, 240);
static const Color kFinBellySh = C(255, 162, 172, 212);
static const Color kFinLine    = C(235, 22, 28, 58);
// 鲸尾
static const Color kTailTop    = C(255, 66, 92, 156);
static const Color kTailMid    = C(255, 52, 76, 138);
static const Color kTailDark   = C(255, 34, 52, 106);
static const Color kTailBelly  = C(255, 200, 205, 236);
static const Color kTailLine   = C(228, 18, 26, 58);
// 鞋
static const Color kShoe       = C(255, 48, 60, 112);
static const Color kShoeDark   = C(255, 28, 37, 80);
static const Color kShoeLine   = C(238, 14, 18, 42);
// 五官
static const Color kLash       = C(255, 20, 20, 38);
static const Color kIrisRim    = C(255, 16, 34, 80);
static const Color kWhaleInk   = C(255, 58, 94, 162);
static const Color kWhaleInkD  = C(255, 38, 66, 126);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 金色线描小蝴蝶结（裙摆两侧）
inline void DrawGoldBow(Graphics& g, float cx, float cy, float s, float rotDeg) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.RotateTransform(rotDeg);
    g.ScaleTransform(s, s);
    // 飘带（两条带尾向右下）
    GraphicsPath t1, t2;
    t1.AddPolygon((const PointF[]){ PointF(-0.8f, 2.0f), PointF(-4.2f, 9.6f), PointF(-1.8f, 8.6f), PointF(0.6f, 10.4f), PointF(1.6f, 2.8f) }, 5);
    t2.AddPolygon((const PointF[]){ PointF(0.6f, 2.0f), PointF(3.0f, 10.0f), PointF(5.0f, 8.4f), PointF(7.4f, 9.4f), PointF(2.8f, 1.6f) }, 5);
    FillSolid(g, t1, C(255, 54, 62, 110));
    FillSolid(g, t2, C(255, 54, 62, 110));
    Stroke(g, t1, C(255, 226, 180, 136), 1.5f);
    Stroke(g, t2, C(255, 226, 180, 136), 1.5f);
    // 两环（空心金线）
    GraphicsPath l, r;
    AddClosed(l, {
        PointF(-0.8f, -0.4f), PointF(-3.6f, -4.6f), PointF(-8.0f, -5.6f), PointF(-10.6f, -2.0f),
        PointF(-9.6f, 2.6f), PointF(-5.4f, 4.2f), PointF(-1.2f, 1.8f)
    }, 0.42f);
    AddClosed(r, {
        PointF(0.8f, -0.4f), PointF(3.6f, -4.6f), PointF(8.0f, -5.6f), PointF(10.6f, -2.0f),
        PointF(9.6f, 2.6f), PointF(5.4f, 4.2f), PointF(1.2f, 1.8f)
    }, 0.42f);
    FillSolid(g, l, C(255, 50, 58, 106));
    FillSolid(g, r, C(255, 50, 58, 106));
    Stroke(g, l, C(255, 226, 180, 136), 1.7f);
    Stroke(g, r, C(255, 226, 180, 136), 1.7f);
    // 环内细折线 + 中心结
    Stroke(g, Open({ PointF(-1.6f, -0.4f), PointF(-5.0f, -2.6f), PointF(-8.6f, -2.4f) }, 0.5f), C(235, 232, 188, 146), 1.1f);
    Stroke(g, Open({ PointF(1.6f, -0.4f), PointF(5.0f, -2.6f), PointF(8.6f, -2.4f) }, 0.5f), C(235, 232, 188, 146), 1.1f);
    FillEllipseC(g, 0.0f, 0.4f, 1.9f, 2.2f, C(255, 238, 196, 152));
    Stroke(g, Open({ PointF(-1.8f, 1.8f), PointF(0.0f, 0.8f), PointF(1.8f, 1.8f) }, 0.5f), C(220, 160, 112, 84), 1.0f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 1. 鲸尾（裙后向右下伸出，厚尾身 + 双叶大尾鳍 + 浅灰紫腹面）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(210.0f, 228.0f);
    g.RotateTransform(wag * 4.0f);
    g.TranslateTransform(-210.0f, -228.0f);

    GraphicsPath tl;
    AddClosed(tl, {
        // 尾身上缘（自裙后向右，缓缓下斜至尾根）
        PointF(192, 219), PointF(201, 220.4f), PointF(212, 223.6f), PointF(224, 227.4f), PointF(236, 231.4f), PointF(246, 235), PointF(251.5f, 236.4f),
        // 尾鳍上叶：宽叶形外缘向上 → 尖端 → 内缘回落尾叉
        PointF(254, 227.6f), PointF(259.6f, 217.6f), PointF(267, 208.4f), PointF(275.4f, 201.4f), PointF(284, 197.4f), PointF(290.4f, 197.0f),
        PointF(293.4f, 200.8f), PointF(294.2f, 208.6f), PointF(292, 218.2f), PointF(287, 227), PointF(280, 234.2f), PointF(270.6f, 238.8f),
        PointF(261, 240.8f), PointF(253.2f, 240.6f),
        // 尾叉内凹 → 宽下叶
        PointF(256.4f, 242.6f), PointF(263.8f, 243.8f), PointF(271.8f, 247.2f), PointF(278.6f, 252.2f), PointF(283.6f, 258.8f), PointF(285.8f, 265.2f),
        PointF(285, 270.4f), PointF(280.4f, 273.4f), PointF(273.6f, 273), PointF(266, 268.8f), PointF(258.6f, 261), PointF(252, 251.6f),
        PointF(246.6f, 245.4f),
        // 尾身下缘（浅色腹面外沿，兜回裙后）
        PointF(237.6f, 250.6f), PointF(224.6f, 253.4f), PointF(211, 252.4f), PointF(199.4f, 247.4f), PointF(192, 238.6f), PointF(188.6f, 228)
    }, 0.40f);
    FillVGradN(g, tl, 198.0f, 272.0f, {
        C(255, 74, 94, 160), C(255, 58, 76, 140), C(255, 44, 60, 120), C(255, 33, 47, 100)
    });

    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    // ---- 尾身腹面：沿尾身下缘的浅灰紫宽带（自裙后一直卷到尾叉）
    {
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(192.6f, 227.6f), PointF(202, 233.4f), PointF(214, 238.6f), PointF(228, 242.8f), PointF(241, 244.6f), PointF(250.4f, 244.2f), PointF(255.4f, 240.8f),
            PointF(252.6f, 250), PointF(240, 253.6f), PointF(225, 254.4f), PointF(211, 252.6f), PointF(199.2f, 247), PointF(191.6f, 238)
        }, 0.40f);
        FillVGradN(g, belly, 234.0f, 255.0f, { C(255, 224, 228, 246), C(255, 208, 212, 240), C(255, 188, 194, 228) });
        // 腹面靠上缘的柔和过渡暗线
        Stroke(g, Open({ PointF(197, 230.6f), PointF(208, 236.6f), PointF(222, 240.8f), PointF(237, 242.8f), PointF(248.6f, 242.6f) }, 0.5f), C(140, 146, 160, 200), 1.1f);
        // 腹面高光
        FillBlob(g, 218, 248.4f, 15, 2.6f, C(110, 240, 242, 254), C(0, 240, 242, 254));
    }
    // ---- 尾身上表面受光脊（沿上缘的亮带）
    Stroke(g, Open({ PointF(198, 222.4f), PointF(212, 226), PointF(228, 230.4f), PointF(244, 234.6f) }, 0.5f), C(150, 92, 114, 178), 2.0f);
    FillBlob(g, 222, 225.6f, 20, 3.4f, C(80, 96, 122, 180), C(0, 96, 122, 180));
    // 尾身内侧暗部
    FillBlob(g, 234, 236, 18, 4.6f, C(80, 24, 34, 82), C(0, 24, 34, 82));
    // ---- 上叶受光（外缘亮带 + 内部柔光）
    FillBlob(g, 276, 216, 11, 15, C(84, 86, 116, 176), C(0, 86, 116, 176));
    Stroke(g, Open({ PointF(289.6f, 202.6f), PointF(289.2f, 208), PointF(286.4f, 214.6f), PointF(281.6f, 221.2f), PointF(276, 227.4f) }, 0.5f), C(160, 98, 122, 186), 1.7f);
    // ---- 下叶受光（外缘亮带 + 叶尖柔光）
    FillBlob(g, 272, 260, 7, 7, C(74, 78, 112, 164), C(0, 78, 112, 164));
    Stroke(g, Open({ PointF(278.8f, 254.6f), PointF(281.2f, 260.6f), PointF(281.4f, 265.2f), PointF(278.2f, 267.8f) }, 0.5f), C(150, 92, 116, 172), 1.5f);
    // 尾叉处的深色阴影
    Stroke(g, Open({ PointF(250.6f, 236.6f), PointF(258, 239.8f), PointF(266, 243) }, 0.5f), C(140, 16, 28, 70), 1.5f);
    g.Restore(cs);
    Stroke(g, tl, kTailLine, 1.5f);
    g.Restore(st);
}

// ---------------------------------------------------------------- 2. 后发（两侧长卷发：深靛蓝上段 → 亮青蓝波浪卷梢）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 112.0f ? 0.0f : (y - 112.0f) / 100.0f;
        return x + sway * w * w * 6.0f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };

    // ======== 左片：大波浪卷（三个朝内上卷的卷钩，底部小卷收进裙后） ========
    {
        GraphicsPath hair;
        AddClosed(hair, {
            P(110, 86), P(98, 94), P(86, 102), P(76, 109), P(66, 117), P(59, 126), P(54, 135), P(51.6f, 144), P(52.6f, 152), P(56.6f, 158.4f),
            P(62, 161.6f), P(68.6f, 160.4f), P(72.4f, 156),
            P(67.6f, 160.6f), P(63.4f, 166), P(61.6f, 172.6f), P(63, 179), P(67.4f, 184), P(73.6f, 185.4f), P(78, 181.6f),
            P(74.6f, 186.6f), P(74.8f, 193), P(79, 199), P(85.6f, 201.6f), P(91.6f, 198.4f), P(94.6f, 193),
            P(94.6f, 199.6f), P(98.6f, 206), P(106, 210), P(112.6f, 206), P(118.6f, 196), P(123, 180), P(125, 160),
            P(123, 132), P(119, 108), P(114, 92)
        }, 0.32f);
        FillVGradN(g, hair, 86.0f, 210.0f, {
            C(255, 66, 88, 150), C(255, 68, 96, 160), C(255, 78, 124, 190), C(255, 96, 168, 236),
            C(255, 112, 194, 246), C(255, 154, 220, 252)
        });

        GraphicsState cs = g.Save();
        g.SetClip(&hair);
        // 上段贴着后颈的暗部
        FillBlob(g, 114, 132, 22, 40, C(130, 36, 54, 112), C(0, 36, 54, 112));
        // 卷间前景/背景分层：中段纵贯的深色带
        FillBlob(g, 99, 148, 9, 46, C(86, 40, 62, 118), C(0, 40, 62, 118));
        // ---- 大卷外缘受光带（上段）
        Stroke(g, Open({ P(100, 97), P(86, 105), P(73, 115), P(62, 127), P(55, 140), P(53, 150) }, 0.5f),
               C(124, 92, 130, 190), 4.0f);
        Stroke(g, Open({ P(96, 103), P(82, 112), P(69, 124), P(60, 138) }, 0.5f),
               C(152, 114, 162, 218), 1.8f);
        // 三个卷钩的受光
        Stroke(g, Open({ P(55, 150), P(58, 157), P(63, 160.6f), P(69, 159.6f), P(72, 156.4f) }, 0.5f),
               C(168, 140, 200, 238), 2.6f);
        Stroke(g, Open({ P(64, 167), P(62.6f, 173), P(64, 179), P(68, 183.6f), P(74, 185), P(77.6f, 182) }, 0.5f),
               C(176, 148, 210, 242), 2.8f);
        Stroke(g, Open({ P(75.6f, 188), P(76, 194), P(79.6f, 198.8f), P(85.6f, 201), P(91, 198.4f), P(94.4f, 193.6f) }, 0.5f),
               C(184, 154, 220, 246), 2.6f);
        // 内侧亮蓝发束（靠近身体，颜色更亮）
        FillBlob(g, 108, 176, 11, 26, C(112, 110, 196, 246), C(0, 110, 196, 246));
        Stroke(g, Open({ P(112, 128), P(108, 150), P(108, 172), P(112, 194) }, 0.5f),
               C(110, 132, 206, 246), 4.2f);
        Stroke(g, Open({ P(120, 116), P(116, 140), P(116, 168) }, 0.5f),
               C(100, 106, 176, 232), 3.0f);
        // 卷心钩线（深靛，贴着卷钩内侧）
        Stroke(g, Open({ P(98, 100), P(84, 108), P(71, 119), P(60, 132), P(54, 145), P(54, 153), P(58, 159), P(64, 162), P(70, 160.6f), P(72.4f, 157) }, 0.5f),
               C(158, 24, 38, 92), 1.7f);
        Stroke(g, Open({ P(68, 161), P(65, 166), P(62.4f, 173), P(63.4f, 179.6f), P(67.6f, 184), P(73.6f, 185), P(77.6f, 181.6f) }, 0.5f),
               C(164, 24, 38, 90), 1.6f);
        Stroke(g, Open({ P(75.4f, 186.6f), P(75, 193), P(79, 198.8f), P(85.6f, 201), P(91.6f, 198), P(94.4f, 193.4f) }, 0.5f),
               C(170, 24, 38, 90), 1.55f);
        // 发流细线
        Stroke(g, Open({ P(90, 106), P(78, 117), P(68, 130), P(63, 146) }, 0.5f), C(70, 40, 58, 120), 1.0f);
        Stroke(g, Open({ P(104, 110), P(98, 132), P(94, 154), P(94, 178) }, 0.5f), C(66, 38, 54, 112), 1.1f);
        Stroke(g, Open({ P(88, 132), P(82, 148), P(80, 164), P(84, 178) }, 0.5f), C(70, 46, 72, 130), 1.0f);
        Stroke(g, Open({ P(104, 150), P(100, 168), P(100, 186), P(106, 202) }, 0.5f), C(170, 130, 205, 248), 1.3f);
        Stroke(g, Open({ P(88, 122), P(80, 135), P(74, 150) }, 0.5f), C(150, 128, 170, 222), 1.2f);
        g.Restore(cs);
        Stroke(g, hair, C(220, 26, 36, 78), 1.5f);
    }

    // ======== 右片：被手/裙遮住中段，下段大青蓝卷 ========
    {
        GraphicsPath hair;
        AddClosed(hair, {
            P(232, 94), P(240, 107), P(245, 121), P(247, 136), P(246, 148), P(244, 156),
            P(250, 162), P(254.6f, 170), P(256, 178), P(253, 186), P(247, 192), P(240, 195), P(233.6f, 196.6f),
            P(237, 200), P(240.4f, 206), P(239.4f, 212), P(234, 216), P(226, 217.6f), P(219, 216), P(212, 212),
            P(213, 198), P(214, 178), P(214, 158), P(216, 138), P(220, 118), P(226, 104)
        }, 0.32f);
        FillVGradN(g, hair, 94.0f, 218.0f, {
            C(255, 62, 82, 140), C(255, 66, 92, 156), C(255, 76, 118, 184), C(255, 92, 162, 232),
            C(255, 108, 190, 246), C(255, 154, 218, 252)
        });

        GraphicsState cs = g.Save();
        g.SetClip(&hair);
        FillBlob(g, 216, 112, 14, 22, C(120, 34, 50, 106), C(0, 34, 50, 106));
        // 上段外缘受光
        Stroke(g, Open({ P(236, 100), P(243, 116), P(246, 134), P(244, 150) }, 0.5f),
               C(122, 92, 128, 190), 3.4f);
        // 下段青蓝卷受光
        Stroke(g, Open({ P(248, 160), P(253.6f, 169), P(255.4f, 178), P(252, 186), P(246, 192), P(239, 195), P(234, 196) }, 0.5f),
               C(164, 146, 212, 246), 3.2f);
        Stroke(g, Open({ P(232, 198), P(238, 202.6f), P(240, 208), P(237, 213.6f), P(230, 216.6f), P(222, 216.6f), P(214, 212.6f) }, 0.5f),
               C(180, 154, 222, 248), 2.6f);
        FillBlob(g, 228, 180, 12, 22, C(140, 108, 196, 246), C(0, 108, 196, 246));
        // 卷心钩线
        Stroke(g, Open({ P(238, 100), P(245, 116), P(247, 134), P(245, 150), P(243, 157) }, 0.5f),
               C(158, 26, 40, 92), 1.6f);
        Stroke(g, Open({ P(244, 156), P(250, 162), P(254.6f, 170), P(256, 178), P(253, 186), P(247, 192), P(240, 195), P(234.6f, 196.6f) }, 0.5f),
               C(164, 24, 38, 90), 1.6f);
        Stroke(g, Open({ P(234.6f, 196.6f), P(237, 200.6f), P(240.4f, 206), P(239.4f, 212), P(234, 216), P(226, 217.4f), P(218.6f, 215.6f), P(212.6f, 212) }, 0.5f),
               C(170, 24, 38, 90), 1.55f);
        // 发流细线
        Stroke(g, Open({ P(226, 104), P(236, 122), P(238, 144), P(234, 162) }, 0.5f), C(70, 40, 58, 120), 1.0f);
        Stroke(g, Open({ P(220, 112), P(228, 132), P(228, 156), P(222, 178) }, 0.5f), C(66, 38, 54, 110), 1.1f);
        Stroke(g, Open({ P(238, 160), P(244, 170), P(244, 180), P(238, 188) }, 0.5f), C(70, 46, 72, 130), 1.0f);
        Stroke(g, Open({ P(220, 186), P(226, 198), P(227, 208), P(221, 214) }, 0.5f), C(170, 130, 205, 248), 1.3f);
        Stroke(g, Open({ P(248, 164), P(252, 172), P(250, 180) }, 0.5f), C(156, 146, 208, 244), 1.2f);
        g.Restore(cs);
        Stroke(g, hair, C(220, 26, 36, 78), 1.5f);
    }
}

// ---------------------------------------------------------------- 3. 腿（左腿直立、右腿弯起）
inline void DrawLegs(Graphics& g) {
    // ======== 左腿（观众左侧，直立） ========
    {
        // 肤色腿部（从裙下伸出，略粗的肉感腿）
        GraphicsPath leg;
        AddClosed(leg, {
            PointF(140, 205.6f), PointF(132, 206.6f), PointF(128.8f, 211.4f), PointF(128.0f, 218.4f), PointF(128.4f, 227.4f),
            PointF(129.4f, 236.4f), PointF(131.2f, 244.4f), PointF(133.4f, 251), PointF(136, 255), PointF(158.4f, 255),
            PointF(158.8f, 248.4f), PointF(158.6f, 240.4f), PointF(158.8f, 231), PointF(159.4f, 222), PointF(159.2f, 213.4f),
            PointF(158.4f, 206.4f), PointF(150, 205)
        }, 0.42f);
        FillVGradN(g, leg, 205.0f, 256.0f, { C(255, 255, 245, 238), C(255, 254, 240, 231), C(255, 252, 234, 224) });
        GraphicsState cs = g.Save();
        g.SetClip(&leg);
        // 膝盖/腿肚红晕
        FillBlob(g, 145.0f, 231.0f, 11.0f, 10.0f, C(52, 252, 166, 148), C(0, 252, 166, 148));
        // 左侧暗部与裙下投影
        FillBlob(g, 130.6f, 232, 4.4f, 22, C(86, 232, 200, 186), C(0, 232, 200, 186));
        FillBlob(g, 146, 208.6f, 14, 5.4f, C(120, 234, 192, 180), C(0, 234, 192, 180));
        FillBlob(g, 155.6f, 236, 3.2f, 16, C(60, 240, 204, 190), C(0, 240, 204, 190));
        g.Restore(cs);
        Stroke(g, leg, kSkinLine, 0.9f);

        // 袜口荷叶边 + 白袜
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(130.4f, 269.8f), PointF(129.4f, 263.6f), PointF(129.6f, 257.6f), PointF(131.2f, 253.0f), PointF(133.6f, 248.4f),
            PointF(137.4f, 251.8f), PointF(140.8f, 247.0f), PointF(144.6f, 251.4f), PointF(148.4f, 246.6f), PointF(152.0f, 251.0f),
            PointF(155.6f, 246.8f), PointF(159.2f, 250.4f), PointF(161.4f, 249.0f), PointF(162.2f, 254.8f), PointF(162.0f, 261),
            PointF(161.8f, 266), PointF(161.2f, 269.8f)
        }, 0.42f);
        FillVGradN(g, sock, 246.0f, 270.0f, {
            C(255, 253, 252, 253), C(255, 247, 247, 250), C(255, 232, 234, 243), C(255, 216, 220, 234)
        });
        Stroke(g, sock, C(118, 126, 160, 194), 0.9f);
        // 荷叶边下的浅影
        Stroke(g, Open({ PointF(131.2f, 257.4f), PointF(137.6f, 254.4f), PointF(144.4f, 255.2f), PointF(148.4f, 254.2f), PointF(155.6f, 255.0f), PointF(160.6f, 253.6f) }, 0.4f), C(78, 186, 192, 214), 1.1f);
        // 竖褶
        Stroke(g, Open({ PointF(139.2f, 255.0f), PointF(139.6f, 261), PointF(140.4f, 268) }, 0.5f), C(64, 182, 188, 208), 0.85f);
        Stroke(g, Open({ PointF(146.8f, 255.4f), PointF(147.2f, 261.4f), PointF(147.4f, 268) }, 0.5f), C(58, 182, 188, 204), 0.85f);
        Stroke(g, Open({ PointF(154.4f, 255.2f), PointF(154.8f, 261.4f), PointF(154.6f, 268) }, 0.5f), C(62, 186, 192, 208), 0.85f);

        // 深蓝玛丽珍鞋
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(139.4f, 266.2f), PointF(135.8f, 268.4f), PointF(134.0f, 272.6f), PointF(133.4f, 278), PointF(134.0f, 284),
            PointF(135.6f, 289.4f), PointF(138.4f, 294.4f), PointF(143, 297.8f), PointF(149, 299.8f), PointF(156, 300.4f),
            PointF(163, 299.2f), PointF(168.2f, 296), PointF(170.8f, 291), PointF(171.4f, 284.6f), PointF(170.4f, 279),
            PointF(168.2f, 273.6f), PointF(164.6f, 269.2f), PointF(159.4f, 266.2f), PointF(153, 264.8f), PointF(146, 265)
        }, 0.42f);
        FillVGradN(g, shoe, 265.0f, 301.0f, {
            C(255, 64, 80, 140), C(255, 48, 60, 114), C(255, 36, 46, 96), C(255, 27, 35, 78)
        });
        GraphicsState ss = g.Save();
        g.SetClip(&shoe);
        // 鞋口白袜
        GraphicsPath opening;
        AddClosed(opening, {
            PointF(145.8f, 275.0f), PointF(148.0f, 272.2f), PointF(153.0f, 270.8f), PointF(159.0f, 270.4f), PointF(163.4f, 271.6f),
            PointF(164.8f, 273.6f), PointF(162.6f, 276.6f), PointF(157.6f, 277.8f), PointF(151.4f, 278.2f), PointF(147.2f, 277.2f)
        }, 0.42f);
        FillVGrad(g, opening, 270.0f, 279.0f, C(255, 248, 248, 252), C(255, 232, 234, 244));
        Stroke(g, opening, C(110, 120, 156, 172), 0.8f);
        // 鞋头高光
        FillBlob(g, 156.8f, 288.6f, 7.2f, 3.6f, C(130, 96, 126, 192), C(0, 96, 126, 192));
        FillEllipseC(g, 156.6f, 288.2f, 2.8f, 1.3f, C(150, 132, 166, 202));
        // 鞋底白边
        Stroke(g, Open({ PointF(136.4f, 289.4f), PointF(140, 294), PointF(145.6f, 297.8f), PointF(152, 299.8f), PointF(159, 299.4f), PointF(165, 297), PointF(169.4f, 293) }, 0.5f), C(200, 168, 192, 226), 1.55f);
        Stroke(g, Open({ PointF(142, 287.6f), PointF(149, 291.6f), PointF(156.6f, 293.2f), PointF(164, 291.6f) }, 0.5f), C(110, 40, 56, 130), 1.0f);
        g.Restore(ss);
        Stroke(g, shoe, kShoeLine, 1.3f);

        // 鞋带
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(135.2f, 275.4f), PointF(142.4f, 272.8f), PointF(154.4f, 273.4f), PointF(164.8f, 276.2f),
            PointF(165.2f, 280.6f), PointF(156.8f, 278.8f), PointF(147.2f, 278.2f), PointF(136.8f, 280.8f)
        }, 0.42f);
        FillVGrad(g, strap, 272.0f, 282.0f, C(255, 72, 90, 150), C(255, 40, 52, 104));
        Stroke(g, strap, kShoeLine, 1.0f);
        Stroke(g, Open({ PointF(142.4f, 275.2f), PointF(152, 274.2f), PointF(161.4f, 276.0f) }, 0.5f), C(110, 108, 162, 182), 0.9f);

        // 鞋带金蝴蝶结（位于鞋外侧）
        DrawGoldBow(g, 141.2f, 275.0f, 0.44f, -8.0f);
    }

    // ======== 右腿（观众右侧，弯起） ========
    {
        // 肤色大腿（从裙下斜出，膝盖朝左下）
        GraphicsPath leg;
        AddClosed(leg, {
            PointF(162.4f, 222.6f), PointF(164.4f, 218.4f), PointF(170, 215.6f), PointF(179, 214.8f), PointF(186, 217.6f),
            PointF(191.6f, 222.6f), PointF(194.4f, 229), PointF(195, 236), PointF(192.4f, 242), PointF(187.6f, 245.6f),
            PointF(181, 246.8f), PointF(175, 245.6f), PointF(169.4f, 241.6f), PointF(165.2f, 235.6f), PointF(162.6f, 228.6f)
        }, 0.42f);
        FillVGradN(g, leg, 215.0f, 248.0f, { C(255, 255, 243, 235), C(255, 253, 234, 223), C(255, 251, 225, 212) });
        GraphicsState cs = g.Save();
        g.SetClip(&leg);
        FillBlob(g, 182.6f, 232.0f, 11.0f, 9.6f, C(56, 252, 170, 152), C(0, 252, 170, 152));
        FillBlob(g, 176, 217.4f, 14, 5.0f, C(120, 236, 190, 170), C(0, 236, 190, 170));
        FillBlob(g, 193.6f, 232, 3.6f, 12, C(70, 244, 170, 156), C(0, 244, 170, 156));
        g.Restore(cs);
        Stroke(g, leg, kSkinLine, 0.9f);

        // 袜口荷叶 + 白袜（斜向右上）
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(171.2f, 249.8f), PointF(172.4f, 245.4f), PointF(176.2f, 242.6f), PointF(179.4f, 246.2f), PointF(182.6f, 241.8f),
            PointF(186.2f, 245.4f), PointF(189.6f, 240.8f), PointF(193.0f, 244.4f), PointF(196.4f, 240.2f), PointF(199.2f, 243.4f),
            PointF(200.0f, 248.6f), PointF(199.4f, 253.4f), PointF(193.4f, 254.6f), PointF(186.6f, 254.0f), PointF(179.6f, 252.4f),
            PointF(174.4f, 251.4f)
        }, 0.42f);
        FillVGradN(g, sock, 240.0f, 255.0f, { C(255, 253, 252, 253), C(255, 242, 243, 248), C(255, 220, 223, 236) });
        Stroke(g, sock, C(118, 126, 160, 194), 0.9f);
        Stroke(g, Open({ PointF(174.4f, 247.8f), PointF(180.0f, 245.4f), PointF(186.4f, 246.8f), PointF(193.2f, 243.8f), PointF(197.6f, 244.8f) }, 0.4f), C(76, 186, 192, 212), 1.0f);
        Stroke(g, Open({ PointF(183.6f, 246.6f), PointF(184.6f, 250.6f) }, 0.5f), C(64, 182, 188, 206), 0.85f);
        Stroke(g, Open({ PointF(190.6f, 245.0f), PointF(191.6f, 249.6f) }, 0.5f), C(64, 182, 188, 206), 0.85f);

        // 深蓝鞋（鞋尖朝下略偏左）
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(184.2f, 247.2f), PointF(180.0f, 249.2f), PointF(177.2f, 253.8f), PointF(176.4f, 259.4f), PointF(177.4f, 264.4f),
            PointF(180.2f, 268.4f), PointF(184.8f, 271.4f), PointF(190.4f, 272.8f), PointF(196.2f, 272.6f), PointF(200.8f, 270.8f),
            PointF(203.6f, 267.2f), PointF(204.8f, 262.6f), PointF(204.2f, 257.4f), PointF(202.0f, 252.8f), PointF(198.6f, 249.4f),
            PointF(194.2f, 247.2f), PointF(189, 246.4f)
        }, 0.42f);
        FillVGradN(g, shoe, 246.0f, 273.0f, {
            C(255, 62, 78, 138), C(255, 48, 60, 112), C(255, 36, 46, 96), C(255, 26, 34, 76)
        });
        GraphicsState ss = g.Save();
        g.SetClip(&shoe);
        GraphicsPath opening;
        AddClosed(opening, {
            PointF(179.0f, 254.2f), PointF(181.6f, 251.0f), PointF(186.2f, 249.4f), PointF(190.8f, 249.4f), PointF(193.6f, 251.2f),
            PointF(191.6f, 254.4f), PointF(187.0f, 255.8f), PointF(182.0f, 255.6f)
        }, 0.42f);
        FillVGrad(g, opening, 249.0f, 256.0f, C(255, 248, 248, 252), C(255, 232, 234, 244));
        Stroke(g, opening, C(110, 120, 156, 172), 0.8f);
        FillBlob(g, 190.6f, 264.8f, 5.8f, 3.0f, C(120, 92, 120, 188), C(0, 92, 120, 188));
        FillEllipseC(g, 190.2f, 264.4f, 2.4f, 1.2f, C(140, 124, 158, 198));
        Stroke(g, Open({ PointF(178.8f, 265), PointF(181, 268.6f), PointF(185.4f, 271.2f), PointF(190.8f, 272.6f), PointF(196.4f, 272.4f), PointF(200.8f, 270.4f), PointF(203.4f, 266.6f) }, 0.5f), C(190, 162, 188, 222), 1.45f);
        g.Restore(ss);
        Stroke(g, shoe, kShoeLine, 1.3f);

        // 鞋带（斜跨鞋面）
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(178.2f, 259.6f), PointF(184.4f, 254.8f), PointF(194.6f, 253.6f), PointF(202.8f, 255.0f),
            PointF(203.2f, 259.2f), PointF(195.4f, 258.4f), PointF(186.2f, 260.4f), PointF(180.2f, 263.4f)
        }, 0.42f);
        FillVGrad(g, strap, 253.0f, 264.0f, C(255, 70, 88, 148), C(255, 40, 52, 104));
        Stroke(g, strap, kShoeLine, 1.0f);
        Stroke(g, Open({ PointF(185, 256.6f), PointF(193, 255.4f), PointF(200.6f, 256.6f) }, 0.5f), C(110, 108, 162, 182), 0.85f);

        DrawGoldBow(g, 191.4f, 247.6f, 0.46f, 8.0f);
    }
}

// 荷叶圆瓣描弧辅助：只描朝外半圈
inline void PetalArcs(Graphics& g, const std::vector<PointF>& pts, float r, float ox, float oy, Color cLine, float lw) {
    for (size_t i = 0; i < pts.size(); ++i) {
        const float ang = std::atan2(pts[i].Y - oy, pts[i].X - ox) * 180.0f / kPi;
        Pen pen(cLine, lw);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        g.DrawArc(&pen, pts[i].X - r, pts[i].Y - r, r * 2.0f, r * 2.0f, ang - 58.0f, 116.0f);
    }
}

// ---------------------------------------------------------------- 4. 裙子（贴裙摆的白衬裙荷叶弧带 + 深藏青伞裙 + 双金线 + 金蝴蝶结）
inline void DrawSkirt(Graphics& g) {
    // ---- 白衬裙荷叶：沿裙摆外沿的一圈连续荷叶边（左低右高的弧带，贴着裙摆走）
    {
        static const float clx[] = { 98.0f, 94.0f, 93.4f, 95.6f, 100.2f, 107.4f, 116.6f, 127.6f, 140.2f, 153.4f, 166.6f, 179.6f, 192.0f, 202.8f, 211.2f, 216.0f, 218.4f };
        static const float cly[] = { 159.4f, 165.4f, 172.0f, 179.2f, 185.8f, 191.6f, 196.6f, 201.4f, 205.6f, 209.4f, 212.4f, 214.0f, 213.2f, 210.8f, 207.0f, 201.8f, 196.6f };
        const int M = (int)(sizeof(clx) / sizeof(clx[0]));
        std::vector<float> cum(M, 0.0f);
        for (int i = 1; i < M; ++i) {
            const float dx = clx[i] - clx[i - 1], dy = cly[i] - cly[i - 1];
            cum[i] = cum[i - 1] + std::sqrt(dx * dx + dy * dy);
        }
        const float total = cum[M - 1];
        const int N = 24;   // 24 个圆瓣，间距约 7.5px
        const float r = 5.2f;
        std::vector<PointF> pts;
        pts.reserve(N + 1);
        for (int k = 0; k <= N; ++k) {
            const float target = total * (float)k / (float)N;
            int i = 1;
            while (i < M - 1 && cum[i] < target) ++i;
            const float seg = cum[i] - cum[i - 1];
            const float f = (seg > 0.0001f) ? (target - cum[i - 1]) / seg : 0.0f;
            pts.push_back(PointF(clx[i - 1] + (clx[i] - clx[i - 1]) * f, cly[i - 1] + (cly[i] - cly[i - 1]) * f));
        }
        // 联合路径：沿中心线的实心带（每段一个四边形）+ 每个圆瓣，一次填充避免“串珠”感
        GraphicsPath uni;
        uni.SetFillMode(FillModeWinding);
        for (int i = 0; i + 1 < M; ++i) {
            const float dx = clx[i + 1] - clx[i], dy = cly[i + 1] - cly[i];
            float nx = -dy, ny = dx;
            const float len = std::sqrt(nx * nx + ny * ny) + 0.001f;
            nx = nx / len * 4.0f; ny = ny / len * 4.0f;
            PointF q[4] = {
                PointF(clx[i] + nx, cly[i] + ny), PointF(clx[i + 1] + nx, cly[i + 1] + ny),
                PointF(clx[i + 1] - nx, cly[i + 1] - ny), PointF(clx[i] - nx, cly[i] - ny)
            };
            uni.AddPolygon(q, 4);
        }
        for (size_t i = 0; i < pts.size(); ++i) uni.AddEllipse(pts[i].X - r, pts[i].Y - r, r * 2.0f, r * 2.0f);
        FillVGradN(g, uni, 158.0f, 220.0f, {
            C(255, 253, 253, 254), C(255, 246, 247, 251), C(255, 232, 234, 242), C(255, 214, 218, 232)
        });
        GraphicsState cs = g.Save();
        g.SetClip(&uni);
        // 靠裙一侧的柔和暗部（贴裙摆内缘的一圈浅影）
        for (int i = 0; i < M; ++i) {
            FillBlob(g, clx[i], cly[i] - 1.4f, 12.0f, 3.0f, C(62, 150, 160, 190), C(0, 150, 160, 190));
        }
        // 每个圆瓣：内上侧轻影 + 外下侧亮斑（低对比，呈布褶而非珠子）
        for (size_t i = 0; i < pts.size(); ++i) {
            float dx = pts[i].X - 162.0f, dy = pts[i].Y - 178.0f;
            const float len = std::sqrt(dx * dx + dy * dy) + 0.001f;
            dx /= len; dy /= len;
            FillBlob(g, pts[i].X - dx * 1.5f, pts[i].Y - dy * 1.5f, r * 1.0f, r * 0.95f, C(34, 160, 170, 198), C(0, 160, 170, 198));
            FillBlob(g, pts[i].X + dx * 1.9f, pts[i].Y + dy * 1.9f, r * 0.62f, r * 0.58f, C(95, 255, 255, 255), C(0, 255, 255, 255));
        }
        g.Restore(cs);
        PetalArcs(g, pts, r, 162.0f, 178.0f, C(148, 126, 138, 150), 0.88f);
        // 瓣与瓣之间的细折痕
        for (size_t i = 0; i + 1 < pts.size(); ++i) {
            const float mx = (pts[i].X + pts[i + 1].X) * 0.5f, my = (pts[i].Y + pts[i + 1].Y) * 0.5f;
            float dx = mx - 162.0f, dy = my - 178.0f;
            const float len = std::sqrt(dx * dx + dy * dy) + 0.001f;
            StrokeStraight(g, mx + dx / len * 1.0f, my + dy / len * 1.0f, mx - dx / len * 2.6f, my - dy / len * 2.6f, C(92, 148, 156, 176), 0.8f);
        }
    }

    // ---- 深藏青伞裙主体
    GraphicsPath sk;
    AddClosed(sk, {
        PointF(148, 150.6f), PointF(136, 151.6f), PointF(122, 154.4f), PointF(110, 157.4f), PointF(101, 161.4f), PointF(97.2f, 166.4f),
        PointF(96.6f, 171.4f), PointF(98.4f, 177), PointF(101.8f, 182.4f), PointF(107, 187.6f), PointF(114, 192.6f), PointF(122.6f, 197.4f),
        PointF(132.6f, 202.4f), PointF(144.4f, 207), PointF(157, 210.8f), PointF(170, 213.2f), PointF(182, 214.4f), PointF(193.6f, 213.2f),
        PointF(203.6f, 209.8f), PointF(211, 204.6f), PointF(215.2f, 199.4f), PointF(215.6f, 194), PointF(213.6f, 189), PointF(210.4f, 183.6f),
        PointF(206.6f, 176.6f), PointF(202.6f, 168.6f), PointF(199.6f, 160.6f), PointF(196.4f, 153.4f), PointF(190, 150.4f), PointF(174, 149.6f), PointF(160, 150)
    }, 0.40f);
    FillVGradN(g, sk, 150.0f, 216.0f, {
        C(255, 58, 72, 128), C(255, 46, 58, 112), C(255, 36, 46, 96), C(255, 28, 37, 80)
    });

    GraphicsState cs = g.Save();
    g.SetClip(&sk);
    // 围裙投在裙上的柔影
    FillBlob(g, 160, 170, 34, 20, C(96, 14, 22, 62), C(0, 14, 22, 62));
    // 裙摆底部暗带
    FillBlob(g, 170, 215, 60, 6.5f, C(100, 12, 20, 58), C(0, 12, 20, 58));
    // 褶皱暗影（从腰向裙摆放射）
    auto fold = [&](float x0, float y0, float x1, float y1, float w, Color c) {
        Stroke(g, Open({ PointF(x0, y0), PointF((x0 + x1) * 0.5f + (y1 - y0) * 0.04f, (y0 + y1) * 0.5f), PointF(x1, y1) }, 0.5f), c, w);
    };
    fold(146, 155, 120, 194, 4.6f, C(56, 12, 20, 52));
    fold(154, 156, 138, 204, 4.6f, C(50, 12, 20, 44));
    fold(184, 156, 198, 204, 5.0f, C(56, 12, 20, 52));
    fold(198, 156, 213, 190, 4.2f, C(50, 12, 20, 44));
    // 受光面（左侧大块亮面 + 右侧亮边）
    FillBlob(g, 111, 172, 10, 12, C(90, 94, 140, 180), C(0, 94, 140, 180));
    FillBlob(g, 120, 190, 9, 7, C(84, 78, 94, 144), C(0, 78, 94, 144));
    FillBlob(g, 203, 180, 8, 12, C(88, 78, 96, 150), C(0, 78, 96, 150));
    FillBlob(g, 208, 196, 7, 6, C(80, 70, 88, 136), C(0, 70, 88, 136));
    // 裙摆下缘内侧反光
    Stroke(g, Open({ PointF(99, 176), PointF(105, 184), PointF(113, 190.4f), PointF(124, 196), PointF(138, 201.6f), PointF(153, 206), PointF(168, 209.4f), PointF(182, 210.6f), PointF(196, 209.4f), PointF(207, 205.4f), PointF(212, 200) }, 0.5f), C(96, 88, 136, 152), 1.25f);
    // 双金线（沿裙摆内侧的两道细金弧）
    Stroke(g, Open({ PointF(102, 171), PointF(106, 179), PointF(113, 185.6f), PointF(123, 191.4f), PointF(136, 196.6f), PointF(150, 201), PointF(164, 204.4f), PointF(178, 205.4f), PointF(192, 204), PointF(203, 200.4f), PointF(209, 196), PointF(211.6f, 192) }, 0.5f), C(238, 222, 180, 134), 1.15f);
    Stroke(g, Open({ PointF(106, 169.6f), PointF(110.6f, 176.6f), PointF(117.6f, 182.6f), PointF(127, 188), PointF(139, 193), PointF(152, 197), PointF(166, 200), PointF(179, 201), PointF(191, 199.8f), PointF(201, 196.6f), PointF(206, 192.6f), PointF(208.4f, 188.6f) }, 0.5f), C(200, 190, 152, 108), 0.85f);
    g.Restore(cs);
    Stroke(g, sk, kDressLine, 1.45f);

    // ---- 裙摆金色线描蝴蝶结（左大右小，压在裙面上）
    DrawGoldBow(g, 117.0f, 173.5f, 0.48f, -8.0f);
    DrawGoldBow(g, 197.5f, 193.5f, 0.47f, 8.0f);
}

// ---------------------------------------------------------------- 5. 围裙（白荷叶圆瓣 + 主面 + 鲸鱼刺绣 + 白腰带）
inline void DrawWhaleMark(Graphics& g, float cx, float cy, float s) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.ScaleTransform(s, s);
    // 水花（两滴小水珠）
    GraphicsPath w1, w2;
    AddClosed(w1, { PointF(-5.2f, -6.6f), PointF(-5.6f, -9.4f), PointF(-3.8f, -8.6f), PointF(-2.8f, -7.4f), PointF(-3.8f, -6.0f) }, 0.42f);
    AddClosed(w2, { PointF(-0.8f, -6.8f), PointF(0.6f, -9.8f), PointF(2.2f, -8.4f), PointF(2.6f, -6.8f), PointF(1.0f, -5.8f) }, 0.42f);
    FillSolid(g, w1, kWhaleInk);
    FillSolid(g, w2, kWhaleInk);
    // 尾鳍（右上翘）
    GraphicsPath tail;
    AddClosed(tail, {
        PointF(2.4f, -0.6f), PointF(5.0f, -2.4f), PointF(7.4f, -5.0f), PointF(8.2f, -3.0f), PointF(7.6f, -0.6f),
        PointF(8.6f, 1.2f), PointF(6.2f, 1.4f), PointF(3.6f, 2.6f)
    }, 0.42f);
    FillVGrad(g, tail, -5.0f, 3.0f, kWhaleInk, kWhaleInkD);
    // 身体（圆胖水滴形，头在左下）
    GraphicsPath body;
    AddClosed(body, {
        PointF(-9.2f, 0.6f), PointF(-8.4f, -3.0f), PointF(-5.6f, -5.8f), PointF(-1.8f, -6.6f), PointF(1.4f, -4.8f),
        PointF(2.8f, -1.4f), PointF(2.6f, 2.2f), PointF(0.6f, 5.0f), PointF(-2.8f, 6.2f), PointF(-6.4f, 5.0f), PointF(-8.6f, 3.0f)
    }, 0.42f);
    FillVGradN(g, body, -6.6f, 6.2f, { C(255, 72, 108, 178), C(255, 56, 92, 160), C(255, 40, 70, 132) });
    GraphicsState cs = g.Save();
    g.SetClip(&body);
    FillBlob(g, -4.6f, -2.6f, 4.0f, 2.6f, C(110, 104, 142, 206), C(0, 104, 142, 206));
    // 白色腹部弧线
    Stroke(g, Open({ PointF(-1.0f, 5.4f), PointF(1.4f, 2.8f), PointF(1.8f, -0.4f) }, 0.5f), C(210, 246, 248, 252), 1.1f);
    g.Restore(cs);
    Stroke(g, body, C(200, 30, 52, 104), 0.9f);
    // 小眼睛
    FillEllipseC(g, -5.6f, 0.4f, 0.95f, 0.95f, C(255, 250, 252, 254));
    g.Restore(st);
}

inline void DrawApron(Graphics& g) {
    // ---- 外圈白荷叶边（沿椭圆一圈小圆瓣 + 连续椭圆带，低对比柔和布褶）
    {
        const float ecx = 159.9f, ecy = 176.4f, erx = 29.8f, ery = 20.3f;
        const int N = 34;
        const float r = 4.2f;
        std::vector<PointF> pts;
        pts.reserve(N);
        for (int i = 0; i < N; ++i) {
            const float a = (float)i / (float)N * 2.0f * kPi;
            pts.push_back(PointF(ecx + erx * std::cos(a), ecy + ery * std::sin(a)));
        }
        GraphicsPath uni;
        uni.SetFillMode(FillModeWinding);
        for (size_t i = 0; i < pts.size(); ++i) uni.AddEllipse(pts[i].X - r, pts[i].Y - r, r * 2.0f, r * 2.0f);
        // 瓣间补一圈实心椭圆带，让圆瓣连成整片布边
        uni.AddEllipse(ecx - erx, ecy - ery, erx * 2.0f, ery * 2.0f);
        FillVGradN(g, uni, 152.0f, 202.0f, {
            C(255, 254, 254, 255), C(255, 248, 248, 252), C(255, 236, 238, 246), C(255, 218, 222, 236)
        });
        GraphicsState cs = g.Save();
        g.SetClip(&uni);
        for (size_t i = 0; i < pts.size(); ++i) {
            const float dx = pts[i].X - ecx, dy = pts[i].Y - ecy;
            const float len = std::sqrt(dx * dx + dy * dy) + 0.001f;
            FillBlob(g, pts[i].X - dx / len * 1.4f, pts[i].Y - dy / len * 1.4f, r * 0.98f, r * 0.94f, C(34, 152, 160, 192), C(0, 152, 160, 192));
            FillBlob(g, pts[i].X + dx / len * 1.7f, pts[i].Y + dy / len * 1.7f, r * 0.6f, r * 0.55f, C(85, 255, 255, 255), C(0, 255, 255, 255));
        }
        g.Restore(cs);
        PetalArcs(g, pts, r, ecx, ecy, C(140, 128, 140, 152), 0.86f);
        for (size_t i = 0; i < pts.size(); ++i) {
            const size_t j = (i + 1) % pts.size();
            const float mx = (pts[i].X + pts[j].X) * 0.5f, my = (pts[i].Y + pts[j].Y) * 0.5f;
            const float dx = mx - ecx, dy = my - ecy;
            const float len = std::sqrt(dx * dx + dy * dy) + 0.001f;
            StrokeStraight(g, mx + dx / len * 0.8f, my + dy / len * 0.8f, mx - dx / len * 2.2f, my - dy / len * 2.2f, C(98, 150, 158, 176), 0.8f);
        }
    }

    // ---- 主面（上窄下圆的围裙片）
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(143, 154), PointF(137.4f, 156.8f), PointF(133.6f, 162.4f), PointF(131.4f, 169.4f), PointF(130.6f, 176.6f), PointF(131.6f, 183.4f),
        PointF(134.4f, 189.4f), PointF(139.4f, 193.8f), PointF(146.4f, 196.6f), PointF(154, 198), PointF(162, 198.2f), PointF(170, 197),
        PointF(177, 194.4f), PointF(183, 190), PointF(187.4f, 184.2f), PointF(189.6f, 177.4f), PointF(189.6f, 170.4f), PointF(187.4f, 164),
        PointF(183.4f, 158.6f), PointF(177.6f, 155.4f), PointF(170, 153.6f), PointF(158, 153), PointF(149, 153.2f)
    }, 0.42f);
    FillVGradN(g, ap, 153.0f, 199.0f, {
        C(255, 254, 254, 255), C(255, 249, 249, 252), C(255, 238, 240, 246), C(255, 224, 228, 238)
    });
    GraphicsState cs = g.Save();
    g.SetClip(&ap);
    FillBlob(g, 133.6f, 184, 6.4f, 18, C(98, 206, 210, 228), C(0, 206, 210, 228));
    FillBlob(g, 160, 157, 26, 5.4f, C(122, 204, 208, 228), C(0, 204, 208, 228));
    FillBlob(g, 181.4f, 192, 9, 6.4f, C(104, 204, 208, 230), C(0, 204, 208, 230));
    FillBlob(g, 153, 170, 15, 12, C(110, 255, 255, 255), C(0, 255, 255, 255));
    Stroke(g, Open({ PointF(147.6f, 158), PointF(143.4f, 174), PointF(142.2f, 190) }, 0.5f), C(128, 192, 198, 214), 0.95f);
    Stroke(g, Open({ PointF(177, 158), PointF(182, 174), PointF(185.4f, 188) }, 0.5f), C(118, 192, 198, 216), 0.95f);
    Stroke(g, Open({ PointF(164, 156.4f), PointF(164, 162) }, 0.5f), C(120, 192, 198, 214), 0.95f);
    g.Restore(cs);
    Stroke(g, ap, C(140, 132, 156, 184), 0.95f);

    // ---- 鲸鱼刺绣（位于围裙右下偏中）
    FillBlob(g, 174.4f, 191.0f, 9.6f, 2.0f, C(64, 148, 154, 176), C(0, 148, 154, 176));
    DrawWhaleMark(g, 174.8f, 185.4f, 1.18f);

    // ---- 围裙腰带两侧露出的小布角（压在裙侧/腰侧）
    {
        GraphicsPath wl, wr;
        AddClosed(wl, { PointF(140.4f, 137.2f), PointF(133.6f, 139.4f), PointF(127.4f, 143.4f), PointF(126.2f, 148.4f), PointF(130, 152.4f), PointF(136.6f, 152.6f), PointF(141, 148.4f) }, 0.42f);
        FillVGradN(g, wl, 137.0f, 153.0f, { C(255, 250, 250, 252), C(255, 234, 237, 244), C(255, 214, 219, 232) });
        Stroke(g, wl, C(148, 142, 156, 182), 0.9f);
        Stroke(g, Open({ PointF(133, 143.6f), PointF(130.6f, 148) }, 0.5f), C(110, 176, 180, 204), 0.8f);
        AddClosed(wr, { PointF(191.2f, 141.2f), PointF(198, 142.6f), PointF(203.6f, 146), PointF(205, 150.6f), PointF(201.4f, 154.6f), PointF(195, 154.2f), PointF(190.8f, 150.4f) }, 0.42f);
        FillVGradN(g, wr, 141.0f, 155.0f, { C(255, 250, 250, 252), C(255, 234, 237, 244), C(255, 214, 219, 232) });
        Stroke(g, wr, C(148, 142, 156, 182), 0.9f);
        Stroke(g, Open({ PointF(197.6f, 146.4f), PointF(200.4f, 149.6f) }, 0.5f), C(110, 176, 180, 204), 0.8f);
    }
}

// ---------------------------------------------------------------- 6. 上身：白衬衫（竖褶门襟 + 扣子）+ 深蓝背带 + 金扣腰封
inline void DrawBodice(Graphics& g) {
    // ---- 白衬衫躯干（窄身）
    {
        GraphicsPath sh;
        AddClosed(sh, {
            PointF(151, 109), PointF(146, 113), PointF(143.2f, 120), PointF(141.8f, 128), PointF(142.4f, 135.6f), PointF(146, 139.6f),
            PointF(158, 141.4f), PointF(172, 141.8f), PointF(186, 140.6f), PointF(191, 137.6f), PointF(193.4f, 131), PointF(193.4f, 122),
            PointF(190.6f, 114), PointF(186, 109.4f), PointF(176, 107), PointF(160, 106.4f)
        }, 0.42f);
        FillVGradN(g, sh, 106.0f, 142.0f, { C(255, 254, 254, 255), C(255, 247, 248, 252), C(255, 232, 235, 244) });
        GraphicsState cs = g.Save();
        g.SetClip(&sh);
        FillBlob(g, 145, 128, 6, 16, C(96, 204, 208, 226), C(0, 204, 208, 226));
        FillBlob(g, 191, 126, 5, 15, C(90, 204, 208, 226), C(0, 204, 208, 226));
        FillBlob(g, 152, 122, 8, 10, C(86, 255, 255, 255), C(0, 255, 255, 255));
        FillBlob(g, 167, 134, 12, 6, C(70, 250, 251, 255), C(0, 250, 251, 255));
        g.Restore(cs);
        Stroke(g, sh, C(122, 130, 162, 190), 0.9f);
    }

    // ---- 两侧竖褶荷叶门襟（左侧与右侧各一条）
    auto ruffleStrip = [&](float cx, float dir) {
        GraphicsPath st;
        const float d = dir;
        AddClosed(st, {
            PointF(cx + d * 2.0f, 116.6f), PointF(cx - d * 2.0f, 119.4f), PointF(cx - d * 4.2f, 124), PointF(cx - d * 4.5f, 129),
            PointF(cx - d * 3.3f, 133.4f), PointF(cx - d * 4.3f, 137.8f), PointF(cx - d * 1.2f, 142), PointF(cx + d * 2.6f, 142.6f),
            PointF(cx + d * 2.8f, 137.6f), PointF(cx + d * 1.9f, 132.6f), PointF(cx + d * 3.0f, 128), PointF(cx + d * 2.1f, 123.4f),
            PointF(cx + d * 2.8f, 118.8f)
        }, 0.42f);
        FillVGrad(g, st, 116.0f, 143.0f, C(255, 253, 253, 254), C(255, 224, 227, 240));
        Stroke(g, st, C(130, 136, 168, 190), 0.85f);
        for (int i = 0; i < 4; ++i) {
            const float y = 122.6f + i * 4.6f;
            Stroke(g, Open({ PointF(cx - d * 3.8f, y), PointF(cx, y + 1.1f), PointF(cx + d * 2.2f, y + 0.5f) }, 0.5f), C(120, 176, 180, 204), 0.8f);
        }
    };
    ruffleStrip(157.4f, -1.0f);
    ruffleStrip(177.6f, 1.0f);

    // ---- 中央门襟与三颗深色小扣
    Stroke(g, Open({ PointF(167.4f, 120), PointF(167.4f, 140.6f) }, 0.5f), C(140, 200, 204, 224), 0.85f);
    for (int i = 0; i < 3; ++i) {
        const float by = 123.4f + i * 5.2f;
        FillEllipseC(g, 167.4f, by, 1.95f, 1.95f, C(255, 42, 52, 96));
        FillEllipseC(g, 167.4f, by, 1.5f, 1.5f, C(255, 28, 35, 72));
        FillEllipseC(g, 166.8f, by - 0.55f, 0.55f, 0.45f, C(200, 132, 144, 188));
    }

    // ---- 深蓝背带（左右各一条窄带，从肩到腰封）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(147.6f, 108.6f), PointF(153.4f, 110), PointF(152.6f, 117.4f), PointF(152.2f, 126), PointF(151.6f, 135),
            PointF(151.2f, 141.6f), PointF(144, 141.4f), PointF(142, 134.4f), PointF(141, 125.6f), PointF(142.2f, 117.6f), PointF(144.6f, 111.6f)
        }, 0.40f);
        FillVGradN(g, sl, 108.0f, 142.0f, { C(255, 58, 72, 128), C(255, 46, 58, 112), C(255, 36, 46, 96) });
        GraphicsState cs = g.Save();
        g.SetClip(&sl);
        Stroke(g, Open({ PointF(145.6f, 111.4f), PointF(143.8f, 125), PointF(146.4f, 139.6f) }, 0.5f), C(104, 96, 108, 164), 1.6f);
        Stroke(g, Open({ PointF(151.6f, 112), PointF(152, 126), PointF(151.2f, 139.6f) }, 0.5f), C(84, 30, 12, 42), 2.6f);
        g.Restore(cs);
        Stroke(g, sl, kDressLine, 1.15f);

        GraphicsPath sr;
        AddClosed(sr, {
            PointF(183.4f, 109.6f), PointF(188.6f, 108.6f), PointF(191.4f, 112), PointF(192.6f, 119), PointF(193, 127.4f), PointF(192.6f, 135.6f),
            PointF(192, 141.6f), PointF(185.8f, 142), PointF(184.2f, 135), PointF(183.8f, 126), PointF(184.2f, 117.4f)
        }, 0.40f);
        FillVGradN(g, sr, 108.0f, 142.0f, { C(255, 58, 72, 128), C(255, 46, 58, 112), C(255, 36, 46, 96) });
        cs = g.Save();
        g.SetClip(&sr);
        Stroke(g, Open({ PointF(190.4f, 111.4f), PointF(191.6f, 125), PointF(191, 139.6f) }, 0.5f), C(104, 96, 108, 164), 1.6f);
        Stroke(g, Open({ PointF(185, 112.4f), PointF(184.6f, 126), PointF(185.8f, 139.6f) }, 0.5f), C(84, 30, 12, 42), 2.6f);
        g.Restore(cs);
        Stroke(g, sr, kDressLine, 1.15f);
    }

    // ---- 深蓝腰封（窄高、略斜）+ 4 颗金扣
    {
        GraphicsPath wb;
        AddClosed(wb, {
            PointF(139.6f, 138.4f), PointF(152, 137.8f), PointF(166, 138.6f), PointF(180, 139.2f), PointF(193.6f, 139.8f),
            PointF(194, 145.6f), PointF(193.4f, 151.8f), PointF(180, 152.8f), PointF(166, 153.2f), PointF(152, 152.6f), PointF(140, 151.4f),
            PointF(139, 145.6f)
        }, 0.38f);
        FillVGradN(g, wb, 138.0f, 153.4f, { C(255, 58, 72, 128), C(255, 42, 54, 106), C(255, 30, 40, 86) });
        GraphicsState cs = g.Save();
        g.SetClip(&wb);
        Stroke(g, Open({ PointF(141.6f, 140.2f), PointF(166, 140), PointF(193, 141.2f) }, 0.5f), C(110, 110, 164, 170), 1.25f);
        Stroke(g, Open({ PointF(141.6f, 150.4f), PointF(166, 151.4f), PointF(193, 151) }, 0.5f), C(88, 10, 18, 54), 1.9f);
        g.Restore(cs);
        Stroke(g, wb, kDressLine, 1.25f);
        // 4 金扣（2×2）
        static const float gbx[4] = { 158.6f, 165.4f, 159.2f, 166.0f };
        static const float gby[4] = { 143.0f, 143.4f, 148.8f, 149.2f };
        for (int i = 0; i < 4; ++i) {
            FillEllipseC(g, gbx[i], gby[i], 1.65f, 1.65f, C(255, 150, 108, 80));
            FillEllipseC(g, gbx[i], gby[i], 1.28f, 1.28f, C(255, 232, 190, 148));
            FillEllipseC(g, gbx[i] - 0.38f, gby[i] - 0.38f, 0.5f, 0.45f, C(230, 255, 246, 228));
        }
    }
}

// ---------------------------------------------------------------- 7a. 右臂（从右腰侧伸出，掌心摊开）
inline void DrawArmRight(Graphics& g, float arm) {
    GraphicsState st = g.Save();
    g.TranslateTransform(204.0f, 152.0f);
    g.RotateTransform(arm * 7.0f);
    g.TranslateTransform(-204.0f, -152.0f + arm * 1.2f);

    GraphicsState ls = g.Save();
    g.TranslateTransform(211.0f, 155.0f);
    g.RotateTransform(16.0f);

    // ---- 手：四指 + 拇指 + 掌面（先画，袖口后压住腕根）
    auto capsule = [&](float x0, float y0, float x1, float y1, float r, Color fill) {
        Pen po(kSkinLine, 2.0f * r + 1.6f);
        po.SetStartCap(LineCapRound); po.SetEndCap(LineCapRound);
        g.DrawLine(&po, x0, y0, x1, y1);
        Pen pf(fill, 2.0f * r);
        pf.SetStartCap(LineCapRound); pf.SetEndCap(LineCapRound);
        g.DrawLine(&pf, x0, y0, x1, y1);
    };
    capsule(29.2f, -5.0f, 40.4f, -5.2f, 1.92f, C(255, 252, 238, 228));
    capsule(29.8f, -0.9f, 44.4f, 0.2f, 2.02f, C(255, 253, 240, 230));
    capsule(29.6f, 3.1f, 42.4f, 5.4f, 1.92f, C(255, 252, 238, 228));
    capsule(28.0f, 6.8f, 37.6f, 10.4f, 1.76f, C(255, 250, 236, 226));
    {
        GraphicsPath th;
        AddClosed(th, {
            PointF(20.6f, -7.6f), PointF(23.4f, -11.4f), PointF(27.2f, -14.6f), PointF(31.4f, -16.6f),
            PointF(34.4f, -16.2f), PointF(35.0f, -13.6f), PointF(32.4f, -10.8f), PointF(29.2f, -8.2f), PointF(25.8f, -5.6f)
        }, 0.44f);
        FillVGrad(g, th, -17.0f, -6.0f, C(255, 255, 244, 232), C(255, 251, 228, 212));
        Stroke(g, th, kSkinLine, 0.9f);
    }
    {
        GraphicsPath pm;
        AddClosed(pm, {
            PointF(15.0f, -7.0f), PointF(20.8f, -9.2f), PointF(27.2f, -9.2f), PointF(31.4f, -6.4f),
            PointF(33.4f, -1.8f), PointF(33.2f, 3.2f), PointF(30.8f, 7.0f), PointF(26.2f, 9.0f), PointF(20.6f, 8.8f),
            PointF(16.6f, 7.6f), PointF(14.6f, 0.2f)
        }, 0.44f);
        FillVGradN(g, pm, -9.6f, 9.4f, { C(255, 255, 246, 234), C(255, 254, 238, 224), C(255, 248, 218, 200) });
        Stroke(g, pm, kSkinLine, 0.92f);
        Stroke(g, Open({ PointF(31.2f, -3.8f), PointF(27.8f, -2.8f), PointF(26.2f, 0.2f) }, 0.5f), C(150, 178, 118, 104), 0.9f);
        Stroke(g, Open({ PointF(31.4f, 2.8f), PointF(28.4f, 3.4f) }, 0.5f), C(150, 178, 118, 104), 0.85f);
        FillBlob(g, 21.8f, 5.0f, 7.2f, 3.4f, C(90, 246, 206, 186), C(0, 246, 206, 186));
        FillBlob(g, 22.4f, -3.2f, 8.2f, 4.4f, C(70, 255, 250, 242), C(0, 255, 250, 242));
    }

    // ---- 袖子（深蓝长袖，自腰侧向右伸出）
    {
        GraphicsPath sleeve;
        AddClosed(sleeve, {
            PointF(-23, -8.4f), PointF(-10, -10.6f), PointF(0, -11.2f), PointF(6, -10.8f), PointF(9.6f, -9.8f),
            PointF(10.8f, -8.4f), PointF(11.0f, 8.6f), PointF(9.4f, 10.2f), PointF(4, 11.4f), PointF(-6, 11.6f), PointF(-16, 10.6f), PointF(-23, 8.6f)
        }, 0.42f);
        FillVGradN(g, sleeve, -12.0f, 12.4f, { C(255, 58, 74, 130), C(255, 40, 50, 104), C(255, 28, 38, 84) });
        GraphicsState cs = g.Save();
        g.SetClip(&sleeve);
        Stroke(g, Open({ PointF(-18, -6.8f), PointF(-6, -8.6f), PointF(4, -8.0f), PointF(8.6f, -7.0f) }, 0.5f), C(108, 114, 168, 172), 2.0f);
        Stroke(g, Open({ PointF(-18, 4.0f), PointF(-6, 6.6f), PointF(4, 6.4f), PointF(8.6f, 5.6f) }, 0.5f), C(60, 10, 18, 56), 2.4f);
        Stroke(g, Open({ PointF(-18, 8.2f), PointF(-6, 10.0f), PointF(4, 9.8f), PointF(8.6f, 9.0f) }, 0.5f), C(70, 8, 16, 48), 1.8f);
        Stroke(g, Open({ PointF(-17, -3.4f), PointF(-6, -5.4f), PointF(4, -5.2f), PointF(8.4f, -4.6f) }, 0.5f), C(170, 204, 168, 128), 1.15f);
        // 袖身中段折痕
        Stroke(g, Open({ PointF(-11, -6.0f), PointF(-9.4f, 0.0f), PointF(-11, 6.4f) }, 0.5f), C(84, 14, 24, 62), 1.6f);
        g.Restore(cs);
        Stroke(g, sleeve, kDressLine, 1.3f);

        // 袖口（深蓝亮环 + 金线 + 浅蓝内线 + 白内衬月牙）
        GraphicsPath cuff;
        AddClosed(cuff, {
            PointF(7.6f, -9.8f), PointF(12.8f, -10.2f), PointF(15.2f, -8.6f), PointF(16.2f, -4.4f), PointF(16.4f, 0.0f),
            PointF(16.2f, 4.4f), PointF(15.2f, 8.6f), PointF(12.8f, 10.2f), PointF(7.6f, 10.0f), PointF(6.4f, 7.6f), PointF(6.2f, -7.4f)
        }, 0.42f);
        FillVGrad(g, cuff, -11.0f, 11.0f, C(255, 66, 84, 140), C(255, 38, 48, 102));
        Stroke(g, cuff, kDressLine, 1.2f);
        Stroke(g, Open({ PointF(10.0f, -9.2f), PointF(10.8f, -4.4f), PointF(11.0f, 0.0f), PointF(10.8f, 4.4f), PointF(10.0f, 9.2f) }, 0.5f), C(236, 214, 172, 138), 1.05f);
        Stroke(g, Open({ PointF(7.4f, -8.0f), PointF(13.4f, -8.4f) }, 0.5f), C(120, 112, 168, 178), 1.3f);
        GraphicsPath wc;
        AddClosed(wc, {
            PointF(13.2f, -8.8f), PointF(16.8f, -7.8f), PointF(18.4f, -4.4f), PointF(19.0f, 0.0f), PointF(18.4f, 4.4f),
            PointF(16.8f, 7.8f), PointF(13.2f, 8.8f), PointF(14.4f, 4.6f), PointF(14.8f, 0.0f), PointF(14.4f, -4.6f)
        }, 0.44f);
        FillVGrad(g, wc, -9.0f, 9.0f, C(255, 250, 250, 253), C(255, 220, 224, 238));
        Stroke(g, wc, C(120, 130, 162, 190), 0.85f);
        FillEllipseC(g, 8.8f, 6.8f, 1.05f, 1.05f, C(255, 236, 200, 156));
    }
    g.Restore(ls);
    g.Restore(st);
}

// ---------------------------------------------------------------- 8. 领口：白翻领 + 深蓝蝴蝶结 + 青蓝宝石
inline void DrawCollar(Graphics& g) {
    // ---- 白色翻领（两片圆领）
    {
        GraphicsPath cl;
        AddClosed(cl, {
            PointF(164, 112), PointF(156.5f, 113.6f), PointF(150.5f, 116.6f), PointF(146.5f, 121), PointF(147, 125),
            PointF(151.5f, 126), PointF(159.5f, 124.6f), PointF(165.5f, 121.6f), PointF(168.5f, 118), PointF(166.5f, 114)
        }, 0.42f);
        FillVGrad(g, cl, 112.0f, 126.0f, C(255, 254, 254, 255), C(255, 228, 231, 242));
        Stroke(g, cl, C(124, 132, 164, 195), 0.95f);
        GraphicsPath cr;
        AddClosed(cr, {
            PointF(177.2f, 112), PointF(184.7f, 113.6f), PointF(190.7f, 116.6f), PointF(194.7f, 121), PointF(194.2f, 125),
            PointF(189.7f, 126), PointF(181.7f, 124.6f), PointF(175.7f, 121.6f), PointF(172.7f, 118), PointF(174.7f, 114)
        }, 0.42f);
        FillVGrad(g, cr, 112.0f, 126.0f, C(255, 254, 254, 255), C(255, 228, 231, 242));
        Stroke(g, cr, C(124, 132, 164, 195), 0.95f);
    }

    // ---- 深蓝蝴蝶结（双环 + 短飘带，中心蓝宝石）
    GraphicsPath tl, tr, t1, t2;
    AddClosed(tl, {
        PointF(170.6f, 120.4f), PointF(165.4f, 115.2f), PointF(158.6f, 113.0f), PointF(152.2f, 114.0f), PointF(149.6f, 118.8f),
        PointF(150.6f, 125.0f), PointF(155.2f, 129.4f), PointF(162.0f, 130.4f), PointF(167.0f, 128.0f), PointF(170.6f, 124.8f)
    }, 0.44f);
    AddClosed(tr, {
        PointF(170.6f, 120.4f), PointF(175.8f, 115.2f), PointF(182.6f, 113.0f), PointF(189.0f, 114.0f), PointF(191.6f, 118.8f),
        PointF(190.6f, 125.0f), PointF(186.0f, 129.4f), PointF(179.2f, 130.4f), PointF(174.2f, 128.0f), PointF(170.6f, 124.8f)
    }, 0.44f);
    t1.AddPolygon((const PointF[]){ PointF(167.8f, 127.4f), PointF(161.6f, 139.4f), PointF(164.4f, 138.4f), PointF(166.4f, 141.4f), PointF(170.6f, 129.6f) }, 5);
    t2.AddPolygon((const PointF[]){ PointF(173.4f, 127.4f), PointF(179.6f, 139.4f), PointF(176.8f, 138.4f), PointF(174.8f, 141.4f), PointF(170.6f, 129.6f) }, 5);
    FillVGradN(g, t1, 127.0f, 142.0f, { C(255, 48, 60, 114), C(255, 30, 40, 88) });
    Stroke(g, t1, kDressLine, 1.05f);
    FillVGradN(g, t2, 127.0f, 142.0f, { C(255, 48, 60, 114), C(255, 30, 40, 88) });
    Stroke(g, t2, kDressLine, 1.05f);
    FillVGradN(g, tl, 113.0f, 131.0f, { C(255, 64, 78, 136), C(255, 44, 56, 112), C(255, 28, 38, 86) });
    Stroke(g, tl, kDressLine, 1.25f);
    FillVGradN(g, tr, 113.0f, 131.0f, { C(255, 64, 78, 136), C(255, 44, 56, 112), C(255, 28, 38, 86) });
    Stroke(g, tr, kDressLine, 1.25f);
    // 环内折痕与受光边
    Stroke(g, Open({ PointF(168.0f, 121.4f), PointF(160.4f, 118.8f), PointF(153.6f, 120.2f) }, 0.5f), C(120, 20, 30, 74), 1.15f);
    Stroke(g, Open({ PointF(173.2f, 121.4f), PointF(180.8f, 118.8f), PointF(187.6f, 120.2f) }, 0.5f), C(120, 20, 30, 74), 1.15f);
    Stroke(g, Open({ PointF(154.6f, 116.2f), PointF(160, 115.8f), PointF(165.2f, 118.0f) }, 0.5f), C(140, 110, 122, 172), 1.25f);
    Stroke(g, Open({ PointF(186.6f, 116.2f), PointF(181.2f, 115.8f), PointF(176.0f, 118.0f) }, 0.5f), C(140, 110, 122, 172), 1.25f);
    // 结与宝石扣
    FillEllipseC(g, 170.6f, 122.8f, 3.9f, 4.6f, C(255, 72, 88, 146));
    FillEllipseC(g, 170.6f, 122.8f, 3.1f, 3.9f, C(255, 34, 46, 96));
    StrokeArc(g, 170.6f, 122.8f, 3.8f, 4.5f, 190.0f, 150.0f, C(110, 116, 168, 176), 0.9f);
    FillEllipseC(g, 170.6f, 122.0f, 2.45f, 2.45f, C(255, 64, 100, 162));
    FillEllipseC(g, 170.6f, 122.0f, 1.95f, 1.95f, C(255, 108, 150, 208));
    FillBlob(g, 170.0f, 121.2f, 1.55f, 1.55f, C(230, 190, 220, 248), C(0, 190, 220, 248));
}

// 圆角矩形（供发箍荷叶瓣使用）
inline void AddRoundRect(GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (r * 2.0f > w) r = w * 0.5f;
    if (r * 2.0f > h) r = h * 0.5f;
    p.AddArc(x, y, 2.0f * r, 2.0f * r, 180.0f, 90.0f);
    p.AddArc(x + w - 2.0f * r, y, 2.0f * r, 2.0f * r, 270.0f, 90.0f);
    p.AddArc(x + w - 2.0f * r, y + h - 2.0f * r, 2.0f * r, 2.0f * r, 0.0f, 90.0f);
    p.AddArc(x, y + h - 2.0f * r, 2.0f * r, 2.0f * r, 90.0f, 90.0f);
    p.CloseFigure();
}

// ---------------------------------------------------------------- 9. 鲸鳍耳（左小右大，深蓝鳍面 + 浅灰紫扇贝腹面）
inline void DrawFins(Graphics& g, float finWig) {
    // ---- 右耳鳍：根部 (228,96) → 鳍尖 (259,116)，腹面垂在下方
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(228.0f, 102.0f);
        g.ScaleTransform(1.08f, 1.12f);
        g.RotateTransform(finWig * 5.0f);
        g.TranslateTransform(-230.0f, -106.0f);
        // 腹面（浅灰紫扇贝边）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(229, 104), PointF(236, 106), PointF(243, 109), PointF(250, 112), PointF(255, 114.6f), PointF(259.8f, 116.6f),
            PointF(258.4f, 119.6f), PointF(254.6f, 120.6f), PointF(251, 118.8f), PointF(248.6f, 121.6f),
            PointF(244, 119.4f), PointF(241, 121.4f), PointF(237, 117.6f), PointF(233.6f, 118.2f), PointF(230.4f, 113), PointF(227.6f, 108.4f)
        }, 0.42f);
        FillVGradN(g, belly, 104.0f, 122.0f, { C(255, 212, 218, 244), C(255, 200, 207, 238), C(255, 170, 180, 216) });
        Stroke(g, belly, C(210, 104, 112, 150), 1.05f);
        Stroke(g, Open({ PointF(233, 109), PointF(243, 113.6f), PointF(254, 117.4f) }, 0.5f), C(150, 136, 150, 190), 1.0f);
        // 鳍面（深蓝）
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(226, 95), PointF(233, 94.6f), PointF(241, 97.6f), PointF(249, 103), PointF(255, 109), PointF(260, 115.4f),
            PointF(259, 117.6f), PointF(253.4f, 115.6f), PointF(247, 112), PointF(240.6f, 110.6f), PointF(234, 110.4f),
            PointF(228.4f, 107.4f), PointF(225.6f, 101)
        }, 0.42f);
        FillVGradN(g, fin, 94.0f, 118.0f, { C(255, 72, 88, 146), C(255, 54, 68, 122), C(255, 38, 50, 98) });
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        Stroke(g, Open({ PointF(231, 98), PointF(242, 103.6f), PointF(252, 110.4f), PointF(258, 115) }, 0.5f), C(120, 122, 166, 186), 2.2f);
        Stroke(g, Open({ PointF(234, 108), PointF(244, 109), PointF(253, 113) }, 0.5f), C(76, 16, 26, 70), 1.6f);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.35f);
        g.Restore(st);
    }
    // ---- 左耳鳍（在手与左侧头发后，露出尖与腹面）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(85.0f, 72.0f);
        g.ScaleTransform(1.15f, 1.06f);
        g.RotateTransform(-finWig * 5.0f);
        g.TranslateTransform(-96.0f, -74.0f);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(88, 74.6f), PointF(93, 75.4f), PointF(98, 77.4f), PointF(103, 80), PointF(108.6f, 82.6f),
            PointF(107.6f, 86), PointF(103.6f, 85.8f), PointF(100.6f, 88.4f), PointF(96.6f, 85.4f), PointF(93, 84.6f),
            PointF(90, 81.6f), PointF(87.6f, 78)
        }, 0.42f);
        FillVGradN(g, belly, 74.0f, 89.0f, { C(255, 212, 218, 242), C(255, 194, 202, 232), C(255, 166, 176, 214) });
        Stroke(g, belly, C(210, 104, 112, 150), 1.05f);
        Stroke(g, Open({ PointF(91, 78), PointF(98, 81), PointF(105, 83.4f) }, 0.5f), C(150, 136, 150, 190), 1.0f);
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(83, 68.4f), PointF(86.6f, 64.6f), PointF(92, 64.4f), PointF(98, 67.2f), PointF(103.6f, 71), PointF(108.8f, 76.4f),
            PointF(104, 77), PointF(98, 75), PointF(92.6f, 73.4f), PointF(87.6f, 72.4f), PointF(84, 71)
        }, 0.42f);
        FillVGradN(g, fin, 64.0f, 78.0f, { C(255, 70, 86, 144), C(255, 50, 64, 116), C(255, 36, 48, 94) });
        GraphicsState cs = g.Save();
        g.SetClip(&fin);
        Stroke(g, Open({ PointF(85.4f, 67.4f), PointF(92, 66.6f), PointF(100, 70.4f), PointF(106.6f, 74.8f) }, 0.5f), C(116, 118, 162, 182), 1.9f);
        g.Restore(cs);
        Stroke(g, fin, kFinLine, 1.35f);
        g.Restore(st);
    }
}

// ---------------------------------------------------------------- 10. 眼睛（竖椭圆大眼：深靛上缘 → 亮天蓝下缘，左上大高光）
inline void DrawEye(Graphics& g, float cx, float cy, float dir, float rxo, float ryo,
                    float ix, float iy, float irx, float iry, const Pose& p) {
    const float lx = Sat(p.lookX, -1.0f, 1.0f), ly = Sat(p.lookY, -1.0f, 1.0f);

    // ---- 闭眼 / 眯眼 / 睡着 / 生气
    const bool closed = p.blink > 0.72f;
    const bool smile = p.happy > 0.5f;
    const bool asleep = p.sleep > 0.5f;
    const bool angry = p.angry > 0.5f;
    if (smile || asleep) {
        // 开心/睡着：向上弯的月牙眼
        Stroke(g, Open({ PointF(cx - rxo * 0.94f, cy + ryo * 0.26f), PointF(cx - rxo * 0.44f, cy - ryo * 0.30f), PointF(cx, cy - ryo * 0.44f), PointF(cx + rxo * 0.44f, cy - ryo * 0.30f), PointF(cx + rxo * 0.94f, cy + ryo * 0.26f) }, 0.5f), kLash, 2.6f);
        Stroke(g, Open({ PointF(cx - dir * rxo * 0.98f, cy + ryo * 0.26f), PointF(cx - dir * rxo * 1.2f, cy + ryo * 0.06f) }, 0.5f), kLash, 1.4f);
        return;
    }
    if (closed) {
        // 眨眼：向下弯的闭合眼线
        Stroke(g, Open({ PointF(cx - rxo * 0.96f, cy + ryo * 0.02f), PointF(cx - rxo * 0.46f, cy + ryo * 0.34f), PointF(cx, cy + ryo * 0.42f), PointF(cx + rxo * 0.46f, cy + ryo * 0.34f), PointF(cx + rxo * 0.96f, cy + ryo * 0.02f) }, 0.5f), kLash, 2.5f);
        Stroke(g, Open({ PointF(cx - dir * rxo * 0.98f, cy + ryo * 0.04f), PointF(cx - dir * rxo * 1.24f, cy - ryo * 0.18f) }, 0.5f), kLash, 1.5f);
        return;
    }
    if (angry) {
        // 生气：> < 斜线 + 压低的眼形
        const float s = dir;
        Stroke(g, Open({ PointF(cx - s * rxo * 0.9f, cy - ryo * 0.56f), PointF(cx, cy + ryo * 0.04f), PointF(cx - s * rxo * 0.9f, cy + ryo * 0.62f) }, 0.4f), kLash, 2.6f);
        Stroke(g, Open({ PointF(cx + s * rxo * 0.62f, cy - ryo * 0.62f), PointF(cx - s * rxo * 0.1f, cy - ryo * 0.24f) }, 0.5f), kLash, 1.9f);
        return;
    }

    // ---- 睁眼
    // 眼白
    GraphicsPath sclera;
    sclera.AddEllipse(cx - rxo, cy - ryo, rxo * 2.0f, ryo * 2.0f);
    FillVGradN(g, sclera, cy - ryo, cy + ryo, { C(255, 232, 238, 246), C(255, 250, 249, 251), C(255, 248, 246, 248) });

    GraphicsState cs = g.Save();
    g.SetClip(&sclera);
    // 上眼睑投在眼白上的阴影
    FillBlob(g, cx, cy - ryo * 0.86f, rxo * 1.12f, ryo * 0.56f, C(110, 96, 108, 154), C(0, 96, 108, 154));
    // 眼白外侧淡蓝阴影
    FillBlob(g, cx - dir * rxo * 0.86f, cy + ryo * 0.1f, rxo * 0.34f, ryo * 0.8f, C(70, 196, 208, 232), C(0, 196, 208, 232));
    // 虹膜
    const float jx = ix + lx * 1.7f, jy = iy + ly * 1.4f;
    {
        GraphicsPath iris;
        iris.AddEllipse(jx - irx, jy - iry, irx * 2.0f, iry * 2.0f);
        FillVGradN(g, iris, jy - iry, jy + iry, {
            C(255, 14, 24, 54), C(255, 14, 30, 72), C(255, 18, 48, 110), C(255, 24, 74, 150),
            C(255, 36, 104, 184), C(255, 64, 148, 220), C(255, 108, 188, 242), C(255, 168, 228, 252)
        });
        GraphicsState is = g.Save();
        g.SetClip(&iris);
        // 上半暗影
        FillBlob(g, jx, jy - iry * 0.5f, irx * 1.06f, iry * 0.66f, C(172, 8, 14, 38), C(0, 8, 14, 38));
        // 瞳孔
        FillBlob(g, jx, jy - iry * 0.02f, irx * 0.52f, iry * 0.58f, C(240, 8, 14, 34), C(0, 8, 14, 34));
        // 下半亮青新月
        FillBlob(g, jx, jy + iry * 0.60f, irx * 0.76f, iry * 0.34f, C(178, 132, 210, 248), C(0, 132, 210, 248));
        FillBlob(g, jx, jy + iry * 0.84f, irx * 0.5f, iry * 0.16f, C(160, 208, 244, 255), C(0, 208, 244, 255));
        // 虹膜内环线（略亮）
        StrokeArc(g, jx, jy, irx * 0.78f, iry * 0.78f, 30.0f, 120.0f, C(120, 150, 216, 250), 1.0f);
        // 高光：左上大圆 + 右下小点
        FillEllipseC(g, jx - irx * 0.34f, jy - iry * 0.40f, irx * 0.32f, iry * 0.25f, C(255, 255, 255, 255));
        FillEllipseC(g, jx + irx * 0.08f, jy - iry * 0.56f, irx * 0.12f, iry * 0.085f, C(210, 240, 252, 250));
        FillEllipseC(g, jx + irx * 0.42f, jy + iry * 0.32f, irx * 0.15f, iry * 0.12f, C(220, 244, 255, 215));
        FillEllipseC(g, jx - irx * 0.56f, jy + iry * 0.12f, irx * 0.10f, iry * 0.08f, C(170, 200, 240, 180));
        g.Restore(is);
        Stroke(g, iris, kIrisRim, 1.0f);
    }
    g.Restore(cs);

    // 上睫毛（沿眼眶上缘的粗弧，外眼角翘尾）
    const float o = dir;  // -1 左眼（外眼角在左）/ +1 右眼（外眼角在右）
    Stroke(g, Open({
        PointF(cx + o * rxo * 1.04f, cy - ryo * 0.16f), PointF(cx + o * rxo * 0.90f, cy - ryo * 0.68f),
        PointF(cx + o * rxo * 0.44f, cy - ryo * 1.02f), PointF(cx, cy - ryo * 1.09f),
        PointF(cx - o * rxo * 0.48f, cy - ryo * 1.02f), PointF(cx - o * rxo * 0.88f, cy - ryo * 0.70f),
        PointF(cx - o * rxo * 1.02f, cy - ryo * 0.22f)
    }, 0.5f), kLash, 3.0f);
    // 外眼角翘尾（两根）
    Stroke(g, Open({ PointF(cx + o * rxo * 0.94f, cy - ryo * 0.44f), PointF(cx + o * rxo * 1.24f, cy - ryo * 0.70f), PointF(cx + o * rxo * 1.42f, cy - ryo * 0.84f) }, 0.5f), kLash, 2.0f);
    Stroke(g, Open({ PointF(cx + o * rxo * 1.0f, cy - ryo * 0.22f), PointF(cx + o * rxo * 1.3f, cy - ryo * 0.3f) }, 0.5f), kLash, 1.45f);
    // 双眼皮线
    Stroke(g, Open({ PointF(cx + o * rxo * 0.52f, cy - ryo * 1.24f), PointF(cx, cy - ryo * 1.34f), PointF(cx - o * rxo * 0.56f, cy - ryo * 1.22f) }, 0.5f), C(150, 132, 96, 110), 0.85f);
    // 下眼睑细线
    Stroke(g, Open({ PointF(cx + o * rxo * 0.86f, cy + ryo * 0.62f), PointF(cx + o * rxo * 0.3f, cy + ryo * 0.98f), PointF(cx - o * rxo * 0.36f, cy + ryo * 0.96f), PointF(cx - o * rxo * 0.86f, cy + ryo * 0.56f) }, 0.5f), C(150, 124, 100, 134), 0.9f);
}

// ---------------------------------------------------------------- 11. 嘴（张开的笑口：上平下圆的 D 形，珊瑚粉渐变）
inline void DrawMouth(Graphics& g, const Pose& p) {
    const float k = 0.93f * (1.0f + 0.15f * Sat(p.mouth, 0.0f, 1.0f));
    const float mx = 170.3f, my = 103.0f;
    auto S = [&](float x, float y) { return PointF(mx + x * k, my + y * k); };

    if (p.angry > 0.5f) {
        // 生气嘟嘴
        GraphicsPath m;
        AddClosed(m, { S(-3.6f, 2.8f), S(-1.8f, 1.5f), S(0.0f, 3.0f), S(1.8f, 1.5f), S(3.6f, 2.8f), S(1.8f, 5.0f), S(-1.8f, 5.0f) }, 0.45f);
        FillSolid(g, m, C(255, 244, 170, 154));
        Stroke(g, m, C(230, 120, 58, 64), 1.15f);
        return;
    }
    if (p.sleep > 0.5f) {
        GraphicsPath m;
        m.AddEllipse(mx - 2.8f, my - 0.4f, 5.6f, 6.2f);
        FillSolid(g, m, C(255, 236, 150, 138));
        Stroke(g, m, C(225, 120, 58, 64), 1.15f);
        return;
    }

    GraphicsPath m;
    AddClosed(m, {
        S(-9.4f, -6.8f), S(-5.6f, -5.8f), S(-1.6f, -5.3f), S(2.4f, -5.4f), S(6.4f, -5.8f), S(9.8f, -6.4f),
        S(10.6f, -3.4f), S(10.4f, 0.2f), S(9.2f, 3.8f), S(6.8f, 6.2f), S(3.4f, 7.6f), S(-0.2f, 7.9f),
        S(-3.8f, 7.5f), S(-6.8f, 6.0f), S(-8.8f, 3.4f), S(-9.8f, 0.2f), S(-9.8f, -3.0f)
    }, 0.42f);
    FillVGradN(g, m, my - 7.0f * k, my + 8.0f * k, {
        C(255, 228, 122, 120), C(255, 244, 154, 140), C(255, 251, 178, 160), C(255, 253, 204, 186)
    });
    GraphicsState cs = g.Save();
    g.SetClip(&m);
    // 上内缘暗影
    FillBlob(g, mx, my - 4.4f * k, 8.4f * k, 2.2f * k, C(150, 190, 100, 102), C(0, 190, 100, 102));
    // 左右嘴角暗影
    FillBlob(g, mx - 8.2f * k, my - 0.4f * k, 2.6f * k, 4.0f * k, C(90, 196, 108, 108), C(0, 196, 108, 108));
    FillBlob(g, mx + 8.6f * k, my - 0.4f * k, 2.6f * k, 4.0f * k, C(90, 196, 108, 108), C(0, 196, 108, 108));
    // 舌头
    FillBlob(g, mx, my + 5.8f * k, 6.2f * k, 2.9f * k, C(190, 253, 198, 182), C(0, 253, 198, 182));
    g.Restore(cs);
    Stroke(g, m, C(232, 112, 54, 60), 1.3f);
    // 嘴角上挑短线
    Stroke(g, Open({ S(-9.4f, -6.8f), S(-10.8f, -8.2f) }, 0.5f), C(225, 112, 54, 60), 1.15f);
    Stroke(g, Open({ S(9.8f, -6.4f), S(11.2f, -7.8f) }, 0.5f), C(225, 112, 54, 60), 1.15f);
}

// 蓝色小蝴蝶结（发箍两端）
inline void DrawBow(Graphics& g, float cx, float cy, float s, float rotDeg) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.RotateTransform(rotDeg);
    g.ScaleTransform(s, s);
    // 飘带（两条带尾向下）
    GraphicsPath t1, t2;
    t1.AddPolygon((const PointF[]){ PointF(-1.6f, 2.4f), PointF(-6.4f, 15.6f), PointF(-3.0f, 14.2f), PointF(-1.0f, 17.4f), PointF(1.4f, 3.6f) }, 5);
    t2.AddPolygon((const PointF[]){ PointF(1.6f, 2.4f), PointF(6.4f, 15.6f), PointF(3.0f, 14.2f), PointF(1.0f, 17.4f), PointF(-1.4f, 3.6f) }, 5);
    FillVGrad(g, t1, 2.0f, 18.0f, C(255, 100, 182, 244), C(255, 52, 132, 208));
    Stroke(g, t1, kBowLine, 1.15f);
    FillVGrad(g, t2, 2.0f, 18.0f, C(255, 100, 182, 244), C(255, 52, 132, 208));
    Stroke(g, t2, kBowLine, 1.15f);
    // 两环
    GraphicsPath l, r;
    AddClosed(l, {
        PointF(-0.6f, -0.8f), PointF(-4.2f, -5.8f), PointF(-9.8f, -7.4f), PointF(-13.8f, -4.6f), PointF(-14.4f, 1.4f),
        PointF(-11.6f, 6.2f), PointF(-6.2f, 6.8f), PointF(-1.8f, 3.6f)
    }, 0.44f);
    AddClosed(r, {
        PointF(0.6f, -0.8f), PointF(4.2f, -5.8f), PointF(9.8f, -7.4f), PointF(13.8f, -4.6f), PointF(14.4f, 1.4f),
        PointF(11.6f, 6.2f), PointF(6.2f, 6.8f), PointF(1.8f, 3.6f)
    }, 0.44f);
    FillVGradN(g, l, -8.0f, 7.4f, { C(255, 176, 228, 255), C(255, 112, 194, 248), C(255, 62, 146, 218) });
    Stroke(g, l, kBowLine, 1.2f);
    FillVGradN(g, r, -8.0f, 7.4f, { C(255, 176, 228, 255), C(255, 112, 194, 248), C(255, 62, 146, 218) });
    Stroke(g, r, kBowLine, 1.2f);
    // 环内折痕 + 受光
    Stroke(g, Open({ PointF(-2.2f, 0.2f), PointF(-7.4f, -2.6f), PointF(-12.0f, -2.0f) }, 0.5f), C(230, 28, 80, 146), 1.25f);
    Stroke(g, Open({ PointF(2.2f, 0.2f), PointF(7.4f, -2.6f), PointF(12.0f, -2.0f) }, 0.5f), C(230, 28, 80, 146), 1.25f);
    Stroke(g, Open({ PointF(-4.6f, -4.4f), PointF(-9.0f, -5.6f), PointF(-12.6f, -3.6f) }, 0.5f), C(190, 206, 244, 252), 1.6f);
    Stroke(g, Open({ PointF(4.6f, -4.4f), PointF(9.0f, -5.6f), PointF(12.6f, -3.6f) }, 0.5f), C(190, 206, 244, 252), 1.6f);
    Stroke(g, Open({ PointF(-4.2f, 3.8f), PointF(-8.4f, 5.2f) }, 0.5f), C(220, 26, 70, 130), 1.2f);
    Stroke(g, Open({ PointF(4.2f, 3.8f), PointF(8.4f, 5.2f) }, 0.5f), C(220, 26, 70, 130), 1.2f);
    // 结
    {
        GraphicsPath k;
        k.AddEllipse(-3.3f, -3.9f, 6.6f, 7.8f);
        FillVGrad(g, k, -4.0f, 4.0f, C(255, 180, 230, 255), C(255, 72, 152, 222));
        Stroke(g, k, kBowLine, 1.15f);
        FillEllipseC(g, -1.1f, -1.6f, 1.2f, 1.0f, C(200, 224, 250, 255));
    }
    g.Restore(st);
}

// ---------------------------------------------------------------- 12. 头部（脸 + 五官 + 刘海 + 鬓发 + 呆毛 + 发箍 + 蝴蝶结）
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    const float sw = Sat(hairSway, -1.6f, 1.6f);
    (void)sw;

    // ---- 脸（略随参考歪头：左高右低）
    {
        GraphicsPath face;
        AddClosed(face, {
            PointF(135, 56), PointF(131.6f, 65), PointF(130.4f, 75), PointF(130.8f, 85), PointF(133.4f, 94), PointF(138.6f, 101.6f),
            PointF(146, 107.6f), PointF(155, 111.6f), PointF(165, 114.2f), PointF(174, 115.4f), PointF(183, 114.8f),
            PointF(192, 112), PointF(200.6f, 107.8f), PointF(207.6f, 102), PointF(212.6f, 95), PointF(214.8f, 87),
            PointF(214.8f, 78.4f), PointF(212.4f, 69.4f), PointF(207.8f, 61.4f), PointF(201, 56), PointF(191, 53),
            PointF(179, 52), PointF(165, 52.6f), PointF(151, 55), PointF(142, 56.6f)
        }, 0.42f);
        FillVGradN(g, face, 51.0f, 117.0f, {
            C(255, 255, 243, 231), C(255, 254, 235, 221), C(255, 251, 225, 211), C(255, 248, 214, 198)
        });
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        // 刘海投在额头/脸颊上的柔影
        FillBlob(g, 176, 63, 38, 10, C(95, 236, 200, 186), C(0, 236, 200, 186));
        FillBlob(g, 142, 76, 9, 9, C(66, 234, 198, 184), C(0, 234, 198, 184));
        FillBlob(g, 211, 82, 8, 9, C(64, 234, 198, 184), C(0, 234, 198, 184));
        // 两颊红晕
        FillBlob(g, 147.6f, 92.8f, 11.0f, 6.0f, C(180, 250, 146, 136), C(0, 250, 146, 136));
        FillBlob(g, 147.4f, 93.2f, 6.4f, 3.4f, C(112, 252, 160, 146), C(0, 252, 160, 146));
        FillBlob(g, 199.4f, 99.8f, 11.4f, 6.2f, C(176, 250, 146, 136), C(0, 250, 146, 136));
        FillBlob(g, 199.4f, 100.2f, 6.6f, 3.5f, C(108, 252, 160, 146), C(0, 252, 160, 146));
        // 脸侧暗部
        FillBlob(g, 133, 90, 5, 13, C(70, 236, 204, 188), C(0, 236, 204, 188));
        FillBlob(g, 214, 94, 5, 12, C(70, 236, 204, 188), C(0, 236, 204, 188));
        // 下巴高光
        FillBlob(g, 175, 111.6f, 8, 2.8f, C(90, 255, 251, 245), C(0, 255, 251, 245));
        // 鼻点
        FillEllipseC(g, 171.4f, 94.6f, 0.95f, 0.7f, C(140, 214, 166, 152));
        g.Restore(cs);
        Stroke(g, face, kSkinLine, 0.95f);
    }

    // ---- 嘴与双眼（左眼略高、右眼略低，随歪头）
    DrawMouth(g, p);
    DrawEye(g, 154.6f, 82.8f, -1.0f, 10.6f, 9.4f, 155.0f, 84.0f, 7.2f, 6.9f, p);
    DrawEye(g, 192.2f, 90.0f, +1.0f, 11.2f, 9.9f, 191.6f, 91.4f, 7.3f, 7.5f, p);

    // ---- 眉毛（大部分被刘海遮住，只在两处额缺口露出一点）
    if (p.angry > 0.5f) {
        Stroke(g, Open({ PointF(180.6f, 74.6f), PointF(186.6f, 77.0f), PointF(193.0f, 80.6f) }, 0.5f), C(225, 118, 86, 96), 2.2f);
        Stroke(g, Open({ PointF(144.6f, 73.6f), PointF(151.4f, 71.2f), PointF(158.6f, 71.8f) }, 0.5f), C(225, 118, 86, 96), 2.0f);
    } else {
        Stroke(g, Open({ PointF(147.4f, 73.4f), PointF(152.4f, 71.4f), PointF(158.0f, 71.8f) }, 0.5f), C(190, 150, 96, 88), 1.25f);
        Stroke(g, Open({ PointF(187.4f, 81.4f), PointF(193.0f, 79.8f), PointF(198.6f, 81.2f) }, 0.5f), C(190, 150, 96, 88), 1.25f);
    }

    // ---- 刘海 + 两侧鬓发（整片闭合路径：两处额缺口 + 中央发缕）+ 右鬓外侧小发尖
    {
        GraphicsPath fr;
        AddClosed(fr, {
            // 左鬓尖 → 内缘向上
            PointF(126.4f, 103), PointF(129.6f, 98.2f), PointF(133.6f, 93.4f), PointF(138.0f, 90.8f), PointF(141.2f, 91.4f),
            // 左侧小发尖（悬在左脸颊上）
            PointF(146.2f, 95.8f),
            // 左发片内缘向上（贴脸）→ 左额缺口左缘 → 缺口顶
            PointF(143.6f, 91.2f), PointF(141.0f, 87.4f), PointF(141.8f, 83.0f), PointF(144.2f, 78.6f), PointF(147.2f, 74.8f),
            PointF(150.6f, 70.8f), PointF(153.8f, 67.0f), PointF(156.6f, 63.2f), PointF(159.0f, 59.6f), PointF(161.2f, 55.8f),
            // 左发内钩（向左额缺口内伸出的内钩尖）
            PointF(159.0f, 58.8f), PointF(156.2f, 62.2f), PointF(153.4f, 65.8f), PointF(151.4f, 69.0f), PointF(153.0f, 71.4f),
            PointF(156.4f, 73.2f), PointF(159.6f, 74.4f), PointF(161.8f, 75.8f),
            // 中央发束左缘（自缺口顶下行）
            PointF(161.6f, 72.6f), PointF(162.4f, 68.4f), PointF(163.0f, 63.6f), PointF(163.4f, 59.2f), PointF(164.0f, 55.4f),
            PointF(163.6f, 60.0f), PointF(163.2f, 64.4f), PointF(163.0f, 68.4f), PointF(163.4f, 72.0f), PointF(164.4f, 75.4f),
            PointF(166.2f, 78.2f), PointF(168.4f, 80.6f), PointF(170.6f, 82.8f), PointF(171.8f, 84.6f),
            // 中央发束下缘：三个小尖 + 浅缺口
            PointF(170.4f, 86.8f), PointF(173.2f, 84.4f), PointF(176.2f, 87.6f), PointF(179.4f, 84.4f), PointF(181.2f, 86.2f), PointF(183.4f, 83.8f),
            // 中央发束右缘向上 = 右额缺口左缘
            PointF(186.0f, 81.6f), PointF(188.2f, 79.2f), PointF(189.8f, 76.4f), PointF(191.2f, 73.0f), PointF(192.2f, 69.0f),
            PointF(193.4f, 65.0f), PointF(194.8f, 62.0f), PointF(196.2f, 60.4f),
            // 右额缺口右缘向下
            PointF(197.2f, 63.6f), PointF(197.6f, 67.0f), PointF(198.2f, 70.6f), PointF(199.0f, 74.2f), PointF(200.0f, 77.8f), PointF(201.4f, 80.8f),
            // 右侧发片内缘向下 → 小发尖
            PointF(203.8f, 83.4f), PointF(206.4f, 87.2f), PointF(208.2f, 92.0f), PointF(209.2f, 97.6f), PointF(209.0f, 102.4f), PointF(207.6f, 106.8f),
            // 小发尖外缘向上 → 与右鬓汇合处
            PointF(210.8f, 102.6f), PointF(213.4f, 96.6f), PointF(215.4f, 90.0f), PointF(216.8f, 83.4f), PointF(217.6f, 78.0f),
            // 右鬓内缘向下 → 右鬓尖
            PointF(217.8f, 85), PointF(218.8f, 92), PointF(221, 97.6f), PointF(225, 102.6f), PointF(231.8f, 106.6f),
            // 右鬓外缘向上 → 头顶外框 → 左侧外缘
            PointF(234.8f, 103.6f), PointF(235.6f, 96), PointF(234.8f, 88), PointF(233.2f, 79.6f), PointF(230.6f, 70.4f),
            PointF(227, 61.6f), PointF(222, 52.6f), PointF(215.6f, 44.6f), PointF(207.6f, 37.4f), PointF(198.4f, 31.6f),
            PointF(187.6f, 27), PointF(176, 24.4f), PointF(164, 24.6f), PointF(152, 27.4f), PointF(141.4f, 32.4f),
            PointF(132.4f, 39), PointF(125.4f, 47.6f), PointF(120.4f, 57), PointF(117.8f, 66.6f), PointF(117, 76.6f),
            PointF(117.8f, 86), PointF(120, 94), PointF(122.6f, 99.6f), PointF(124.4f, 102.4f)
        }, 0.36f);
        FillVGradN(g, fr, 24.0f, 108.0f, {
            C(255, 64, 87, 148), C(255, 60, 83, 142), C(255, 54, 75, 134), C(255, 45, 64, 122)
        });

        GraphicsState cs = g.Save();
        g.SetClip(&fr);
        // 发箍压在头发上的投影弧
        StrokeArc(g, 177, 72, 48.0f, 44.0f, 200.0f, 162.0f, C(96, 16, 28, 72), 9.0f);
        // ---- 头顶大高光（柔光团 + 亮芯）
        FillBlob(g, 158, 42, 16, 6.2f, C(76, 88, 134, 212), C(0, 88, 134, 212));
        FillBlob(g, 180, 38, 18, 5.6f, C(70, 92, 140, 214), C(0, 92, 140, 214));
        FillBlob(g, 198, 42, 11, 4.8f, C(64, 86, 132, 202), C(0, 86, 132, 202));
        FillBlob(g, 168, 47, 12, 3.6f, C(60, 86, 134, 200), C(0, 86, 134, 200));
        FillEllipseC(g, 152.0f, 40.6f, 5.2f, 1.7f, C(96, 102, 150, 214));
        FillEllipseC(g, 171.4f, 37.0f, 6.4f, 1.8f, C(90, 100, 150, 216));
        FillEllipseC(g, 190.6f, 38.6f, 4.8f, 1.6f, C(84, 98, 146, 208));
        FillEllipseC(g, 160.6f, 45.4f, 2.6f, 0.9f, C(70, 108, 158, 200));
        // ---- 刘海反光（蓝色亮条）
        Stroke(g, Open({ PointF(166.0f, 53), PointF(163.4f, 66), PointF(164.4f, 80) }, 0.5f), C(124, 90, 142, 220), 3.2f);
        Stroke(g, Open({ PointF(165.6f, 57), PointF(164.4f, 67), PointF(165.0f, 76) }, 0.5f), C(84, 120, 174, 236), 1.5f);
        Stroke(g, Open({ PointF(176.4f, 50), PointF(177.6f, 62), PointF(176.4f, 74) }, 0.5f), C(116, 88, 138, 210), 2.6f);
        Stroke(g, Open({ PointF(176.6f, 54), PointF(177.2f, 62), PointF(176.8f, 68) }, 0.5f), C(80, 116, 170, 228), 1.3f);
        Stroke(g, Open({ PointF(149.6f, 68), PointF(146.4f, 76), PointF(144.6f, 86) }, 0.5f), C(108, 86, 134, 198), 2.2f);
        Stroke(g, Open({ PointF(134.2f, 74), PointF(131.4f, 84), PointF(131.4f, 94) }, 0.5f), C(80, 104, 150, 210), 1.5f);
        Stroke(g, Open({ PointF(198.6f, 54), PointF(204.4f, 63), PointF(208.4f, 74) }, 0.5f), C(114, 88, 136, 206), 2.6f);
        Stroke(g, Open({ PointF(207.4f, 80), PointF(211.6f, 82.4f), PointF(215.0f, 84.4f) }, 0.5f), C(96, 104, 152, 212), 1.5f);
        // 右鬓受光弧
        Stroke(g, Open({ PointF(230.4f, 80), PointF(231.8f, 90), PointF(230.4f, 99), PointF(227.6f, 104) }, 0.5f), C(136, 104, 154, 208), 2.0f);
        // 左鬓受光弧
        Stroke(g, Open({ PointF(120.6f, 68), PointF(118.2f, 80), PointF(119.2f, 90), PointF(122.6f, 97) }, 0.5f), C(126, 96, 144, 202), 2.0f);
        // ---- 发旋分缝暗线（向各发缕散开）
        Stroke(g, Open({ PointF(179.6f, 25.6f), PointF(176.4f, 42), PointF(174.4f, 58), PointF(176.6f, 74), PointF(179.4f, 84) }, 0.5f), C(98, 18, 30, 68), 1.3f);
        Stroke(g, Open({ PointF(167.6f, 26.2f), PointF(155.6f, 42), PointF(148.6f, 58), PointF(146.4f, 70) }, 0.5f), C(100, 18, 30, 64), 1.25f);
        Stroke(g, Open({ PointF(186.6f, 26.6f), PointF(194.6f, 42), PointF(198.6f, 58), PointF(201.4f, 72) }, 0.5f), C(100, 18, 30, 64), 1.25f);
        Stroke(g, Open({ PointF(160.4f, 26.8f), PointF(142.4f, 40), PointF(132.4f, 55), PointF(128.4f, 72) }, 0.5f), C(100, 18, 30, 60), 1.2f);
        Stroke(g, Open({ PointF(192.4f, 28.2f), PointF(207.4f, 42), PointF(216.4f, 58), PointF(221.4f, 74) }, 0.5f), C(100, 18, 30, 60), 1.2f);
        // 发缕细亮丝
        Stroke(g, Open({ PointF(172.6f, 28), PointF(167.4f, 44), PointF(164.4f, 60) }, 0.5f), C(104, 104, 150, 192), 1.2f);
        Stroke(g, Open({ PointF(182.6f, 29), PointF(186.6f, 44), PointF(188.4f, 58) }, 0.5f), C(104, 104, 150, 192), 1.2f);
        Stroke(g, Open({ PointF(150.4f, 30), PointF(139.4f, 43), PointF(133.4f, 58) }, 0.5f), C(100, 100, 144, 182), 1.15f);
        Stroke(g, Open({ PointF(201.4f, 34), PointF(211.4f, 47), PointF(218.4f, 62) }, 0.5f), C(100, 100, 144, 182), 1.15f);
        // ---- 额缺口内沿暗边（头发的厚度）
        Stroke(g, Open({ PointF(159.6f, 58.6f), PointF(156.4f, 62.0f), PointF(153.4f, 65.8f), PointF(150.8f, 69.0f), PointF(148.8f, 72.2f), PointF(147.6f, 75.8f) }, 0.5f), C(140, 22, 36, 90), 1.5f);
        Stroke(g, Open({ PointF(163.2f, 62.6f), PointF(163.0f, 67.4f), PointF(163.4f, 71.6f), PointF(164.6f, 75.4f), PointF(166.4f, 78.4f), PointF(168.6f, 80.8f) }, 0.5f), C(140, 22, 36, 88), 1.45f);
        Stroke(g, Open({ PointF(197.2f, 63.6f), PointF(197.6f, 67.0f), PointF(198.2f, 70.6f), PointF(199.0f, 74.2f), PointF(200.0f, 77.8f), PointF(201.4f, 80.8f) }, 0.5f), C(140, 22, 36, 90), 1.5f);
        Stroke(g, Open({ PointF(194.8f, 62.0f), PointF(193.4f, 65.2f), PointF(192.2f, 69.2f), PointF(191.0f, 73.2f), PointF(189.4f, 76.8f), PointF(187.4f, 79.6f), PointF(185.6f, 81.8f) }, 0.5f), C(140, 22, 36, 88), 1.45f);
        // 中央发缕内侧暗边（沿下缘）
        Stroke(g, Open({ PointF(166.4f, 78.4f), PointF(168.8f, 80.8f), PointF(171.2f, 83.6f) }, 0.5f), C(124, 22, 36, 84), 1.35f);
        Stroke(g, Open({ PointF(184.4f, 82.2f), PointF(182.6f, 84.6f) }, 0.5f), C(124, 22, 36, 80), 1.25f);
        // 鬓发内侧阴影
        FillBlob(g, 122, 94, 4.5f, 9, C(96, 30, 44, 96), C(0, 30, 44, 96));
        FillBlob(g, 232, 96, 4.5f, 10, C(96, 30, 44, 96), C(0, 30, 44, 96));
        // 侧发细丝线
        Stroke(g, Open({ PointF(131.6f, 72), PointF(128.2f, 84), PointF(126.8f, 96), PointF(127.4f, 102) }, 0.5f), C(110, 20, 32, 72), 1.15f);
        Stroke(g, Open({ PointF(219.6f, 84), PointF(223.6f, 92), PointF(228, 100), PointF(231, 104.6f) }, 0.5f), C(110, 20, 32, 72), 1.2f);
        g.Restore(cs);
        Stroke(g, fr, C(228, 22, 32, 72), 1.25f);
    }

    // ---- 呆毛（发箍上方翘起的一小缕）
    {
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(198.6f, 24.6f), PointF(200.6f, 18.0f), PointF(205.4f, 12.8f), PointF(211.4f, 10.0f), PointF(216.0f, 10.2f),
            PointF(213.4f, 13.8f), PointF(208.6f, 16.4f), PointF(204.6f, 20.8f), PointF(203.4f, 26.0f)
        }, 0.44f);
        FillVGrad(g, ah, 10.0f, 26.0f, C(255, 74, 100, 164), C(255, 52, 74, 136));
        Stroke(g, ah, C(228, 22, 32, 72), 1.2f);
    }

    // ---- 白色荷叶发箍（一圈圆润褶瓣 + 光滑白箍带）
    {
        const float hcx = 177.0f, hcy = 72.0f, hrx = 57.0f, hry = 53.0f;
        const float a0 = 198.0f, a1 = 364.0f;
        const int NP = 22;
        const float step = (a1 - a0) / (float)NP;
        for (int i = 0; i < NP; ++i) {
            const float jit = ((i % 2 == 0) ? 0.7f : -0.6f);
            const float deg = a0 + ((float)i + 0.5f) * step + jit;
            const float rad = deg * kPi / 180.0f;
            const float cr = std::cos(rad), sr = std::sin(rad);
            const float R = hrx * hry / std::sqrt(hry * hry * cr * cr + hrx * hrx * sr * sr);
            const float w = 10.7f + ((i % 3 == 0) ? 0.7f : ((i % 3 == 1) ? -0.35f : 0.2f));
            const float hgt = 11.2f + ((i % 2 == 0) ? 0.45f : -0.35f);
            const float base = R - 2.4f;

            GraphicsState ps = g.Save();
            g.TranslateTransform(hcx, hcy);
            g.RotateTransform(deg + 90.0f);
            GraphicsPath pet;
            AddRoundRect(pet, -w * 0.5f, -(R + hgt - 2.4f), w, hgt, 3.2f);
            FillVGradN(g, pet, -(R + hgt - 2.4f), -base, {
                C(255, 252, 252, 253), C(255, 242, 243, 247), C(255, 222, 224, 231), C(255, 206, 208, 216)
            });
            GraphicsState pcs = g.Save();
            g.SetClip(&pet);
            // 瓣根阴影
            FillBlob(g, 0.3f, -(R - 0.6f), w * 0.46f, 3.0f, C(118, 150, 154, 172), C(0, 150, 156, 176));
            // 瓣中缝
            Stroke(g, Open({ PointF(0.2f, -(R + hgt - 5.0f)), PointF(-0.2f, -(R + 3.6f)) }, 0.5f), C(90, 148, 152, 174), 0.8f);
            // 瓣尖高光
            FillEllipseC(g, -0.8f, -(R + hgt - 3.8f), w * 0.27f, 1.5f, C(190, 255, 255, 255));
            // 一侧微暗（相邻瓣遮挡）
            FillBlob(g, w * 0.38f, -(R + hgt * 0.42f), w * 0.26f, hgt * 0.5f, C(80, 184, 186, 206), C(0, 184, 186, 206));
            g.Restore(pcs);
            Stroke(g, pet, C(184, 116, 124, 160), 0.92f);
            g.Restore(ps);
        }
        // 光滑白箍带（压在瓣根上）
        StrokeArc(g, hcx, hcy, 54.6f, 50.8f, a0, a1 - a0, C(255, 241, 241, 245), 7.4f);
        StrokeArc(g, hcx, hcy, 51.0f, 47.2f, a0 + 0.6f, a1 - a0 - 1.2f, C(242, 182, 188, 208), 1.4f);
        StrokeArc(g, hcx, hcy, 58.2f, 54.4f, a0 + 0.6f, a1 - a0 - 1.2f, C(240, 184, 186, 206), 1.35f);
        StrokeArc(g, hcx, hcy, 55.0f, 51.2f, a0 + 3.0f, a1 - a0 - 6.0f, C(216, 255, 255, 255), 1.15f);
        // 箍带上的细褶棱（与瓣缝对应）
        for (int i = 0; i <= NP; ++i) {
            const float deg = a0 + (float)i * step;
            const float rad = deg * kPi / 180.0f;
            const float cr = std::cos(rad), sr = std::sin(rad);
            StrokeStraight(g, hcx + 51.2f * cr, hcy + 47.4f * sr, hcx + 58.0f * cr, hcy + 54.2f * sr, C(112, 150, 156, 138), 0.8f);
        }
    }

    // ---- 发箍两端的蓝色蝴蝶结（右大左小）
    DrawBow(g, 241.0f, 80.0f, 0.86f, 6.0f);
    DrawBow(g, 118.0f, 63.0f, 0.78f, -15.0f);
}

// ---------------------------------------------------------------- 13. 举起的左臂（在头发与耳鳍前，五指张开挥手）
inline void DrawArmLeft(Graphics& g, float arm) {
    GraphicsState st = g.Save();
    // 绕肩轻摆（arm 越大越往外举）
    g.TranslateTransform(150.0f, 126.0f);
    g.RotateTransform(-arm * 4.0f);
    g.TranslateTransform(-150.0f, -126.0f);

    // ---- 前臂 + 袖口（局部 +x 朝肩）
    {
        GraphicsState fs = g.Save();
        g.TranslateTransform(111.0f, 85.0f);
        g.ScaleTransform(1.0f, 0.80f);
        g.RotateTransform(47.1f);
        // 袖子
        GraphicsPath sleeve;
        AddClosed(sleeve, {
            PointF(4, -11.4f), PointF(14, -12.6f), PointF(28, -13.4f), PointF(42, -13.8f), PointF(50, -13.2f), PointF(53.4f, -10.6f),
            PointF(54, 10.8f), PointF(50.4f, 13.4f), PointF(40, 13.6f), PointF(26, 13.2f), PointF(12, 12.4f), PointF(4, 11.4f)
        }, 0.42f);
        FillVGradN(g, sleeve, -14.0f, 14.0f, { C(255, 62, 78, 136), C(255, 44, 56, 112), C(255, 30, 40, 88) });
        GraphicsState cs = g.Save();
        g.SetClip(&sleeve);
        Stroke(g, Open({ PointF(8, -10.2f), PointF(24, -11.6f), PointF(44, -12) }, 0.5f), C(110, 116, 172, 178), 2.4f);
        FillBlob(g, 30, -3.0f, 20, 7.5f, C(54, 110, 114, 172), C(0, 110, 114, 172));
        Stroke(g, Open({ PointF(10, 8.8f), PointF(28, 10.6f), PointF(46, 10.6f) }, 0.5f), C(78, 8, 14, 52), 2.8f);
        // 袖身金线
        Stroke(g, Open({ PointF(10, -6.6f), PointF(26, -7.8f), PointF(44, -8.0f) }, 0.5f), C(228, 206, 164, 150), 1.2f);
        // 袖子折痕
        Stroke(g, Open({ PointF(26, -9.4f), PointF(28.4f, 1.6f), PointF(26, 10.2f) }, 0.5f), C(78, 10, 18, 54), 1.35f);
        Stroke(g, Open({ PointF(40, -10.4f), PointF(42, 0.4f), PointF(40, 10.6f) }, 0.5f), C(78, 10, 18, 54), 1.25f);
        // 袖口投在袖身上的暗影
        FillBlob(g, 8.0f, 0.0f, 4.0f, 12.0f, C(96, 12, 20, 52), C(0, 14, 22, 56));
        g.Restore(cs);
        Stroke(g, sleeve, kDressLine, 1.35f);

        // 深蓝袖口环（带金边与浅蓝内线）
        GraphicsPath cuff;
        AddClosed(cuff, {
            PointF(1.0f, -12.6f), PointF(7.0f, -11.8f), PointF(9.2f, -8.0f), PointF(9.4f, 0.0f), PointF(9.2f, 8.0f),
            PointF(7.0f, 11.8f), PointF(1.0f, 12.6f), PointF(-1.0f, 8.0f), PointF(-1.0f, -8.0f)
        }, 0.42f);
        FillVGradN(g, cuff, -13.0f, 13.0f, { C(255, 76, 94, 152), C(255, 46, 58, 114), C(255, 32, 42, 90) });
        GraphicsState ccs = g.Save();
        g.SetClip(&cuff);
        Stroke(g, Open({ PointF(4.0f, -11.4f), PointF(4.8f, 0.0f), PointF(4.0f, 11.4f) }, 0.5f), C(240, 220, 180, 156), 1.25f);
        Stroke(g, Open({ PointF(1.4f, -9.0f), PointF(2.0f, -3.0f), PointF(2.0f, 3.0f), PointF(1.4f, 9.0f) }, 0.5f), C(130, 122, 178, 188), 1.5f);
        Stroke(g, Open({ PointF(7.2f, -10.6f), PointF(8.0f, 0.0f), PointF(7.2f, 10.6f) }, 0.5f), C(128, 160, 226, 174), 1.05f);
        FillEllipseC(g, 3.6f, 6.8f, 1.35f, 1.35f, C(255, 232, 192, 150));
        FillEllipseC(g, 3.2f, 6.4f, 0.55f, 0.5f, C(230, 255, 246, 228));
        g.Restore(ccs);
        Stroke(g, cuff, kDressLine, 1.25f);

        // 白色内衬袖口
        GraphicsPath wc;
        AddClosed(wc, {
            PointF(-6.0f, -7.6f), PointF(-3.4f, -9.2f), PointF(-1.2f, -8.8f), PointF(0.2f, 0.0f), PointF(-1.2f, 8.8f),
            PointF(-3.4f, 9.2f), PointF(-6.0f, 7.6f), PointF(-7.2f, 0.0f)
        }, 0.44f);
        FillVGrad(g, wc, -9.0f, 9.0f, C(255, 252, 251, 253), C(255, 222, 226, 239));
        Stroke(g, wc, C(120, 128, 162, 185), 0.85f);
        g.Restore(fs);
    }

    // ---- 手（五指张开，掌心朝前）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(110.5f, 88.5f);
        g.ScaleTransform(0.82f, 0.82f);
        g.RotateTransform(-116.6f);

        auto capsule = [&](float x0, float y0, float x1, float y1, float r, Color fill) {
            Pen po(kSkinLine, 2.0f * r + 1.7f);
            po.SetStartCap(LineCapRound); po.SetEndCap(LineCapRound);
            g.DrawLine(&po, x0, y0, x1, y1);
            Pen pf(fill, 2.0f * r);
            pf.SetStartCap(LineCapRound); pf.SetEndCap(LineCapRound);
            g.DrawLine(&pf, x0, y0, x1, y1);
        };
        // 四指（自拇指侧向小指侧）
        capsule(28.6f, 8.0f, 48.4f, 9.9f, 2.5f, C(255, 252, 238, 228));
        capsule(29.6f, 2.6f, 47.6f, 2.7f, 2.55f, C(255, 253, 240, 230));
        capsule(28.4f, -3.2f, 45.4f, -6.2f, 2.4f, C(255, 252, 238, 228));
        capsule(26.2f, -8.4f, 37.4f, -14.7f, 2.15f, C(255, 250, 236, 226));
        // 拇指（两节）
        capsule(17.0f, 7.4f, 27.2f, 11.8f, 3.0f, C(255, 253, 240, 230));
        capsule(27.0f, 11.8f, 35.8f, 15.6f, 2.75f, C(255, 254, 244, 234));

        // 手腕肤色
        GraphicsPath wr;
        AddClosed(wr, {
            PointF(-9, -6.0f), PointF(0, -6.8f), PointF(6, -6.4f), PointF(8, 0), PointF(6, 6.6f), PointF(0, 6.8f), PointF(-9, 6.0f)
        }, 0.42f);
        FillVGrad(g, wr, -7.0f, 7.0f, C(255, 255, 242, 230), C(255, 250, 224, 206));
        Stroke(g, wr, kSkinLine, 0.9f);

        // 掌面
        GraphicsPath pm;
        AddClosed(pm, {
            PointF(2, -6.4f), PointF(8, -9.6f), PointF(16, -11.2f), PointF(24, -11.4f), PointF(29, -8.0f), PointF(31, -2.0f),
            PointF(31, 4.0f), PointF(28, 9.6f), PointF(22, 11.6f), PointF(14, 11.2f), PointF(7, 9.4f), PointF(2, 6.4f)
        }, 0.44f);
        FillVGradN(g, pm, -11.6f, 12.0f, { C(255, 255, 245, 234), C(255, 253, 236, 222), C(255, 246, 216, 198) });
        Stroke(g, pm, kSkinLine, 0.92f);
        // 掌面柔影与掌纹
        FillBlob(g, 14, -3.0f, 10, 6.0f, C(84, 246, 214, 196), C(0, 246, 214, 196));
        FillBlob(g, 22, 4.0f, 7, 4.4f, C(80, 255, 250, 242), C(0, 255, 250, 242));
        Stroke(g, Open({ PointF(19, 4.8f), PointF(24.4f, 3.4f), PointF(28.6f, 5.2f) }, 0.5f), C(150, 178, 118, 104), 0.9f);
        Stroke(g, Open({ PointF(19, -2.0f), PointF(24.6f, -1.2f), PointF(29.2f, -3.2f) }, 0.5f), C(150, 178, 118, 104), 0.9f);
        Stroke(g, Open({ PointF(9, 4.6f), PointF(14, 6.4f), PointF(20, 6.2f) }, 0.5f), C(130, 186, 152, 132), 0.85f);
        g.Restore(hs);
    }
    g.Restore(st);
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

    // ---- 2. 后发（两侧长卷发，发梢青蓝；随头与呼吸轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(172.0f, 104.0f);
        g.RotateTransform(p.headTilt * 0.3f);
        g.TranslateTransform(-172.0f, -104.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 3. 双腿（左腿直立、右腿弯起）
    DrawLegs(g);

    // ---- 4. 身体（呼吸时腰腹轻微鼓起）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 190.0f);
        g.ScaleTransform(1.0f + 0.010f * br * amp, 1.0f + 0.007f * br * amp);
        g.TranslateTransform(-170.0f, -190.0f + bodyDy * 0.35f);
        DrawSkirt(g);
        DrawApron(g);
        DrawArmRight(g, arm);
        DrawBodice(g);
        DrawCollar(g);
        g.Restore(st);
    }

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(175.0f, 122.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-175.0f, -122.0f + bodyDy);
        DrawHead(g, p, hairSway);
        g.Restore(st);
    }

    // ---- 6b. 鲸鳍耳（从两鬓发际伸出，压在侧发之上、左臂之下）
    DrawFins(g, finWig);

    // ---- 7. 举起的左臂（在头发、耳鳍与左蝴蝶结前）
    DrawArmLeft(g, arm);

    // ---- 8. 睡着时飘出的 Zzz
    if (p.sleep > 0.5f) {
        for (int i = 0; i < 2; ++i) {
            const float ph = std::fmod(t * 0.45f + (float)i * 0.5f, 1.0f);
            const float a = std::sin(kPi * ph) * 0.75f;
            if (a <= 0.05f) continue;
            const float zx = 244.0f + ph * 14.0f + (float)i * 6.0f;
            const float zy = 46.0f - ph * 22.0f - (float)i * 4.0f;
            const float r = 4.0f + (float)i * 1.5f;
            const Color c = C((int)(a * 255.0f), 196, 222, 248);
            StrokeStraight(g, zx - r, zy - r, zx + r, zy - r, c, 1.8f);
            StrokeStraight(g, zx + r, zy - r, zx - r, zy + r, c, 1.8f);
            StrokeStraight(g, zx - r, zy + r, zx + r, zy + r, c, 1.8f);
        }
    }

    g.Restore(root);
}

}  // namespace whaleart
