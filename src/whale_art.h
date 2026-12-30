// whale_art.h —— 鲸鱼娘：纯 GDI+ 矢量绘制（不依赖任何位图资源）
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
    float kick = 0.0f;       // 右腿踢出角度（度，0 = 站立，负值向右踢出）
    float kickL = 0.0f;      // 左腿踢出角度（度，0 = 站立，正值向左踢出）
    float legL = 0.0f;       // 左腿摆动（度，绕胯部；正 = 向外摆，负 = 向内收）
    float legR = 0.0f;       // 右腿摆动（度，绕胯部；负 = 向外摆，正 = 向内收；飞踢时忽略）
    float legLiftL = 0.0f;   // 左脚抬起高度（逻辑像素，0 = 落地；抬起时腿被裙子遮短，像抬脚小碎步）
    float legLiftR = 0.0f;   // 右脚抬起高度（逻辑像素）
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
static const Color kHairMid    = C(255, 88, 106, 153);
static const Color kHairLow    = C(255, 100, 128, 170);
static const Color kHairTip    = C(255, 116, 152, 188);  // 发尾浅青蓝 #7498BC
static const Color kHairDeep   = C(255, 54, 66, 100);
static const Color kHairLine   = C(195, 40, 50, 84);
static const Color kHairShine  = C(150, 122, 146, 190);
static const Color kHairRidge  = C(185, 140, 172, 212);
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
static const Color kFinTop     = C(255, 62, 70, 106);
static const Color kFinBot     = C(255, 44, 50, 84);
static const Color kFinBelly   = C(255, 162, 164, 194);
static const Color kFinBellySh = C(230, 120, 124, 158);
static const Color kFinLine    = C(225, 26, 30, 52);
static const Color kTailTop    = C(255, 58, 68, 102);
static const Color kTailBot    = C(255, 42, 49, 80);
static const Color kTailBelly  = C(240, 102, 108, 142);
static const Color kTailLine   = C(220, 24, 28, 50);
static const Color kShoe       = C(255, 56, 60, 90);
static const Color kShoeDark   = C(255, 32, 36, 60);
static const Color kShoeLine   = C(235, 18, 20, 38);
static const Color kLash       = C(255, 46, 36, 42);
static const Color kIrisRim    = C(255, 38, 44, 76);
static const Color kWhaleInk   = C(255, 96, 102, 134);
static const Color kWhaleInkD  = C(255, 66, 74, 108);

inline Color Hs(Color c, int a) { return Color((BYTE)a, c.GetR(), c.GetG(), c.GetB()); }

// ---------------------------------------------------------------- 1. 鲸尾（裙后右侧伸出，向右上翘起分叉尾鳍）
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(240.0f, 250.0f);
    g.RotateTransform(wag * 4.5f);
    g.TranslateTransform(-240.0f, -250.0f);

    GraphicsPath tl;
    AddClosed(tl, {
        // 尾身：自裙后伸出，向右上翘（上缘）
        PointF(218, 247), PointF(234, 240), PointF(248, 231), PointF(260, 222), PointF(270, 212),
        // 尾鳍上叶（宽圆花瓣状，向上翘起）
        PointF(276, 202), PointF(280.5f, 194), PointF(286, 187), PointF(293, 182), PointF(300.5f, 178.8f), PointF(307.4f, 179.4f),
        PointF(307.8f, 184.5f), PointF(304.6f, 192), PointF(300.6f, 199.5f), PointF(296, 206.5f), PointF(291.5f, 212), PointF(287.5f, 215.5f),
        // 尾鳍缺口 → 下叶（短而圆的第二叶，指向右下）
        PointF(293, 218.2f), PointF(299.6f, 222.6f), PointF(295, 228.6f), PointF(287, 231.2f),
        // 尾身下缘：漂亮的深弧兜回裙后
        PointF(279, 238.5f), PointF(272, 246.5f), PointF(264, 253.5f), PointF(255, 259.5f), PointF(245, 262.4f),
        PointF(234, 261.8f), PointF(223, 257.2f), PointF(213, 249)
    }, 0.42f);
    FillVGrad(g, tl, 180.0f, 263.0f, kTailTop, kTailBot);

    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    // 尾身浅灰蓝腹面（沿下缘一条宽带，让尾巴有体积）
    GraphicsPath belly;
    AddClosed(belly, {
        PointF(220, 257), PointF(240, 263.2f), PointF(256, 258.5f), PointF(272, 247), PointF(284, 236.5f),
        PointF(294, 229.6f), PointF(291.5f, 235.5f), PointF(280, 244.5f), PointF(268, 253.5f), PointF(254, 261.5f),
        PointF(240, 265), PointF(224, 262)
    }, 0.42f);
    FillVGrad(g, belly, 226.0f, 262.0f, C(240, 106, 112, 146), C(235, 94, 100, 132));
    Stroke(g, Open({ PointF(226, 254.6f), PointF(244, 259), PointF(258, 256), PointF(272, 247), PointF(284, 237), PointF(292, 230.4f) }, 0.5f), C(150, 134, 142, 178), 1.8f);
    // 尾身上表面暗带与受光脊
    FillEllipseC(g, 246.0f, 260.0f, 34.0f, 8.0f, C(40, 34, 40, 60));
    Stroke(g, Open({ PointF(232, 245), PointF(250, 237), PointF(264, 226), PointF(274, 213), PointF(281, 202) }, 0.5f), C(118, 124, 164, 145), 2.6f);
    // 尾鳍两叶受光边
    Stroke(g, Open({ PointF(289, 190.4f), PointF(296, 184), PointF(303.5f, 180.6f) }, 0.5f), C(126, 136, 174, 150), 2.2f);
    Stroke(g, Open({ PointF(291, 220.6f), PointF(296.6f, 222.4f) }, 0.5f), C(126, 132, 168, 140), 1.8f);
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
        // 顶部（被头/发箍压住）+ 左侧外轮廓（上段贴头让出耳鳍；下段波浪卷，发尾收成尖梢）
        P(104, 84), P(97, 96), P(94, 109), P(92, 122), P(90, 135), P(86, 146), P(80, 155),
        P(73, 163), P(67, 171), P(64, 179), P(63, 187), P(66, 194), P(72, 200), P(78, 203),
        P(72, 207), P(67, 212), P(64, 219), P(65, 230), P(68, 236), P(73, 241), P(79, 244),
        P(83, 237), P(88, 240), P(94, 246), P(101, 251),
        P(104, 242), P(110, 244), P(118, 251), P(127, 255),
        P(146, 251), P(170, 249), P(194, 248), P(208, 249),
        P(222, 248), P(231, 252), P(236, 244),
        P(238, 230),
        P(246, 236), P(252, 227),
        P(252, 213),
        P(260, 218), P(267, 208),
        P(269, 196), P(273, 186), P(276.6f, 174), P(277, 160), P(274, 146), P(269, 132),
        P(263, 118), P(255, 104), P(246, 92), P(234, 84),
        P(217, 78), P(196, 76), P(176, 76), P(158, 77), P(142, 78), P(126, 80), P(114, 82)
    }, 0.40f);
    FillVGrad(g, hair, 70.0f, 256.0f, kHairTop, C(255, 96, 122, 166));

    GraphicsState cs = g.Save();
    g.SetClip(&hair);
    // 下段浅青蓝渐变（发尾泛青，只在下半段）
    OverlayBand(g, 148.0f, 254.0f, C(0, 98, 134, 184), C(168, 120, 158, 202));
    // 身体后面的内层暗部（让两侧头发有前后层次）
    {
        GraphicsPath dk;
        AddClosed(dk, {
            P(124, 96), P(120, 140), P(124, 190), P(132, 258), P(206, 258), P(214, 190),
            P(216, 140), P(212, 96)
        }, 0.5f);
        FillSolid(g, dk, C(78, 52, 60, 96));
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
    // ======== 左侧长卷发：三节螺旋卷（柔光带沿外缘 → 中段 → 内侧发梢，深靛弧线勾出卷心） ========
    clump({ P(88, 138), P(80, 150), P(72, 164), P(67, 178), P(65, 190), P(70, 198), P(79, 203) }, 0.5f, 10.5f, C(92, 122, 146, 190));
    clump({ P(85, 142), P(77, 154), P(70, 168), P(66, 181), P(66, 192) }, 0.5f, 4.2f, C(126, 150, 176, 214));
    clump({ P(85, 202), P(75, 208), P(68, 218), P(65, 229), P(68, 238), P(75, 243), P(82, 245) }, 0.5f, 10.0f, C(104, 124, 150, 192));
    clump({ P(81, 205), P(72, 212), P(66, 222), P(65, 233), P(70, 240) }, 0.5f, 4.0f, C(138, 160, 190, 218));
    clump({ P(102, 208), P(93, 220), P(89, 232), P(91, 241), P(98, 250), P(103, 250) }, 0.5f, 9.0f, C(108, 126, 152, 196));
    clump({ P(99, 213), P(91, 225), P(88, 236), P(91, 245), P(97, 251) }, 0.5f, 3.8f, C(142, 164, 194, 220));
    clump({ P(121, 222), P(114, 234), P(114, 244), P(122, 251), P(129, 255) }, 0.5f, 7.0f, C(116, 138, 168, 204));
    clump({ P(120, 229), P(116, 240), P(118, 248), P(125, 253) }, 0.5f, 3.2f, C(150, 176, 208, 224));
    // 卷与卷之间的深靛软分界
    clump({ P(95, 142), P(87, 156), P(82, 172), P(82, 188), P(88, 200), P(97, 204) }, 0.5f, 6.2f, C(80, 40, 50, 84));
    clump({ P(91, 204), P(83, 214), P(81, 227), P(85, 238), P(93, 246) }, 0.5f, 6.0f, C(78, 42, 52, 86));
    clump({ P(109, 204), P(101, 216), P(96, 229), P(98, 242) }, 0.5f, 5.0f, C(70, 40, 50, 78));
    // 卷心钩线
    Stroke(g, Open({ P(90, 140), P(80, 150), P(73, 164), P(68, 178), P(68, 190), P(74, 198),
                     P(82, 197), P(86, 189) }, 0.5f), C(178, 36, 46, 84), 2.1f);
    Stroke(g, Open({ P(86, 202), P(76, 205), P(68, 213), P(63, 224), P(64, 235), P(70, 241),
                     P(77, 244), P(82, 239) }, 0.5f), C(178, 36, 46, 84), 2.1f);
    Stroke(g, Open({ P(105, 207), P(94, 219), P(90, 232), P(92, 243), P(99, 250), P(104, 247),
                     P(103, 240) }, 0.5f), C(182, 38, 48, 88), 2.0f);
    Stroke(g, Open({ P(125, 222), P(117, 233), P(116, 243), P(123, 251), P(128, 253) }, 0.5f),
           C(180, 38, 48, 84), 1.8f);
    // 外缘受光细线
    Stroke(g, Open({ P(83, 148), P(74, 162), P(68, 176), P(65.6f, 189) }, 0.5f), C(190, 150, 174, 214), 1.6f);
    Stroke(g, Open({ P(72, 209), P(66, 219), P(64, 231), P(68, 240) }, 0.5f), C(180, 156, 186, 222), 1.6f);
    Stroke(g, Open({ P(97, 222), P(91, 234), P(92, 244), P(99, 251) }, 0.5f), C(186, 164, 196, 226), 1.5f);

    // ======== 右侧长卷发：上段大卷 + 一条顺下的外翻卷（收在腰侧） ========
    clump({ P(262, 122), P(270, 136), P(274, 150), P(276, 164), P(272, 178), P(264, 191), P(254, 199) }, 0.5f, 10.5f, C(92, 122, 146, 190));
    clump({ P(264, 128), P(271, 141), P(275, 154), P(276, 167), P(272, 179) }, 0.5f, 4.2f, C(126, 150, 176, 214));
    clump({ P(262, 190), P(269, 200), P(272, 212), P(267, 224), P(257, 232), P(247, 240), P(238, 246) }, 0.5f, 9.5f, C(102, 124, 150, 192));
    clump({ P(265, 197), P(271, 209), P(269, 220), P(262, 228), P(250, 237), P(240, 243) }, 0.5f, 3.8f, C(136, 158, 190, 218));
    // 卷间深靛软分界
    clump({ P(252, 127), P(262, 140), P(268, 156), P(268, 172), P(263, 186), P(253, 197) }, 0.5f, 6.2f, C(80, 40, 50, 84));
    clump({ P(252, 196), P(259, 207), P(260, 218), P(253, 229), P(242, 237) }, 0.5f, 5.2f, C(78, 42, 52, 82));
    // 卷心钩线
    Stroke(g, Open({ P(250, 124), P(262, 138), P(269, 154), P(270, 170), P(265, 184), P(256, 193),
                     P(249, 190), P(250, 183) }, 0.5f), C(178, 36, 46, 84), 2.1f);
    Stroke(g, Open({ P(255, 191), P(266, 198), P(271, 209), P(269, 221), P(261, 228), P(251, 231),
                     P(243, 225), P(242, 217) }, 0.5f), C(178, 36, 46, 84), 2.0f);
    // 外缘受光细线
    Stroke(g, Open({ P(271, 146), P(275.4f, 160), P(273.6f, 174), P(267, 187) }, 0.5f), C(190, 150, 174, 214), 1.6f);
    Stroke(g, Open({ P(268, 199), P(273, 211), P(270, 222), P(260, 231), P(248, 239) }, 0.5f), C(184, 158, 190, 222), 1.5f);

    // ---- 中段发片内的柔和起伏（避免两卷之间成为一块平整的蓝布）
    clump({ P(101, 128), P(95, 148), P(91, 168), P(95, 188), P(105, 203) }, 0.5f, 7.5f, C(58, 118, 140, 186));
    clump({ P(107, 126), P(101, 146), P(97, 166), P(101, 186), P(110, 200) }, 0.5f, 4.6f, C(46, 76, 40, 52));
    clump({ P(245, 124), P(251, 144), P(251, 164), P(245, 184), P(235, 198) }, 0.5f, 7.5f, C(58, 118, 140, 186));
    clump({ P(239, 120), P(244, 140), P(244, 160), P(238, 180), P(228, 194) }, 0.5f, 4.6f, C(46, 76, 40, 52));
    // ---- 细发丝（顺着卷势的长线，让大卷内有流动感）
    Stroke(g, Open({ P(89, 132), P(81, 146), P(73, 162), P(68, 178) }, 0.5f), C(86, 40, 50, 84), 1.15f);
    Stroke(g, Open({ P(98, 148), P(86, 164), P(80, 182), P(80, 200) }, 0.5f), C(76, 40, 50, 76), 1.1f);
    Stroke(g, Open({ P(110, 196), P(102, 210), P(99, 226), P(102, 240) }, 0.5f), C(72, 40, 50, 72), 1.1f);
    Stroke(g, Open({ P(87, 158), P(79, 174), P(75, 190) }, 0.5f), C(104, 150, 170, 202), 1.25f);
    Stroke(g, Open({ P(99, 224), P(97, 238), P(101, 249) }, 0.5f), C(120, 160, 186, 216), 1.3f);
    Stroke(g, Open({ P(256, 110), P(266, 126), P(272, 144), P(274, 160) }, 0.5f), C(84, 40, 50, 84), 1.15f);
    Stroke(g, Open({ P(258, 152), P(262, 170), P(258, 188), P(248, 200) }, 0.5f), C(76, 40, 50, 76), 1.1f);
    Stroke(g, Open({ P(245, 205), P(249, 219), P(244, 233) }, 0.5f), C(70, 40, 50, 66), 1.1f);
    Stroke(g, Open({ P(266, 150), P(270, 168), P(266, 186) }, 0.5f), C(104, 150, 170, 202), 1.25f);
    Stroke(g, Open({ P(248, 226), P(246, 238), P(238, 246) }, 0.5f), C(120, 160, 186, 216), 1.3f);

    g.Restore(cs);
    // 外轮廓（深靛蓝）
    Stroke(g, hair, C(196, 34, 44, 78), 1.7f);
}

// ---------------------------------------------------------------- 3. 腿：白袜 + 深蓝玛丽珍鞋（带小蝴蝶结）
inline void DrawLeg(Graphics& g, float cx, bool right) {
    // 白袜（裙摆下露出一小截，y 267..279）
    {
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(cx - 9.4f, 268.0f), PointF(cx - 9.8f, 272.0f), PointF(cx - 8.6f, 277.0f),
            PointF(cx, 278.4f), PointF(cx + 8.6f, 277.0f), PointF(cx + 9.8f, 272.0f), PointF(cx + 9.4f, 268.0f),
            PointF(cx, 266.8f)
        }, 0.42f);
        FillVGrad(g, sock, 266.0f, 279.0f, C(255, 240, 236, 238), C(255, 206, 202, 214));
        Stroke(g, sock, C(170, 156, 156, 178), 1.1f);
        // 袜口荷叶小边
        FillEllipseC(g, cx, 268.2f, 8.8f, 2.6f, C(255, 242, 238, 238));
        Stroke(g, Open({ PointF(cx - 8.6f, 268.6f), PointF(cx, 270.0f), PointF(cx + 8.6f, 268.6f) }, 0.5f), C(170, 158, 160, 182), 1.0f);
    }
    // 深蓝玛丽珍鞋（y 277..297）
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 10.6f, 286.0f), PointF(cx - 10.8f, 281.2f), PointF(cx - 7.4f, 278.2f),
            PointF(cx - 1.6f, 277.4f), PointF(cx + 5.2f, 277.8f), PointF(cx + 9.8f, 280.2f),
            PointF(cx + 11.2f, 285.0f), PointF(cx + 11.2f, 290.6f), PointF(cx + 8.4f, 295.0f),
            PointF(cx + 2.0f, 297.2f), PointF(cx - 4.6f, 297.0f), PointF(cx - 8.8f, 294.4f),
            PointF(cx - 10.8f, 290.6f)
        }, 0.44f);
        FillVGrad(g, shoe, 277.0f, 297.4f, kShoe, kShoeDark);
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        // 鞋口白袜亮面
        FillEllipseC(g, cx, 279.6f, 8.2f, 2.6f, C(235, 218, 216, 228));
        // 鞋头高光
        FillEllipseC(g, cx - 2.6f, 292.4f, 4.6f, 1.9f, C(120, 84, 92, 126));
        FillEllipseC(g, cx - 3.6f, 291.6f, 2.2f, 1.0f, C(120, 128, 158, 168));
        // 鞋底边线
        Stroke(g, Open({ PointF(cx - 10, 293.4f), PointF(cx, 296.4f), PointF(cx + 10, 293.2f) }, 0.5f), C(120, 16, 18, 32), 1.4f);
        g.Restore(cs);
        Stroke(g, shoe, kShoeLine, 1.4f);
        // 鞋带（横跨鞋背）
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 10.2f, 282.4f), PointF(cx, 284.6f), PointF(cx + 10.0f, 282.4f),
            PointF(cx + 9.8f, 285.2f), PointF(cx, 287.4f), PointF(cx - 10.0f, 285.2f)
        }, 0.4f);
        FillVGrad(g, strap, 282.0f, 287.6f, C(255, 76, 82, 114), kShoeDark);
        Stroke(g, strap, kShoeLine, 1.0f);
        // 鞋带小蝴蝶结（鞋面中央偏外侧）
        const float bx = cx + (right ? 2.2f : -2.2f), by = 284.6f;
        GraphicsPath b1, b2;
        AddClosed(b1, { PointF(bx - 0.6f, by - 0.2f), PointF(bx - 5.0f, by - 2.8f), PointF(bx - 6.2f, by + 0.8f), PointF(bx - 4.6f, by + 2.8f), PointF(bx - 0.4f, by + 1.0f) }, 0.45f);
        AddClosed(b2, { PointF(bx + 0.6f, by - 0.2f), PointF(bx + 5.0f, by - 2.8f), PointF(bx + 6.2f, by + 0.8f), PointF(bx + 4.6f, by + 2.8f), PointF(bx + 0.4f, by + 1.0f) }, 0.45f);
        FillSolid(g, b1, C(255, 90, 98, 132)); Stroke(g, b1, kShoeLine, 0.8f);
        FillSolid(g, b2, C(255, 90, 98, 132)); Stroke(g, b2, kShoeLine, 0.8f);
        FillEllipseC(g, bx, by + 0.4f, 1.5f, 1.5f, C(255, 110, 118, 152));
        // 扣带金点
        DrawCircle(g, cx + (right ? -7.2f : 7.4f), 284.8f, 1.5f, kGold, kGoldDark, 0.7f);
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
            Pen o(kLaceLine, 11.2f);
            o.SetStartCap(LineCapRound); o.SetEndCap(LineCapRound); o.SetLineJoin(LineJoinRound);
            g.DrawPath(&o, &band);
            Pen fill(kLaceFill, 9.6f);
            fill.SetStartCap(LineCapRound); fill.SetEndCap(LineCapRound); fill.SetLineJoin(LineJoinRound);
            g.DrawPath(&fill, &band);
        }
        // 荷叶瓣（中间大、两端小；贴着下缘排开）
        const int N = 18;
        auto cxAt = [&](int i) { return x0 + ((float)i + 0.5f) * (x1 - x0) / (float)N; };
        auto rrAt = [&](float x) {
            const float u = (x - 170.5f) / 66.0f;
            return 5.9f - 1.5f * u * u;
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
        PointF(144, 212), PointF(132, 218), PointF(120, 226), PointF(110, 235), PointF(104.6f, 243),
        PointF(106, 246.5f), PointF(112, 247.2f), PointF(125, 255.7f), PointF(145, 260.0f), PointF(162, 261.5f),
        PointF(176, 261.8f), PointF(192, 261.0f), PointF(210, 258.4f), PointF(226, 251.2f), PointF(236, 242),
        PointF(236.6f, 232), PointF(229, 223), PointF(214, 216), PointF(200, 212)
    }, 0.42f);
    FillVGrad(g, skirt, 212.0f, 262.0f, C(255, 84, 80, 106), C(255, 54, 52, 76));
    GraphicsState cs = g.Save();
    g.SetClip(&skirt);
    // 裙面明暗：左侧略亮、右侧略暗，纵向褶线
    Stroke(g, Open({ PointF(128, 224), PointF(116, 240), PointF(112, 258) }, 0.5f), C(74, 100, 108, 148), 2.6f);
    Stroke(g, Open({ PointF(214, 224), PointF(228, 240), PointF(234, 254) }, 0.5f), C(70, 92, 102, 140), 2.6f);
    Stroke(g, Open({ PointF(156, 226), PointF(148, 246), PointF(144, 262) }, 0.5f), C(60, 24, 26, 54), 2.2f);
    Stroke(g, Open({ PointF(184, 226), PointF(192, 246), PointF(198, 262) }, 0.5f), C(60, 24, 26, 54), 2.2f);
    // 裙底暗带（荷叶边上方）
    OverlayBand(g, 250.0f, 262.0f, C(0, 18, 18, 34), C(120, 16, 16, 32));
    g.Restore(cs);
    Stroke(g, skirt, kDressLine, 1.45f);

    // ---- 细金线花边与金色纹样（沿裙摆下方一条弧线）
    Stroke(g, Open({ PointF(110, 240.2f), PointF(126, 248.6f), PointF(146, 253.0f), PointF(170.5f, 254.4f), PointF(195, 253.2f), PointF(216, 248.8f), PointF(232, 241.2f) }, 0.5f), Hs(kGold, 190), 1.15f);
    Stroke(g, Open({ PointF(114, 235.6f), PointF(130, 243.4f), PointF(148, 247.2f), PointF(170.5f, 248.4f), PointF(193, 247.4f), PointF(212, 243.4f), PointF(228, 236.2f) }, 0.5f), Hs(kGold, 120), 0.9f);
    Star4(g, 138, 244.4f, 1.6f, Hs(kGoldLight, 220), 12.0f);
    Star4(g, 203, 244.0f, 1.7f, Hs(kGoldLight, 220), -10.0f);
    Star4(g, 155, 249.6f, 1.35f, Hs(kGoldLight, 200), 15.0f);
    Star4(g, 188, 249.4f, 1.35f, Hs(kGoldLight, 200), 0.0f);
    FillEllipseC(g, 146, 247.4f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 166, 250.6f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 178, 250.5f, 0.9f, 0.9f, Hs(kGold, 195));
    FillEllipseC(g, 196, 247.2f, 0.85f, 0.85f, Hs(kGold, 180));
    FillEllipseC(g, 124, 241.6f, 0.85f, 0.85f, Hs(kGold, 170));
    FillEllipseC(g, 219, 241.4f, 0.85f, 0.85f, Hs(kGold, 170));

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
    goldBow(120.4f, 235.6f, 10.0f, 0.62f);
    goldBow(216.6f, 237.4f, -11.0f, 0.62f);
}

// ---------------------------------------------------------------- 5. 围裙（大圆角白围裙 + 一圈荷叶边 + 小鲸鱼刺绣）
inline void DrawApron(Graphics& g) {
    // 荷叶边（沿围裙边缘一圈小圆齿）
    {
        const PointF edge[18] = {
            PointF(146.6f, 212.0f), PointF(140.2f, 215.4f), PointF(136.6f, 221.6f), PointF(135.8f, 229.2f),
            PointF(138.6f, 236.4f), PointF(143.8f, 242.0f), PointF(151.0f, 246.2f), PointF(159.6f, 248.8f),
            PointF(169.4f, 249.8f), PointF(179.4f, 249.4f), PointF(188.4f, 247.6f), PointF(196.2f, 244.8f),
            PointF(202.2f, 240.8f), PointF(205.8f, 235.2f), PointF(207.0f, 228.4f), PointF(205.4f, 221.0f),
            PointF(201.6f, 215.4f), PointF(196.6f, 212.0f)
        };
        for (int i = 0; i < 17; ++i) {
            const float dx = edge[i + 1].X - edge[i].X, dy = edge[i + 1].Y - edge[i].Y;
            const float seg = std::sqrt(dx * dx + dy * dy);
            const int n = (int)(seg / 3.3f) + 1;
            for (int k = 0; k < n; ++k) {
                const float u = ((float)k + 0.15f) / (float)n;
                DrawCircle(g, edge[i].X + dx * u, edge[i].Y + dy * u, 3.0f, kLaceFill, kLaceLine, 0.9f);
            }
        }
    }
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(147.6f, 212.0f), PointF(196.4f, 212.0f), PointF(201.0f, 216.2f), PointF(205.0f, 222.6f), PointF(205.8f, 229.2f),
        PointF(204.2f, 235.6f), PointF(199.8f, 241.0f), PointF(193.4f, 245.6f), PointF(185.0f, 248.8f), PointF(177.0f, 250.4f),
        PointF(169.6f, 250.8f), PointF(160.6f, 250.0f), PointF(152.0f, 247.8f), PointF(145.4f, 243.8f), PointF(140.8f, 237.8f),
        PointF(138.2f, 230.8f), PointF(138.6f, 223.6f), PointF(141.6f, 217.0f)
    }, 0.42f);
    FillVGrad(g, ap, 211.0f, 252.0f, kApronTop, kApronBot);
    Stroke(g, ap, kApronLine, 1.15f);
    Stroke(g, Open({ PointF(147.6f, 213.4f), PointF(169.6f, 215.0f), PointF(195.4f, 213.4f) }, 0.5f), C(140, 184, 178, 192), 1.1f);
    // 褶皱软阴影
    Stroke(g, Open({ PointF(148.2f, 218), PointF(144.8f, 231), PointF(147.4f, 245) }, 0.5f), C(62, 194, 188, 202), 1.9f);
    Stroke(g, Open({ PointF(194.4f, 217), PointF(198.0f, 230), PointF(195.2f, 244) }, 0.5f), C(62, 194, 188, 202), 1.9f);
    Stroke(g, Open({ PointF(169.8f, 216), PointF(169.8f, 224) }, 0.5f), C(52, 194, 188, 202), 1.3f);
    Stroke(g, Open({ PointF(158, 219), PointF(156, 228) }, 0.5f), C(40, 196, 190, 204), 1.3f);
    Stroke(g, Open({ PointF(182, 219), PointF(184, 228) }, 0.5f), C(40, 196, 190, 204), 1.3f);

    // ---- 小鲸鱼刺绣（偏右下，约 17x17，头朝左、尾朝右上翘）
    {
        GraphicsState ws = g.Save();
        g.TranslateTransform(185.6f, 231.6f);
        g.ScaleTransform(0.84f, 0.84f);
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
        FillVGrad(g, body, -7.0f, 7.2f, C(255, 100, 106, 138), kWhaleInkD);
        Stroke(g, body, C(220, 58, 66, 98), 0.95f);
        g.SetClip(&body);
        FillEllipseC(g, -2.2f, 5.3f, 7.2f, 2.9f, C(236, 238, 243, 249));
        FillEllipseC(g, -1.6f, 1.0f, 6.8f, 1.5f, C(50, 76, 90, 120));
        g.Restore(ws);
        FillEllipseC(g, 181.0f, 231.2f, 0.85f, 0.9f, C(255, 30, 38, 68));
        FillEllipseC(g, 179.7f, 232.8f, 1.15f, 0.7f, C(120, 240, 178, 172));
    }
}

// ---------------------------------------------------------------- 6. 上身：白衬衫 + 深蓝肩带 + 束腰带（2×2 白扣）
inline void DrawBodice(Graphics& g) {
    // 白衬衫主体（领口→束腰之间）
    GraphicsPath bl;
    AddClosed(bl, {
        PointF(151, 160), PointF(170, 158), PointF(189, 160), PointF(188, 180), PointF(187, 200),
        PointF(152, 200), PointF(152, 180)
    }, 0.25f);
    FillVGrad(g, bl, 158.0f, 200.0f, C(255, 243, 238, 233), C(255, 224, 219, 222));
    // 中缝 + 3 颗小纽扣
    Stroke(g, Open({ PointF(169.4f, 168), PointF(169.4f, 184), PointF(169.4f, 199) }, 0.4f), C(140, 190, 184, 198), 1.0f);
    for (int i = 0; i < 3; ++i)
        FillEllipseC(g, 169.4f, 174.0f + (float)i * 6.4f, 1.45f, 1.45f, C(255, 62, 66, 96));
    // 深蓝肩带（自肩头斜向束腰）
    {
        GraphicsPath s1, s2;
        s1.AddPolygon((const PointF[]){ PointF(150.6f, 159.6f), PointF(158.6f, 159.6f), PointF(156.6f, 200), PointF(147.6f, 200) }, 4);
        s2.AddPolygon((const PointF[]){ PointF(181.4f, 159.6f), PointF(189.4f, 159.6f), PointF(193.0f, 200), PointF(184.2f, 200) }, 4);
        FillVGrad(g, s1, 158.0f, 200.0f, kDressTop, kDressMid); Stroke(g, s1, kDressLine, 1.15f);
        FillVGrad(g, s2, 158.0f, 200.0f, kDressTop, kDressMid); Stroke(g, s2, kDressLine, 1.15f);
        Stroke(g, Open({ PointF(153.0f, 162), PointF(150.6f, 196) }, 0.3f), C(90, 98, 132, 150), 1.2f);
        Stroke(g, Open({ PointF(186.6f, 162), PointF(189.8f, 196) }, 0.3f), C(90, 98, 132, 150), 1.2f);
    }
    // 深蓝束腰带（x 145..203, y 199.5..211.5），2×2 浅扣
    GraphicsPath bd;
    AddClosed(bd, {
        PointF(145.4f, 199.6f), PointF(202.2f, 199.6f), PointF(203.2f, 205.6f), PointF(202.4f, 211.4f),
        PointF(145.2f, 211.4f), PointF(144.6f, 205.6f)
    }, 0.2f);
    FillVGrad(g, bd, 199.0f, 212.0f, kDressTop, kDressMid);
    Stroke(g, bd, kDressLine, 1.35f);
    Stroke(g, Open({ PointF(147, 201.6f), PointF(173.5f, 201.2f), PointF(201, 201.6f) }, 0.5f), Hs(kGold, 125), 0.9f);
    Stroke(g, Open({ PointF(146.4f, 209.8f), PointF(173.5f, 210.2f), PointF(201.6f, 209.8f) }, 0.5f), C(120, 18, 20, 40), 1.1f);
    {
        const float bx[2] = { 166.9f, 173.9f };
        for (int i = 0; i < 2; ++i) {
            FillEllipseC(g, bx[i] - 0.4f, 203.6f, 1.3f, 1.3f, C(255, 214, 210, 222));
            FillEllipseC(g, bx[i] + 0.4f, 206.4f, 1.3f, 1.3f, C(255, 214, 210, 222));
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

    // ---- 左泡袖（深蓝圆鼓，主要露在手的外侧与上方）
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(133.2f, 172.6f), PointF(143.2f, 175.4f), PointF(149.4f, 182.4f), PointF(151.4f, 191.6f),
            PointF(149.2f, 200.6f), PointF(143.2f, 207.4f), PointF(134.4f, 211.4f), PointF(125.6f, 209.4f),
            PointF(119.4f, 202.2f), PointF(117.4f, 192.4f), PointF(120.6f, 182.4f), PointF(126.0f, 175.6f)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 212.0f, C(255, 62, 60, 92), kDressDark);
        Stroke(g, Open({ PointF(126.6f, 179.6f), PointF(121.4f, 188), PointF(120.4f, 198.4f) }, 0.5f), C(92, 100, 136, 160), 2.4f);
        Stroke(g, Open({ PointF(143.4f, 184.4f), PointF(137.6f, 191.4f), PointF(135.4f, 200.6f) }, 0.5f), C(58, 24, 26, 50), 2.0f);
        Stroke(g, Open({ PointF(141, 206.4f), PointF(128, 207.8f), PointF(122, 203.4f) }, 0.5f), C(70, 20, 22, 44), 1.8f);
        Stroke(g, sl, kDressLine, 1.45f);
    }
    // ---- 右泡袖
    {
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(205.4f, 172.8f), PointF(214.4f, 175.6f), PointF(219.0f, 182.4f), PointF(220.6f, 191.4f),
            PointF(218.6f, 200.4f), PointF(213.2f, 207.4f), PointF(205.2f, 211.4f), PointF(197.2f, 209.4f),
            PointF(192.0f, 202.2f), PointF(190.2f, 192.2f), PointF(193.4f, 182.4f), PointF(198.6f, 175.6f)
        }, 0.5f);
        FillVGrad(g, sl, 172.0f, 212.0f, C(255, 62, 60, 92), kDressDark);
        Stroke(g, Open({ PointF(212.4f, 179.8f), PointF(217.4f, 188), PointF(218.2f, 198.4f) }, 0.5f), C(92, 100, 136, 160), 2.4f);
        Stroke(g, Open({ PointF(196.0f, 184.4f), PointF(201.6f, 191.4f), PointF(203.8f, 200.6f) }, 0.5f), C(58, 24, 26, 50), 2.0f);
        Stroke(g, Open({ PointF(198.6f, 206.4f), PointF(211, 207.8f), PointF(216.6f, 203.4f) }, 0.5f), C(70, 20, 22, 44), 1.8f);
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
    cuff(139.3f, 191.6f, -8.0f, 0.93f);
    cuff(199.4f, 191.4f, 8.0f, 0.93f);

    // ---- 左手（握拳小圆手，举在胸前）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(139.3f, 191.6f);
        g.RotateTransform(-6.0f);
        g.ScaleTransform(1.06f, 1.06f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.2f, -1.8f), PointF(-7.0f, -7.0f), PointF(-1.6f, -9.5f), PointF(4.4f, -8.8f),
            PointF(8.8f, -4.1f), PointF(9.6f, 2.2f), PointF(6.8f, 7.4f), PointF(1.2f, 9.6f), PointF(-4.6f, 8.4f),
            PointF(-8.8f, 4.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 253, 238, 230), C(255, 243, 214, 202));
        Stroke(g, hd, C(255, 196, 154, 142), 1.25f);
        Stroke(g, Open({ PointF(-3.0f, -5.2f), PointF(-3.8f, -0.4f), PointF(-2.6f, 4.2f) }, 0.5f), C(175, 204, 152, 140), 1.0f);
        Stroke(g, Open({ PointF(1.4f, -4.6f), PointF(0.6f, 0.4f), PointF(1.6f, 4.8f) }, 0.5f), C(175, 204, 152, 140), 1.0f);
        FillEllipseC(g, -3.4f, -5.2f, 3.0f, 1.8f, C(120, 254, 246, 236));
        g.Restore(hs);
    }
    // ---- 右手（握拳小圆手）
    {
        GraphicsState hs = g.Save();
        g.TranslateTransform(199.4f, 191.4f);
        g.RotateTransform(6.0f);
        g.ScaleTransform(1.06f, 1.06f);
        GraphicsPath hd;
        AddClosed(hd, {
            PointF(-9.0f, -4.1f), PointF(-4.4f, -8.8f), PointF(1.6f, -9.5f), PointF(7.0f, -7.0f),
            PointF(9.4f, -1.8f), PointF(8.8f, 4.2f), PointF(4.6f, 8.4f), PointF(-1.2f, 9.6f), PointF(-6.8f, 7.4f),
            PointF(-9.6f, 2.2f)
        }, 0.5f);
        FillVGrad(g, hd, -10.0f, 10.0f, C(255, 253, 238, 230), C(255, 243, 214, 202));
        Stroke(g, hd, C(255, 196, 154, 142), 1.25f);
        Stroke(g, Open({ PointF(3.0f, -5.2f), PointF(3.8f, -0.4f), PointF(2.6f, 4.2f) }, 0.5f), C(175, 204, 152, 140), 1.0f);
        Stroke(g, Open({ PointF(-1.4f, -4.6f), PointF(-0.6f, 0.4f), PointF(-1.6f, 4.8f) }, 0.5f), C(175, 204, 152, 140), 1.0f);
        FillEllipseC(g, 3.2f, -5.2f, 3.0f, 1.8f, C(120, 254, 246, 236));
        g.Restore(hs);
    }
    g.Restore(st);
}

// ---------------------------------------------------------------- 8. 领口：白色荷叶翻领 + 深蓝蝴蝶结 + 青色菱形宝石
inline void DrawCollar(Graphics& g) {
    // 白色荷叶立领（左右两串圆瓣）
    auto ruffle = [&](float sx) {
        // sx: -1 左 / +1 右，中心线 x = 169 + sx*20.5 附近
        const float c = 169.0f + sx * 20.8f;
        DrawCircle(g, c + sx * 0.6f, 164.0f, 5.2f, kLaceFill, kLaceLine, 0.95f);
        DrawCircle(g, c + sx * 2.6f, 169.2f, 5.4f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c + sx * 3.4f, 174.8f, 5.2f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c + sx * 2.4f, 180.2f, 5.0f, kLaceFill, kLaceLine, 1.0f);
        DrawCircle(g, c - sx * 0.4f, 184.8f, 4.6f, kLaceFill, kLaceLine, 1.0f);
        // 抹平内部接缝，读作一整块荷叶布
        FillEllipseC(g, c + sx * 1.2f, 174.4f, 4.2f, 10.4f, kLaceFill);
        Stroke(g, Open({ PointF(c + sx * 2.0f, 164.4f), PointF(c + sx * 5.4f, 170.4f), PointF(c + sx * 5.8f, 176.4f), PointF(c + sx * 3.4f, 181.8f) }, 0.5f), C(116, 188, 182, 198), 1.1f);
        Stroke(g, Open({ PointF(c + sx * 0.8f, 172.0f), PointF(c + sx * 1.6f, 177.6f), PointF(c + sx * 0.8f, 183.0f) }, 0.5f), C(120, 196, 190, 204), 0.9f);
    };
    ruffle(-1.0f);
    ruffle(1.0f);

    // 深蓝蝴蝶结（中心 168.8, 169.2，放大到参考比例）
    {
        GraphicsState bs = g.Save();
        g.TranslateTransform(168.8f, 169.0f);
        g.ScaleTransform(1.14f, 1.14f);
        g.TranslateTransform(-168.8f, -169.0f);
        GraphicsPath tl, tr, t1, t2;
        AddClosed(tl, { PointF(167.4f, 166.0f), PointF(161, 162.0f), PointF(156.8f, 163.4f), PointF(155.6f, 168.8f), PointF(157.6f, 174.4f), PointF(162.8f, 175.2f), PointF(167.6f, 171.6f) }, 0.5f);
        AddClosed(tr, { PointF(170.0f, 166.0f), PointF(176.4f, 162.0f), PointF(180.6f, 163.4f), PointF(181.8f, 168.8f), PointF(179.8f, 174.4f), PointF(174.6f, 175.2f), PointF(169.8f, 171.6f) }, 0.5f);
        t1.AddPolygon((const PointF[]){ PointF(165.4f, 171.8f), PointF(161.2f, 181.0f), PointF(165.0f, 179.2f), PointF(166.6f, 182.0f), PointF(168.0f, 173.0f) }, 5);
        t2.AddPolygon((const PointF[]){ PointF(172.0f, 171.8f), PointF(176.2f, 181.0f), PointF(172.4f, 179.2f), PointF(170.8f, 182.0f), PointF(169.4f, 173.0f) }, 5);
        FillVGrad(g, t1, 172.0f, 182.0f, kDressTop, kDressDark); Stroke(g, t1, kDressLine, 1.1f);
        FillVGrad(g, t2, 172.0f, 182.0f, kDressTop, kDressDark); Stroke(g, t2, kDressLine, 1.1f);
        FillVGrad(g, tl, 162.0f, 176.0f, C(255, 74, 72, 104), kDressDark); Stroke(g, tl, kDressLine, 1.3f);
        FillVGrad(g, tr, 162.0f, 176.0f, C(255, 74, 72, 104), kDressDark); Stroke(g, tr, kDressLine, 1.3f);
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
    const float rx = 13.0f, ry = 14.2f;
    // 生气鼓脸：＞ ＜ 眼（眯成两条折线）
    if (p.angry > 0.5f && p.sleep <= 0.5f) {
        FillEllipseC(g, cx, cy + 0.4f, rx + 0.6f, ry + 0.2f, C(255, 252, 236, 224));
        Stroke(g, Open({ PointF(cx + dir * 10.4f, cy - 6.8f), PointF(cx - dir * 7.2f, cy + 0.4f), PointF(cx + dir * 10.4f, cy + 7.4f) }, 0.35f), kLash, 3.2f);
        Stroke(g, Open({ PointF(cx + dir * 10.8f, cy - 6.6f), PointF(cx + dir * 13.2f, cy - 8.6f) }, 0.5f), kLash, 1.8f);
        Stroke(g, Open({ PointF(cx + dir * 10.8f, cy + 7.2f), PointF(cx + dir * 12.8f, cy + 9.4f) }, 0.5f), kLash, 1.8f);
        return;
    }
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
        FillVGrad(g, white, cy - ry, cy + ry, C(255, 250, 246, 246), C(255, 230, 226, 236));
        GraphicsState cs = g.Save();
        g.SetClip(&white);
        // 上眼睑投在眼白上的暗影
        FillEllipseC(g, cx, cy - ry + 1.0f, rx + 2.0f, 5.0f, C(92, 88, 100, 124));
        g.Restore(cs);
        Stroke(g, white, C(170, 130, 126, 152), 1.0f);
    }
    // ---------------- 虹膜
    {
        GraphicsPath clip;
        clip.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
        GraphicsState cs = g.Save();
        g.SetClip(&clip);
        const float gx = cx + Sat(p.lookX, -1.0f, 1.0f) * 2.4f + dir * 0.4f;
        const float gy = cy + 0.3f + Sat(p.lookY, -1.0f, 1.0f) * 1.8f;
        const float irx = 10.3f, iry = 12.2f;
        GraphicsPath iris;
        iris.AddEllipse(gx - irx, gy - iry, irx * 2.0f, iry * 2.0f);
        FillVGrad(g, iris, gy - iry, gy + iry, C(255, 54, 56, 86), C(255, 152, 188, 220));
        // 中下部亮天蓝带
        FillEllipseC(g, gx, gy + iry * 0.50f, irx * 0.86f, iry * 0.42f, C(176, 156, 190, 228));
        FillEllipseC(g, gx, gy + iry * 0.70f, irx * 0.66f, iry * 0.25f, C(220, 186, 222, 244));
        // 上半部压暗
        {
            GraphicsState s2 = g.Save();
            GraphicsPath top;
            top.AddEllipse(gx - irx, gy - iry - 1.0f, irx * 2.0f, iry * 1.12f);
            g.SetClip(&top);
            FillEllipseC(g, gx, gy + 0.6f, irx, iry + 0.4f, C(150, 40, 42, 68));
            g.Restore(s2);
        }
        // 瞳孔
        FillEllipseC(g, gx, gy - 0.2f, 4.1f, 5.9f, C(255, 34, 38, 68));
        // 虹膜内环
        GraphicsPath ring;
        ring.AddEllipse(gx - 8.6f, gy - 10.4f, 17.2f, 20.8f);
        Stroke(g, ring, C(84, 80, 122, 110), 1.0f);
        Stroke(g, iris, kIrisRim, 1.7f);
        // 高光（左上大圆 + 右上小点 + 下方反光）
        FillEllipseC(g, gx - 6.4f, gy - 6.4f, 3.4f, 3.2f, C(252, 255, 255, 255));
        FillEllipseC(g, gx + 5.0f, gy - 7.2f, 1.55f, 1.55f, C(238, 248, 255, 236));
        FillEllipseC(g, gx + 0.6f, gy + 7.7f, 3.9f, 1.9f, C(234, 232, 246, 252));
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
            PointF(cx + dir * (rx - 3.0f), cy - ry * 0.28f),
            PointF(cx + dir * 2.0f, cy - ry + 3.0f),
            PointF(cx - dir * 5.6f, cy - ry + 3.3f),
            PointF(cx - dir * (rx - 2.8f), cy - ry * 0.28f),
            PointF(cx - dir * (rx - 2.2f), cy + 1.0f)
        }, 0.44f);
        FillSolid(g, lash, kLash);
        Stroke(g, Open({
            PointF(cx - dir * (rx - 1.4f), cy - ry * 0.48f),
            PointF(cx - dir * 5.8f, cy - ry - 2.2f),
            PointF(cx + dir * 2.8f, cy - ry - 2.8f),
            PointF(cx + dir * (rx - 2.6f), cy - ry * 0.60f),
            PointF(cx + dir * (rx + 4.2f), cy - ry * 0.16f)
        }, 0.5f), kLash, 2.4f);
        // 下睫毛细线 + 双眼皮
        Stroke(g, Open({ PointF(cx - dir * 8.2f, cy + ry * 0.86f), PointF(cx, cy + ry - 0.1f), PointF(cx + dir * 8.4f, cy + ry * 0.82f) }, 0.5f), C(150, 92, 96, 160), 1.0f);
        Stroke(g, Open({ PointF(cx - dir * 9.6f, cy - ry - 4.2f), PointF(cx, cy - ry - 5.4f), PointF(cx + dir * 9.8f, cy - ry - 3.6f) }, 0.5f), C(180, 176, 144, 132), 1.1f);
    }
}

// ---------------------------------------------------------------- 10. 头部（发箍、脸、五官、鬓发、刘海、蝴蝶结、呆毛）
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    // ---- 0. 呆毛（细长弯叶：自头顶向左上弯出、尖端下勾；根部藏在发箍/荷叶边后）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(150.0f, 33.0f);
        g.RotateTransform(hairSway * 4.5f);
        g.TranslateTransform(-150.0f, -33.0f);
        GraphicsPath ah;
        AddClosed(ah, {
            PointF(156.4f, 34.6f), PointF(151.6f, 25.6f), PointF(145, 18.2f), PointF(136.6f, 12.4f),
            PointF(127.4f, 9.2f), PointF(118.4f, 10.2f), PointF(112.2f, 15.4f), PointF(108.4f, 24.4f),
            PointF(107.4f, 30.6f), PointF(111.0f, 29.4f), PointF(114.6f, 22.0f), PointF(121, 17.0f),
            PointF(130.4f, 15.0f), PointF(139, 18.4f), PointF(146.6f, 25.8f), PointF(152.2f, 35.6f)
        }, 0.52f);
        FillVGrad(g, ah, 8.0f, 37.0f, C(255, 92, 109, 158), C(255, 74, 88, 134));
        Stroke(g, Open({ PointF(151, 27), PointF(142, 16.6f), PointF(128, 12.0f), PointF(116, 16.6f) }, 0.5f), C(176, 140, 160, 204), 1.4f);
        Stroke(g, ah, C(196, 38, 48, 86), 1.25f);
        g.Restore(st);
    }

    // ---- 0. 发箍外圈荷叶花瓣（在头发后面托出一圈白色褶边）
    {
        const int N = 14;
        for (int i = 0; i <= N; ++i) {
            const float u = (float)i / (float)N;
            const float deg = 183.0f + u * 174.0f;
            const float rad = deg * kPi / 180.0f;
            const float r = 6.5f - 2.0f * std::fabs(u - 0.5f) * 2.0f;
            const float x = 166.5f + 67.0f * std::cos(rad), y = 81.5f + 53.4f * std::sin(rad);
            DrawCircle(g, x, y, r, C(255, 242, 237, 233), C(190, 174, 170, 186), 1.0f);
        }
        for (int i = 0; i <= N; ++i) {
            const float u = (float)i / (float)N;
            const float deg = 184.0f + u * 172.0f;
            const float rad = deg * kPi / 180.0f;
            const float r = 6.3f - 2.0f * std::fabs(u - 0.5f) * 2.0f;
            const float x = 166.5f + 67.0f * std::cos(rad), y = 81.5f + 53.4f * std::sin(rad);
            DrawCircle(g, x, y, r, kLaceFill, kLaceLine, 1.0f);
            // 花瓣内侧折痕
            const float nx = x - 6.2f * std::cos(rad), ny = y - 6.2f * std::sin(rad);
            Stroke(g, Open({ PointF(x - 0.36f * r * std::cos(rad) - 0.36f * r * std::sin(rad), y - 0.36f * r * std::sin(rad) + 0.36f * r * std::cos(rad)),
                             PointF((x + nx) * 0.5f, (y + ny) * 0.5f),
                             PointF(x + 0.36f * r * std::cos(rad) + 0.36f * r * std::sin(rad), y + 0.36f * r * std::sin(rad) - 0.36f * r * std::cos(rad)) }, 0.5f), C(96, 196, 190, 204), 1.0f);
        }
        // 花瓣内侧阴影（压在发箍带上的一圈淡灰）
        for (int i = 0; i <= N; ++i) {
            const float u = (float)i / (float)N;
            const float deg = 182.0f + u * 176.0f;
            const float rad = deg * kPi / 180.0f;
            const float x = 166.5f + 60.8f * std::cos(rad), y = 81.5f + 48.4f * std::sin(rad);
            FillEllipseC(g, x, y, 5.6f, 4.4f, C(30, 164, 160, 178));
        }
    }

    // ---- 1. 脸（宽圆小脸：左缘 122，右缘 216，下巴 y 164.6）
    GraphicsPath face;
    AddClosed(face, {
        PointF(128, 106), PointF(123, 118), PointF(121.6f, 130), PointF(123, 140), PointF(127.2f, 149.4f),
        PointF(135, 157), PointF(146, 162), PointF(158, 164.4f), PointF(169, 164.8f), PointF(181, 164.4f),
        PointF(193, 161.8f), PointF(204, 156.6f), PointF(212.4f, 149), PointF(216, 139), PointF(216.2f, 128),
        PointF(213, 114), PointF(206, 102), PointF(196, 94), PointF(170, 90), PointF(144, 94)
    }, 0.45f);
    FillVGrad(g, face, 92.0f, 165.0f, kSkinTop, kSkinBot);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        FillEllipseC(g, 124.0f, 138.0f, 8.0f, 22.0f, C(44, 238, 196, 182));
        FillEllipseC(g, 215.0f, 138.0f, 8.0f, 22.0f, C(44, 238, 196, 182));
        // 刘海投在额头的阴影（沿两处额头缺口与发尖下方，柔和贴边）
        FillEllipseC(g, 146.6f, 108.6f, 10.8f, 15.0f, C(30, 216, 182, 178));
        FillEllipseC(g, 191.0f, 106.0f, 14.5f, 15.5f, C(32, 216, 182, 178));
        FillEllipseC(g, 164.4f, 121.0f, 11.0f, 8.4f, C(26, 212, 178, 174));
        FillEllipseC(g, 170.0f, 165.0f, 40.0f, 6.0f, C(36, 234, 190, 176));
        g.Restore(cs);
    }
    Stroke(g, face, kSkinLine, 1.25f);

    // ---- 2. 腮红（柔和大椭圆，位于眼下方脸颊）
    FillEllipseC(g, 136.0f, 146.2f, 12.4f, 6.8f, kBlush);
    FillEllipseC(g, 136.0f, 146.2f, 8.0f, 4.4f, C(88, 248, 176, 168));
    FillEllipseC(g, 201.6f, 144.4f, 12.4f, 6.4f, kBlush);
    FillEllipseC(g, 201.6f, 144.4f, 8.0f, 4.2f, C(88, 248, 176, 168));
    FillEllipseC(g, 130.0f, 143.2f, 2.6f, 1.4f, C(76, 255, 242, 236));
    FillEllipseC(g, 207.4f, 141.4f, 2.6f, 1.4f, C(76, 255, 242, 236));

    // ---- 3. 眼睛
    DrawEye(g, 143.5f, 129.5f, -1.0f, p);
    DrawEye(g, 192.5f, 127.5f, 1.0f, p);

    // ---- 4. 嘴（张开的圆润 D 形，能看到小舌头；位于鼻下 y≈149）
    {
        const float open = Sat(p.mouth, 0.0f, 1.0f);
        if (p.sleep > 0.5f) {
            DrawEllipse(g, 169.0f, 150.0f, 2.8f, 3.0f, 0.0f, C(255, 200, 150, 142), C(255, 130, 66, 70), 1.2f);
            FillEllipseC(g, 169.0f, 151.4f, 1.7f, 1.2f, C(255, 240, 194, 180));
        } else if (p.angry > 0.5f) {
            // 生气嘟嘴：鼓起来的小圆嘴 + 波浪唇线
            FillEllipseC(g, 169.0f, 150.2f, 4.8f, 4.2f, C(255, 242, 166, 158));
            Stroke(g, Open({ PointF(163.8f, 149.8f), PointF(166.4f, 151.8f), PointF(168.9f, 149.4f), PointF(171.4f, 151.8f), PointF(174.0f, 149.8f) }, 0.5f), C(214, 150, 94, 98), 1.35f);
        } else {
            const float mx = 169.0f, my = 147.0f;
            const float mw = 10.6f + open * 1.4f;
            const float mh = 8.9f + open * 3.0f;
            GraphicsPath mo;
            AddClosed(mo, {
                PointF(mx - mw, my - 3.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.9f),
                PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 3.6f),
                PointF(mx + mw * 0.96f, my + 0.6f), PointF(mx + mw * 0.68f, my + mh * 0.52f),
                PointF(mx + mw * 0.34f, my + mh * 0.86f), PointF(mx, my + mh * 0.94f),
                PointF(mx - mw * 0.34f, my + mh * 0.86f), PointF(mx - mw * 0.68f, my + mh * 0.52f),
                PointF(mx - mw * 0.96f, my + 0.6f)
            }, 0.46f);
            FillVGrad(g, mo, my - 5.0f, my + mh, C(255, 238, 160, 152), C(255, 246, 192, 176));
            GraphicsState cs = g.Save();
            g.SetClip(&mo);
            FillEllipseC(g, mx, my + mh * 0.68f, mw * 0.64f, mh * 0.44f, C(255, 250, 208, 192));
            g.Restore(cs);
            Stroke(g, mo, C(200, 160, 104, 102), 1.1f);
            Stroke(g, Open({ PointF(mx - mw, my - 3.6f), PointF(mx - mw * 0.5f, my - 4.6f), PointF(mx, my - 4.9f), PointF(mx + mw * 0.5f, my - 4.6f), PointF(mx + mw, my - 3.6f) }, 0.5f), C(214, 148, 92, 96), 1.4f);
        }
    }
    // 小鼻点
    FillEllipseC(g, 168.6f, 137.6f, 1.0f, 0.75f, C(96, 206, 156, 144));

    // ---- 4b. 眉毛（细弧，画在刘海之前：外端被发束压住，只在额头缺口里露出来）
    if (p.angry > 0.5f) {
        // 生气：眉头向下压成「八」字（贴近眼睛，落在额头缺口内）
        Stroke(g, Open({ PointF(130.8f, 119.2f), PointF(140.6f, 114.4f), PointF(150.8f, 119.6f) }, 0.5f), C(214, 88, 66, 64), 2.8f);
        Stroke(g, Open({ PointF(204.6f, 118.8f), PointF(194.4f, 114.0f), PointF(184.0f, 119.4f) }, 0.5f), C(214, 88, 66, 64), 2.8f);
    } else {
        Stroke(g, Open({ PointF(130.2f, 119.4f), PointF(140.8f, 113.2f), PointF(151.2f, 114.6f) }, 0.5f), C(204, 88, 66, 64), 2.7f);
        Stroke(g, Open({ PointF(183.8f, 114.6f), PointF(194.4f, 109.8f), PointF(205.6f, 116.8f) }, 0.5f), C(204, 88, 66, 64), 2.7f);
    }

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
                PointF(104, 92), PointF(97, 102), PointF(92.8f, 115), PointF(92.2f, 129),
                PointF(95, 141), PointF(101, 150), PointF(110, 155), PointF(120, 156.4f), PointF(131.4f, 152.6f),
                PointF(124.8f, 146.4f), PointF(122.4f, 138), PointF(121.8f, 126), PointF(119, 113),
                PointF(113, 100), PointF(107, 93)
            }, 0.44f);
        } else {
            AddClosed(lk, {
                PointF(212, 90), PointF(226, 93), PointF(237, 101), PointF(243.6f, 113), PointF(245.8f, 128),
                PointF(245, 142), PointF(240, 152), PointF(231, 157.6f), PointF(219, 158.6f), PointF(206.8f, 153.2f),
                PointF(212.4f, 146.6f), PointF(213.4f, 136), PointF(212.2f, 123), PointF(208, 110),
                PointF(203, 98), PointF(199, 91)
            }, 0.44f);
        }
        FillVGrad(g, lk, 92.0f, 158.0f, C(255, 82, 99, 148), C(255, 92, 114, 162));
        GraphicsState cs = g.Save();
        g.SetClip(&lk);
        OverlayBand(g, 118.0f, 158.0f, C(0, 100, 138, 182), C(158, 124, 160, 202));
        if (!right) {
            // 贴脸侧暗面 + 头顶耳鳍下的投影
            Stroke(g, Open({ PointF(124.4f, 104), PointF(124, 124), PointF(125.4f, 140), PointF(131.4f, 151) }, 0.5f), C(96, 54, 68, 116), 5.0f);
            FillEllipseC(g, 102.0f, 100.0f, 13.0f, 9.0f, C(44, 42, 56, 90));
        } else {
            Stroke(g, Open({ PointF(213.6f, 100), PointF(213.6f, 120), PointF(214.4f, 138), PointF(208.4f, 151) }, 0.5f), C(96, 54, 68, 116), 5.0f);
            FillEllipseC(g, 230.0f, 99.0f, 15.0f, 9.0f, C(44, 42, 56, 90));
        }
        g.Restore(cs);
        Stroke(g, lk, C(186, 40, 50, 88), 1.3f);
        if (!right) {
            Stroke(g, Open({ PointF(103, 97), PointF(97, 112), PointF(95.6f, 128), PointF(98.6f, 142), PointF(105.6f, 151.6f) }, 0.5f), Hs(kHairShine, 138), 2.2f);
            Stroke(g, Open({ PointF(110, 95), PointF(108, 112), PointF(109.4f, 130), PointF(114.6f, 145.6f), PointF(122.6f, 154) }, 0.5f), Hs(kHairLine, 140), 1.15f);
            Stroke(g, Open({ PointF(104.6f, 107), PointF(103.2f, 124), PointF(106.2f, 140), PointF(113.6f, 151.4f) }, 0.5f), Hs(kHairLine, 108), 1.0f);
            Stroke(g, Open({ PointF(116, 137), PointF(122.4f, 148.4), PointF(129.4f, 153) }, 0.5f), C(172, 158, 190, 222), 1.8f);
        } else {
            Stroke(g, Open({ PointF(231, 101), PointF(238.6f, 116), PointF(241.4f, 132), PointF(238.6f, 147), PointF(231.4f, 156) }, 0.5f), Hs(kHairShine, 138), 2.2f);
            Stroke(g, Open({ PointF(219, 95), PointF(225, 112), PointF(229, 128), PointF(228.6f, 144), PointF(222.4f, 154.4f) }, 0.5f), Hs(kHairLine, 140), 1.15f);
            Stroke(g, Open({ PointF(212.8f, 104), PointF(216.4f, 120), PointF(218.4f, 136), PointF(214.6f, 150.4f) }, 0.5f), Hs(kHairLine, 108), 1.0f);
            Stroke(g, Open({ PointF(232, 143), PointF(222, 152.6), PointF(211.6f, 155.6f) }, 0.5f), C(172, 158, 190, 222), 1.8f);
        }
        g.Restore(st);
    };
    sideLock(false);
    sideLock(true);

    // ---- 6. 刘海（按正面参考图重排：圆润整片刘海 + 偏右分缝；中央大缕垂在两眼之间、下缘小尖；
    //        左右各留一处倒 V 额头缺口露出眉毛；两侧发片顺太阳穴并入鬓发）
    {
        GraphicsPath bg;
        AddClosed(bg, {
            // 左下起点（压在左鬓发上）
            PointF(127.4f, 131.0f),
            // 左侧外轮廓向上（顺太阳穴，与左鬓发上端衔接）
            PointF(117.8f, 126.4f), PointF(108.8f, 118.4f), PointF(101.8f, 108.4f),
            PointF(97.6f, 96.8f), PointF(98.4f, 85.2f), PointF(104.0f, 74.8f),
            PointF(113.0f, 64.0f), PointF(124.4f, 54.4f), PointF(137.2f, 46.6f),
            // 头顶外框（上缘藏进发箍）
            PointF(150.2f, 41.6f), PointF(164.0f, 39.0f), PointF(178.4f, 38.8f),
            PointF(192.4f, 41.8f), PointF(205.2f, 47.6f), PointF(215.8f, 56.2f),
            PointF(224.6f, 67.2f), PointF(231.2f, 79.6f), PointF(234.2f, 92.0f),
            // 右侧外缘向下（并入右鬓发）
            PointF(233.2f, 104.0f), PointF(229.6f, 114.2f), PointF(222.8f, 122.6f),
            PointF(215.0f, 129.4f), PointF(209.4f, 134.8f),
            // 右侧发片内缘向上 → 右额倒 V 缺口右界
            PointF(211.0f, 129.8f), PointF(208.2f, 124.4f), PointF(206.1f, 120.6f),
            PointF(203.0f, 116.9f), PointF(199.8f, 113.3f), PointF(197.1f, 111.2f),
            PointF(194.2f, 107.6f), PointF(191.2f, 103.8f), PointF(188.6f, 100.0f),
            PointF(186.7f, 96.2f), PointF(184.5f, 92.0f), PointF(182.5f, 85.0f),
            // 右额缺口顶点 → 中央发束右缘向下
            PointF(181.8f, 90.6f), PointF(180.8f, 96.6f), PointF(180.0f, 102.6f),
            PointF(179.4f, 106.4f), PointF(178.6f, 111.0f), PointF(176.8f, 115.4f),
            PointF(174.6f, 118.2f),
            // 中央发束下缘（右→左）：小尖 3 → 浅缺口 → 主尖 2 → 浅缺口 → 左尖 1
            PointF(172.2f, 124.2f),
            PointF(167.8f, 122.4f),
            PointF(164.4f, 129.2f),
            PointF(162.1f, 125.4f),
            PointF(159.9f, 127.8f),
            // 中央发束左缘向上回左额缺口顶点
            PointF(156.8f, 126.8f), PointF(153.8f, 124.6f), PointF(150.6f, 122.6f),
            PointF(147.6f, 118.8f), PointF(145.8f, 114.2f), PointF(144.2f, 109.4f),
            PointF(142.4f, 103.8f), PointF(141.4f, 100.0f), PointF(140.4f, 92.4f),
            // 左额缺口顶点 → 左界向下（右侧露出额头，略放宽成参考图的三角缺口）
            PointF(138.2f, 97.2f), PointF(136.2f, 102.0f), PointF(134.4f, 107.0f),
            PointF(133.0f, 112.0f), PointF(132.0f, 117.4f), PointF(130.4f, 123.6f),
            PointF(128.6f, 129.0f)
        }, 0.26f);
        FillVGrad(g, bg, 38.0f, 132.0f, C(255, 82, 100, 150), C(255, 92, 108, 156));
        GraphicsState cs = g.Save();
        g.SetClip(&bg);

        // ---- 发缝（偏右上，一道略斜的软缝把头顶分成左右两大片）
        Stroke(g, Open({ PointF(182.0f, 85.4f), PointF(183.6f, 78.0f), PointF(186.8f, 70.0f), PointF(191.2f, 62.0f), PointF(196.2f, 55.6f) }, 0.5f), C(96, 38, 46, 54), 3.4f);
        Stroke(g, Open({ PointF(182.2f, 85.4f), PointF(183.8f, 78.0f), PointF(187.0f, 70.0f), PointF(191.4f, 62.0f), PointF(196.4f, 55.6f) }, 0.5f), C(150, 34, 42, 48), 1.3f);

        // ---- 发箍下沿投影 + 两侧弧面暗部（体积）
        FillEllipseC(g, 170.0f, 45.4f, 64.0f, 6.6f, C(48, 44, 56, 92));
        FillEllipseC(g, 106.0f, 104.0f, 12.0f, 23.0f, C(46, 54, 66, 106));
        FillEllipseC(g, 222.0f, 101.0f, 12.5f, 24.0f, C(42, 44, 58, 100));
        FillEllipseC(g, 206.0f, 112.0f, 9.0f, 14.0f, C(36, 48, 60, 98));
        FillEllipseC(g, 133.0f, 90.0f, 8.0f, 14.0f, C(34, 50, 64, 92));

        // ---- 头顶柔光带（发箍下方的一圈浅蓝反光）
        FillEllipseC(g, 140.0f, 62.0f, 13.5f, 5.2f, C(46, 112, 136, 168));
        FillEllipseC(g, 158.0f, 58.4f, 16.0f, 5.0f, C(42, 110, 136, 166));
        FillEllipseC(g, 178.0f, 57.6f, 13.0f, 4.4f, C(38, 108, 134, 162));
        FillEllipseC(g, 196.0f, 60.4f, 10.0f, 3.8f, C(34, 104, 130, 154));

        // ---- 中央发束上部的 M 形高光（参考图最醒目的一簇锐利反光：双层套叠，外层柔、内芯亮）
        FillEllipseC(g, 160.4f, 67.0f, 13.0f, 3.8f, C(42, 108, 136, 168));
        FillEllipseC(g, 171.4f, 64.6f, 6.0f, 2.6f, C(40, 108, 136, 160));
        GraphicsPath gloss;
        AddClosed(gloss, {
            PointF(147.8f, 71.2f), PointF(150.0f, 65.4f), PointF(154.2f, 62.4f), PointF(158.2f, 64.4f),
            PointF(160.2f, 60.6f), PointF(164.6f, 61.2f), PointF(166.0f, 65.2f), PointF(168.8f, 62.2f),
            PointF(173.4f, 63.0f), PointF(177.0f, 67.4f), PointF(174.0f, 70.2f), PointF(170.6f, 69.0f),
            PointF(168.4f, 72.6f), PointF(164.8f, 70.8f), PointF(162.4f, 74.0f), PointF(158.8f, 71.8f),
            PointF(155.4f, 74.6f), PointF(152.2f, 72.4f), PointF(149.6f, 73.6f)
        }, 0.4f);
        FillSolid(g, gloss, C(94, 120, 150, 198));
        {
            GraphicsState hs = g.Save();
            g.TranslateTransform(162.0f, 67.2f);
            g.ScaleTransform(0.82f, 0.72f);
            g.TranslateTransform(-162.0f, -67.2f);
            FillSolid(g, gloss, C(132, 152, 182, 222));
            g.Restore(hs);
        }
        // 左侧两粒细小反光碎点
        FillEllipseC(g, 143.8f, 67.8f, 1.7f, 0.9f, C(66, 120, 146, 176));
        FillEllipseC(g, 145.8f, 73.0f, 1.3f, 0.75f, C(58, 114, 140, 168));

        // ---- 中央发束下半段与两侧发片的受光面
        FillEllipseC(g, 151.5f, 97.0f, 4.2f, 12.5f, C(48, 104, 122, 156));
        FillEllipseC(g, 149.2f, 111.0f, 2.8f, 7.0f, C(44, 108, 126, 148));
        FillEllipseC(g, 166.0f, 101.0f, 3.4f, 10.0f, C(40, 98, 116, 142));
        FillEllipseC(g, 219.0f, 94.0f, 5.0f, 14.0f, C(44, 104, 126, 154));
        FillEllipseC(g, 225.4f, 108.0f, 3.0f, 8.0f, C(36, 102, 124, 142));
        FillEllipseC(g, 111.0f, 98.0f, 4.0f, 11.0f, C(38, 100, 120, 146));
        FillEllipseC(g, 122.4f, 84.0f, 5.0f, 7.4f, C(34, 98, 120, 140));

        // ---- 缺口边缘/发束内侧的柔和暗边（让发片有厚度且层次分明）
        Stroke(g, Open({ PointF(140.8f, 93.4f), PointF(142.6f, 102.2f), PointF(145.0f, 111.2f), PointF(148.0f, 119.0f), PointF(151.4f, 124.0f) }, 0.5f), C(96, 54, 68, 112), 2.2f);
        Stroke(g, Open({ PointF(182.4f, 86.4f), PointF(181.0f, 97.0f), PointF(180.0f, 106.0f), PointF(177.2f, 114.2f), PointF(174.2f, 118.0f) }, 0.5f), C(94, 52, 66, 110), 2.4f);
        Stroke(g, Open({ PointF(208.4f, 131.6f), PointF(206.2f, 122.6f), PointF(201.0f, 114.8f), PointF(194.0f, 105.2f), PointF(187.2f, 95.0f) }, 0.5f), C(88, 50, 64, 104), 2.0f);
        Stroke(g, Open({ PointF(128.2f, 128.8f), PointF(132.0f, 122.2f), PointF(134.4f, 114.2f), PointF(136.4f, 105.0f), PointF(139.2f, 96.2f) }, 0.5f), C(84, 50, 62, 100), 1.8f);
        // 分缕小折痕（中央发束内侧）
        Stroke(g, Open({ PointF(158.2f, 78.0f), PointF(155.4f, 98.0f), PointF(158.0f, 116.0f), PointF(160.8f, 125.0f) }, 0.5f), C(74, 46, 58, 92), 1.3f);
        Stroke(g, Open({ PointF(171.4f, 78.6f), PointF(168.4f, 98.0f), PointF(168.2f, 112.0f), PointF(168.0f, 122.0f) }, 0.5f), C(70, 46, 58, 88), 1.25f);
        g.Restore(cs);

        // ---- 外轮廓
        Stroke(g, bg, C(186, 40, 50, 88), 1.3f);

        // ---- 发流丝线（顺头型自头顶向两侧/向下散开）
        Stroke(g, Open({ PointF(160.4f, 48.0f), PointF(148.0f, 60.0f), PointF(139.6f, 76.0f), PointF(137.4f, 92.0f) }, 0.5f), Hs(kHairLine, 96), 1.1f);
        Stroke(g, Open({ PointF(131.0f, 52.6f), PointF(118.0f, 66.4f), PointF(108.6f, 84.0f), PointF(105.4f, 104.0f) }, 0.5f), Hs(kHairLine, 94), 1.1f);
        Stroke(g, Open({ PointF(170.4f, 52.0f), PointF(160.4f, 64.0f), PointF(153.2f, 82.0f), PointF(150.0f, 103.0f), PointF(151.4f, 120.0f) }, 0.5f), Hs(kHairLine, 102), 1.15f);
        Stroke(g, Open({ PointF(176.8f, 55.0f), PointF(172.4f, 72.0f), PointF(167.0f, 92.0f), PointF(165.4f, 112.0f) }, 0.5f), Hs(kHairLine, 90), 1.1f);
        Stroke(g, Open({ PointF(190.4f, 49.6f), PointF(184.6f, 64.0f), PointF(180.8f, 78.0f) }, 0.5f), Hs(kHairLine, 92), 1.05f);
        Stroke(g, Open({ PointF(199.0f, 54.0f), PointF(207.6f, 70.4f), PointF(212.4f, 90.0f), PointF(211.4f, 108.0f) }, 0.5f), Hs(kHairLine, 94), 1.1f);
        Stroke(g, Open({ PointF(208.0f, 56.0f), PointF(218.0f, 74.0f), PointF(224.0f, 94.0f), PointF(222.6f, 112.0f) }, 0.5f), Hs(kHairLine, 88), 1.05f);
        Stroke(g, Open({ PointF(150.6f, 112.0f), PointF(152.4f, 121.0f) }, 0.5f), Hs(kHairLine, 78), 1.0f);
        Stroke(g, Open({ PointF(173.4f, 108.0f), PointF(171.6f, 120.0f) }, 0.5f), Hs(kHairLine, 76), 1.0f);

        // ---- 发丝高光（细而柔的亮线）
        Stroke(g, Open({ PointF(163.0f, 47.4f), PointF(150.4f, 58.0f), PointF(143.0f, 72.0f) }, 0.5f), C(76, 148, 174, 200), 1.35f);
        Stroke(g, Open({ PointF(191.0f, 50.0f), PointF(201.4f, 62.0f), PointF(209.4f, 78.0f), PointF(212.6f, 94.0f) }, 0.5f), C(70, 144, 170, 192), 1.3f);
        Stroke(g, Open({ PointF(146.6f, 88.0f), PointF(143.2f, 100.0f), PointF(144.4f, 110.0f) }, 0.5f), C(62, 132, 158, 184), 1.2f);
        Stroke(g, Open({ PointF(156.0f, 84.0f), PointF(152.4f, 98.0f), PointF(152.8f, 112.0f) }, 0.5f), C(56, 128, 154, 176), 1.15f);
        Stroke(g, Open({ PointF(216.0f, 84.0f), PointF(222.0f, 98.0f), PointF(222.4f, 110.0f) }, 0.5f), C(54, 124, 150, 172), 1.15f);
    }

    // ---- 7. 发箍前带（白色缎带压在头发上，带褶皱线）
    {
        const int N = 22;
        PointF pts[23];
        auto bandPt = [&](float t, float rx, float ry) {
            const float deg = 183.0f + t * 174.0f;
            const float rad = deg * kPi / 180.0f;
            return PointF(166.5f + rx * std::cos(rad), 81.5f + ry * std::sin(rad));
        };
        for (int i = 0; i <= N; ++i) pts[i] = bandPt((float)i / (float)N, 62.0f, 49.8f);
        GraphicsPath band;
        band.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, band, C(255, 178, 172, 184), 9.0f);
        Stroke(g, band, C(255, 242, 237, 232), 7.0f);
        // 带子内缘细线
        for (int i = 0; i <= N; ++i) pts[i] = bandPt((float)i / (float)N, 58.8f, 46.6f);
        GraphicsPath inner;
        inner.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, inner, C(165, 198, 192, 206), 1.1f);
        // 褶皱短线（径向）
        for (int i = 1; i < N; i += 2) {
            const PointF a = bandPt((float)i / (float)N, 59.0f, 46.8f);
            const PointF b = bandPt((float)i / (float)N, 65.0f, 52.8f);
            StrokeStraight(g, a.X, a.Y, b.X, b.Y, C(84, 194, 188, 204), 1.0f);
        }
        // 带子上缘亮线
        for (int i = 0; i <= N; ++i) pts[i] = bandPt((float)i / (float)N, 64.2f, 52.0f);
        GraphicsPath outer;
        outer.AddCurve(pts, N + 1, 0.5f);
        Stroke(g, outer, C(130, 236, 232, 228), 1.5f);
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
            PointF(232, 104), PointF(246, 106.4f), PointF(260, 112), PointF(272, 119), PointF(279.6f, 127.4f),
            PointF(271, 131.6f), PointF(262, 134.4f), PointF(252, 138.8f), PointF(242, 144), PointF(234.6f, 146.6f),
            PointF(231.4f, 134), PointF(231.0f, 118)
        }, 0.44f);
        FillVGrad(g, fin, 104.0f, 147.0f, kFinTop, kFinBot);
        Stroke(g, fin, kFinLine, 1.7f);
        // 浅腹褶（沿下缘扇贝形，略超出翼缘）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(236.4f, 137.4f), PointF(248, 131.2f), PointF(260, 127.0f), PointF(270, 124.0f), PointF(278.4f, 125.8f),
            PointF(276.4f, 130.4f), PointF(269.4f, 131.4f), PointF(266.6f, 135.0f), PointF(261.0f, 133.2f),
            PointF(257.6f, 137.8f), PointF(252.0f, 135.8f), PointF(248.2f, 140.6f), PointF(242.8f, 138.4f),
            PointF(239.0f, 143.4f), PointF(235.2f, 141.0f)
        }, 0.40f);
        FillVGrad(g, belly, 124.0f, 144.0f, kFinBelly, C(255, 134, 136, 168));
        Stroke(g, belly, C(232, 112, 114, 146), 1.1f);
        Stroke(g, Open({ PointF(240, 133), PointF(256, 128), PointF(272, 126.4f) }, 0.5f), C(110, 96, 118, 170), 1.0f);
        Stroke(g, Open({ PointF(236, 108), PointF(254, 112), PointF(270, 120) }, 0.5f), C(150, 150, 186, 160), 2.2f);
        Stroke(g, Open({ PointF(244, 122), PointF(258, 124), PointF(270, 122) }, 0.5f), C(120, 112, 146, 140), 1.4f);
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
            PointF(99, 113), PointF(88, 116.6f), PointF(78, 123), PointF(70, 131), PointF(65.6f, 138.4f),
            PointF(72, 142.4f), PointF(82, 146), PointF(92, 150), PointF(98.6f, 147.4f), PointF(98.4f, 130),
            PointF(98.8f, 118)
        }, 0.44f);
        FillVGrad(g, fin, 112.0f, 151.0f, kFinTop, kFinBot);
        Stroke(g, fin, kFinLine, 1.7f);
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(68.0f, 136.4f), PointF(74.6f, 140.2f), PointF(82, 143.4f), PointF(90, 146.6f), PointF(96.6f, 148.6f),
            PointF(97.4f, 144.6f), PointF(90, 142.4f), PointF(82, 139.4f), PointF(74, 135.4f), PointF(67.6f, 133.8f)
        }, 0.40f);
        FillVGrad(g, belly, 134.0f, 150.0f, C(255, 152, 154, 186), C(255, 132, 134, 166));
        Stroke(g, belly, C(232, 112, 114, 146), 1.1f);
        Stroke(g, Open({ PointF(95, 138), PointF(82, 133), PointF(71, 129) }, 0.5f), C(110, 96, 118, 168), 1.0f);
        Stroke(g, Open({ PointF(94, 117), PointF(80, 120.6f), PointF(69, 130) }, 0.5f), C(150, 150, 186, 160), 2.2f);
        g.Restore(st);
    }
}

}  // namespace detail

// ---- 对外入口：在 340x310 逻辑画布上绘制完整的鲸鱼娘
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

    // ---- 3. 双腿白袜 + 玛丽珍鞋（裙下只露一小截）；两腿绕胯部摆动 / 抬脚做腿部动画；踢腿时右腿绕胯部转出，画在裙子前面
    auto drawLegAnimated = [&](float cx, bool right, float deg, float lift) {
        GraphicsState st = g.Save();
        if (std::fabs(deg) > 0.05f || std::fabs(lift) > 0.05f) {
            // 绕胯部（裙摆遮挡处 y≈260）旋转摆动；抬脚用负向平移，袜口被裙摆遮住更多 = 抬腿小碎步
            g.TranslateTransform(cx, 260.0f);
            g.RotateTransform(deg);
            g.TranslateTransform(-cx, -260.0f - lift);
        }
        DrawLeg(g, cx, right);
        g.Restore(st);
    };
    const bool kicking = std::fabs(p.kick) > 0.05f;
    const bool kickingL = std::fabs(p.kickL) > 0.05f;
    if (!kickingL) drawLegAnimated(155.0f, false, p.legL, p.legLiftL);
    if (!kicking) drawLegAnimated(192.5f, true, p.legR, p.legLiftR);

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

    // ---- 4c. 飞踢：右腿向右踢出 / 左腿向左踢出（不用镜像，换一条腿踢）
    if (kicking) {
        GraphicsState ks = g.Save();
        g.TranslateTransform(192.5f, 258.0f);
        g.RotateTransform(p.kick);
        g.TranslateTransform(-192.5f, -258.0f);
        DrawLeg(g, 192.5f, true);
        g.Restore(ks);
    }
    if (kickingL) {
        GraphicsState ks = g.Save();
        g.TranslateTransform(155.0f, 258.0f);
        g.RotateTransform(p.kickL);
        g.TranslateTransform(-155.0f, -258.0f);
        DrawLeg(g, 155.0f, false);
        g.Restore(ks);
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
