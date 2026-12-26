// whale_art.h —— 蓝发鲸鱼女仆：纯 GDI+ 矢量绘制（不依赖任何位图资源）
// 逻辑画布 340x310，脚底中心 (170, 297)。所有部件按图层顺序用路径 + 渐变 + 柔光绘制，
// 姿态参数 Pose 由 pet.cpp 按实时状态与动画配置填充，因此每一个部件都能被动画驱动。
//
// 坐标体系：直接取自参考视频抽帧（490x860，正面帧 n=87）换算到画布：
//   X = 170 + (rx - 227.5) * 0.576 ，Y = 297 - (714 - ry) * 0.576
// 关键锚点（画布坐标，逐区域量取自参考帧）：
//   呆毛：根 (169,29) 弧顶 (152,15.5) 尖 (131.5,32)
//   发箍：白箍圆心 (189,86)，白箍带 r≈39.6..43.4，外侧荷叶 15 瓣（189°..366°，每瓣 ~11.8°，r≈58..60）
//   蝴蝶结：x254..278 y90..113，浅钢蓝环 + 两飘带至 y≈112
//   右耳鳍：鳍面 (244,103)..(297.4,140.4)，腹面带斜垂至 (296.8,144.4)..(243.8,126.6)；左耳鳍 (92.4..115,127.6..143.6)
//   刘海：右额 V 形开口 (186.9,102.6)→(197.4,118.2)→(216.5,134)；左小露额孔 (137.5..143.6,110.2..122)；中央发瓣下缘 y≈136.5
//   左眼：虹膜 (147.6,137.6) rx9.6 ry11.5；右眼：虹膜 (195.8,136.4) rx10.9 ry11.4；眉为细挑眉（内低外高）
//   嘴：x160.4..177.6 y152.4..165.4，中心 (169.2,159.0)，上缘近平微凹、左角略尖、下缘圆弧
//   脸：x133.8..213.6，下巴 y≈173；腮红 (146.8,156.4)/(201.6,155.8)
//   后发：左片最远 x≈91@y204，右片最远 x≈295@y210，底端卷尖 y≈275.6
//   领结 (175.6,175.6) 白翻领 x154..194 y168.6..183 / 白衬衫 x160.6..188 / 深蓝肩带 x150.5..161 与 188..198
//   腰带 y203.6..213.4 x151..199 / 左袖 (140,195.5) 左拳 (145.6,194) 右袖 (212,206.4) 右拳 (206.6,205.6)
//   围裙：外圈 26 瓣荷叶 r4.45 (x137..207,y208..262.5)，主面 x139.6..203.8 y210.2..262，鲸鱼刺绣 (179.2,241.2) s0.80
//   衬裙：23 瓣联合荷叶 r5 沿 (112..251,246..286)，底 y≈285
//   裙：外轮廓 (115.8,233)..(240.4,251)..(190,203.4)，底 y≈277.6；饰件蝴蝶结 (120.6,235)/(209.6,259.4) 与星 (228.4,246.2) 等
//   尾巴：深藏青弯尾，尾尖 (306.6,196.4)，绕 (232,266) 摆动
//   左鞋 (145.5..157,280..296) 右鞋 (193..215,288..299)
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
inline void StrokeStraight(Graphics& g, float x0, float y0, float x1, float y1, Color c, float w) {
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawLine(&pen, x0, y0, x1, y1);
}
inline void StrokeArc(Graphics& g, float cx, float cy, float rx, float ry, float startDeg, float sweepDeg, Color c, float w) {
    Pen pen(c, w);
    pen.SetStartCap(LineCapRound);
    pen.SetEndCap(LineCapRound);
    g.DrawArc(&pen, cx - rx, cy - ry, rx * 2.0f, ry * 2.0f, startDeg, sweepDeg);
}

// 垂直多段渐变填充
inline void FillVGradN(Graphics& g, const GraphicsPath& p, float y0, float y1, std::initializer_list<Color> cols) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    std::vector<Color> v(cols);
    const int n = (int)v.size();
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), v.front(), v.back());
    if (n > 2) {
        std::vector<REAL> pos(n);
        for (int i = 0; i < n; ++i) pos[i] = (float)i / (float)(n - 1);
        br.SetInterpolationColors(v.data(), pos.data(), n);
    }
    g.FillPath(&br, &p);
}
// 垂直渐变填充（两色）
inline void FillVGrad(Graphics& g, const GraphicsPath& p, float y0, float y1, Color c0, Color c1) {
    if (y1 <= y0) y1 = y0 + 1.0f;
    LinearGradientBrush br(PointF(0.0f, y0), PointF(0.0f, y1), c0, c1);
    g.FillPath(&br, &p);
}
// 径向柔光椭圆（中心实色 → 边缘透明）
inline void FillBlob(Graphics& g, float cx, float cy, float rx, float ry, Color center, Color edge) {
    GraphicsPath p;
    p.AddEllipse(cx - rx, cy - ry, rx * 2.0f, ry * 2.0f);
    PathGradientBrush br(&p);
    br.SetCenterPoint(PointF(cx, cy));
    br.SetCenterColor(center);
    Color sc[1] = { edge };
    INT n = 1;
    br.SetSurroundColors(sc, &n);
    g.FillPath(&br, &p);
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
// 带旋转的椭圆（荷叶瓣 / 花瓣）
inline void FillRotEllipse(Graphics& g, float cx, float cy, float rx, float ry, float rotDeg,
                           float y0, float y1, std::initializer_list<Color> cols, Color line, float lw) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.RotateTransform(rotDeg);
    GraphicsPath p;
    p.AddEllipse(-rx, -ry, rx * 2.0f, ry * 2.0f);
    FillVGradN(g, p, y0, y1, cols);
    if (lw > 0.0f) Stroke(g, p, line, lw);
    g.Restore(st);
}
// 四角星（裙摆浅金小星星）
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

// ================================================================ 配色（逐点取样自参考视频正面帧 n=87）
static const Color kHairBase  = C(255, 88, 99, 146);   // 头顶板岩蓝 #58638F
static const Color kHairBase2 = C(255, 91, 103, 151);
static const Color kHairMid   = C(255, 100, 114, 162);
static const Color kHairDeep  = C(255, 72, 82, 124);
static const Color kHairLight = C(255, 128, 149, 190); // 柔光高光 #8095BE
static const Color kHairTip   = C(255, 132, 160, 188); // 发尾浅灰蓝 #84A0BC
static const Color kHairTipL  = C(255, 154, 182, 204);
static const Color kHairLine  = C(228, 42, 48, 84);
static const Color kSkinHi    = C(255, 250, 228, 219);
static const Color kSkinMid   = C(255, 245, 215, 206);
static const Color kSkinSh    = C(255, 230, 194, 187);
static const Color kSkinLine  = C(195, 160, 112, 106);
static const Color kLash      = C(255, 40, 30, 42);
static const Color kBrow      = C(215, 78, 54, 72);
static const Color kDressTop  = C(255, 80, 76, 108);
static const Color kDressMid  = C(255, 66, 63, 94);
static const Color kDressBot  = C(255, 52, 50, 78);
static const Color kDressDark = C(255, 38, 36, 58);
static const Color kDressLine = C(228, 30, 28, 48);
static const Color kApronHi   = C(255, 246, 241, 243);
static const Color kApronMid  = C(255, 233, 228, 232);
static const Color kApronSh   = C(255, 206, 198, 216);
static const Color kLaceLine  = C(172, 138, 128, 154);
static const Color kShirtHi   = C(255, 242, 236, 242);
static const Color kShirtSh   = C(255, 212, 204, 222);
static const Color kGold      = C(238, 206, 191, 164);  // 浅金饰线 #CEBFA4
static const Color kGoldHi    = C(240, 232, 220, 196);
static const Color kGoldDark  = C(230, 148, 134, 114);
static const Color kBowTop    = C(255, 172, 203, 227);
static const Color kBowMid    = C(255, 126, 162, 200);
static const Color kBowDark   = C(255, 92, 126, 168);
static const Color kBowLine   = C(228, 54, 68, 110);
static const Color kFinTop    = C(255, 74, 80, 116);
static const Color kFinBot    = C(255, 54, 60, 94);
static const Color kFinBelly  = C(255, 170, 169, 197);
static const Color kFinBellySh= C(255, 130, 130, 162);
static const Color kFinLine   = C(232, 40, 46, 74);
static const Color kTailTop   = C(255, 72, 78, 110);
static const Color kTailBot   = C(255, 52, 58, 88);
static const Color kTailLine  = C(225, 32, 36, 60);
static const Color kShoe      = C(255, 62, 62, 94);
static const Color kShoeDark  = C(255, 40, 40, 62);
static const Color kWhaleInk  = C(255, 64, 68, 100);

// ================================================================ 1. 鲸尾（裙后右侧伸出：深藏青细长弯尾，向右上翘起尾尖）
// 量测：尾根藏裙后 (240..268, 272)；外缘经 (288,254) (304,229) (310,206) 至尖 (306.5,196.5)
inline void DrawTail(Graphics& g, float wag) {
    GraphicsState st = g.Save();
    g.TranslateTransform(232.0f, 266.0f);
    g.RotateTransform(wag * 3.8f);
    g.TranslateTransform(-232.0f, -266.0f);

    GraphicsPath tl;
    AddClosed(tl, {
        PointF(224, 272), PointF(244, 268), PointF(262, 260), PointF(279, 249), PointF(293, 238),
        PointF(303, 226), PointF(309.4f, 214), PointF(313.0f, 205), PointF(307.8f, 195.6f),
        PointF(303.0f, 198.4f), PointF(300.2f, 204.0f), PointF(301.0f, 213.0f), PointF(296.6f, 225.0f),
        PointF(289.0f, 236.0f), PointF(279.0f, 246.0f), PointF(268.0f, 256.0f), PointF(256.0f, 264.0f),
        PointF(242.0f, 271.0f), PointF(230.0f, 276.0f)
    }, 0.42f);
    FillVGradN(g, tl, 196.0f, 276.0f, { C(255, 66, 74, 112), C(255, 58, 66, 102), C(255, 40, 48, 82), C(255, 24, 30, 58) });

    GraphicsState cs = g.Save();
    g.SetClip(&tl);
    // 内侧（左侧）暗面
    FillBlob(g, 284.0f, 240.0f, 16.0f, 26.0f, C(110, 20, 26, 54), C(0, 20, 26, 54));
    // 下段更深
    FillBlob(g, 250.0f, 270.0f, 34.0f, 12.0f, C(110, 18, 24, 50), C(0, 18, 24, 50));
    // 外缘受光边
    Stroke(g, Open({ PointF(266, 258), PointF(283, 247), PointF(297, 234), PointF(305.6f, 220), PointF(310.6f, 207), PointF(306.4f, 197.6f) }, 0.5f),
           C(120, 86, 106, 146), 1.8f);
    // 尾尖亮点
    Stroke(g, Open({ PointF(302.6f, 201.0f), PointF(305.4f, 197.6f), PointF(306.8f, 199.0f) }, 0.5f),
           C(170, 130, 146, 184), 1.4f);
    // 中部柔和亮面
    FillBlob(g, 298.0f, 214.0f, 5.0f, 12.0f, C(60, 92, 108, 148), C(0, 92, 108, 148));
    g.Restore(cs);

    Stroke(g, tl, kTailLine, 1.5f);
    g.Restore(st);
}

// ================================================================ 2. 后发（两侧大波浪卷发：板岩蓝顶部 → 浅灰蓝卷尾，发尾卷翘；轮廓量测自参考）
inline void DrawBackHair(Graphics& g, float sway) {
    auto sx = [&](float x, float y) {
        const float w = y < 130.0f ? 0.0f : (y - 130.0f) / 120.0f;
        return x + sway * w * w * 5.0f;
    };
    auto P = [&](float x, float y) { return PointF(sx(x, y), y); };
    auto cl = [&](std::initializer_list<PointF> pts, float tension, float w, Color c) {
        std::vector<PointF> v;
        for (const PointF& q : pts) v.push_back(PointF(sx(q.X, q.Y), q.Y));
        GraphicsPath p;
        p.AddCurve(v.data(), (INT)v.size(), tension);
        Pen pen(c, w);
        pen.SetStartCap(LineCapRound);
        pen.SetEndCap(LineCapRound);
        g.DrawPath(&pen, &p);
    };
    auto blob = [&](float x, float y, float rx, float ry, Color c0, Color c1) {
        FillBlob(g, sx(x, y), y, rx, ry, c0, c1);
    };

    // ================= 左侧后发 =================
    {
        GraphicsPath hair;
        AddClosed(hair, {
            P(134, 92), P(124, 95), P(115, 102), P(109, 112), P(111, 124), P(111, 136), P(113, 146),
            P(117, 154), P(116, 162), P(109, 168), P(104, 174), P(101.4f, 180), P(102.2f, 186),
            P(101.6f, 192), P(94, 198), P(91, 204), P(93, 209), P(97.6f, 214), P(100, 220),
            P(104.6f, 226), P(103.6f, 232), P(107.6f, 237), P(112, 232), P(118, 228), P(126, 228),
            P(131, 226), P(134, 214), P(135.6f, 196), P(136, 178), P(136, 158), P(135, 138),
            P(135, 118), P(139, 104), P(138, 94)
        }, 0.42f);
        FillVGradN(g, hair, 92.0f, 238.0f, {
            kHairBase, kHairBase, C(255, 86, 98, 146), C(255, 90, 104, 152),
            C(255, 98, 116, 164), C(255, 112, 136, 178), C(255, 130, 156, 186)
        });
        GraphicsState cs = g.Save();
        g.SetClip(&hair);
        // 靠身体内侧暗部
        blob(128, 180, 14, 48, C(112, 58, 68, 112), C(0, 58, 68, 112));
        // 上段贴头暗面
        blob(115, 106, 15, 13, C(88, 56, 64, 104), C(0, 56, 64, 104));
        // 下段提亮（淡灰蓝光团）
        blob(108, 204, 16, 16, C(104, 140, 176, 200), C(0, 140, 176, 200));
        blob(104, 226, 12, 9, C(96, 150, 182, 204), C(0, 150, 182, 204));
        // ---- 外层大波浪（受光边 + 内侧暗槽 + 受光脊） ----
        cl({ P(112, 150), P(107, 160), P(103, 172), P(100, 184), P(99, 196), P(96, 206), P(97, 214) }, 0.5f, 2.0f, C(150, 162, 190, 216));
        cl({ P(116, 156), P(111, 168), P(107, 180), P(105, 192), P(106, 204), P(109, 214), P(108, 224) }, 0.5f, 4.2f, C(106, 72, 84, 130));
        cl({ P(111, 196), P(108, 204), P(109, 212), P(112, 220) }, 0.5f, 4.0f, C(76, 100, 134, 160));
        cl({ P(122, 160), P(118, 174), P(116, 188), P(117, 202), P(120, 214), P(118, 224) }, 0.5f, 3.8f, C(92, 70, 86, 134));
        cl({ P(126, 168), P(123, 184), P(123, 200), P(125, 214), P(128, 224) }, 0.5f, 3.2f, C(64, 92, 126, 150));
        // 下段分瓣卷曲（几缕向下卷尖）
        cl({ P(103, 210), P(102, 218), P(104, 225), P(108, 231) }, 0.5f, 2.6f, C(70, 116, 150, 190));
        cl({ P(111, 208), P(110, 218), P(112, 227), P(116, 233) }, 0.5f, 2.4f, C(120, 64, 76, 118));
        cl({ P(96, 208), P(94, 214), P(97, 220) }, 0.5f, 1.8f, C(142, 48, 56, 88));
        cl({ P(103, 230), P(106, 234), P(108, 236.6f) }, 0.5f, 2.0f, C(142, 48, 56, 88));
        // 发丝细线
        cl({ P(130, 126), P(124, 144), P(121, 164), P(122, 186) }, 0.5f, 1.0f, C(92, 50, 58, 90));
        cl({ P(133, 138), P(130, 162), P(130, 186), P(132, 206) }, 0.5f, 1.0f, C(88, 48, 56, 84));
        g.Restore(cs);
        Stroke(g, hair, kHairLine, 1.45f);
    }

    // ================= 右侧后发 =================
    {
        GraphicsPath hair;
        AddClosed(hair, {
            P(242, 94), P(252, 103), P(262, 115), P(270, 129), P(277, 143), P(284, 156),
            P(290, 166), P(291, 172), P(289, 180), P(290, 190), P(288, 198), P(292, 203),
            P(295, 210), P(294, 218), P(290, 224), P(284, 229), P(280, 237), P(276, 245),
            P(270, 253), P(266, 261), P(268, 267), P(263, 273), P(257, 275.6f), P(252, 271),
            P(247, 273), P(241, 267), P(236, 257), P(231, 244), P(228, 226), P(226, 206),
            P(225, 186), P(226, 166), P(228, 146), P(233, 126), P(238, 108), P(241, 98)
        }, 0.42f);
        FillVGradN(g, hair, 94.0f, 280.0f, {
            C(255, 86, 96, 142), kHairBase2, C(255, 90, 104, 152), C(255, 96, 114, 160),
            C(255, 108, 130, 174), C(255, 124, 150, 186), kHairTip
        });
        GraphicsState cs = g.Save();
        g.SetClip(&hair);
        // 靠身体内侧暗部
        blob(232, 190, 14, 54, C(110, 56, 64, 110), C(0, 56, 64, 110));
        // 上段（鳍后）暗面
        blob(262, 140, 18, 14, C(92, 54, 62, 104), C(0, 54, 62, 104));
        // 中下段提亮（淡灰蓝光团）
        blob(280, 208, 15, 16, C(104, 140, 176, 200), C(0, 140, 176, 200));
        blob(268, 244, 16, 13, C(100, 150, 184, 204), C(0, 150, 184, 204));
        // 外层大波浪
        cl({ P(288, 170), P(291, 180), P(290, 192), P(294, 202), P(297, 212), P(294, 222) }, 0.5f, 2.0f, C(150, 164, 190, 214));
        cl({ P(284, 166), P(286, 180), P(285, 196), P(288, 212), P(285, 224), P(278, 238), P(271, 250) }, 0.5f, 4.4f, C(108, 72, 84, 130));
        cl({ P(276, 170), P(277, 188), P(278, 204), P(276, 220), P(269, 234), P(260, 246) }, 0.5f, 4.2f, C(72, 100, 134, 160));
        cl({ P(268, 158), P(266, 178), P(268, 198), P(264, 216), P(256, 232), P(246, 244) }, 0.5f, 4.2f, C(88, 68, 84, 132));
        cl({ P(258, 152), P(254, 174), P(256, 196), P(250, 216), P(241, 234), P(236, 248) }, 0.5f, 3.6f, C(70, 96, 130, 154));
        // 下段分瓣卷尖
        cl({ P(283, 236), P(279, 246), P(272, 256), P(268, 266) }, 0.5f, 2.6f, C(70, 116, 150, 190));
        cl({ P(268, 240), P(262, 252), P(258, 264), P(260, 274) }, 0.5f, 2.4f, C(118, 62, 74, 118));
        cl({ P(291, 224), P(287, 234), P(280, 244), P(274, 252) }, 0.5f, 1.9f, C(142, 48, 56, 88));
        cl({ P(270, 262), P(267, 272), P(268, 276.6f) }, 0.5f, 2.0f, C(142, 48, 56, 88));
        cl({ P(252, 262), P(250, 272), P(252, 277) }, 0.5f, 1.8f, C(138, 48, 56, 88));
        // 发丝细线
        cl({ P(250, 128), P(259, 148), P(264, 170), P(262, 194) }, 0.5f, 1.0f, C(90, 50, 58, 90));
        cl({ P(270, 148), P(278, 166), P(282, 186), P(280, 206) }, 0.5f, 1.0f, C(86, 48, 56, 84));
        g.Restore(cs);
        Stroke(g, hair, kHairLine, 1.45f);
    }
}

// ================================================================ 3. 腿：小腿皮肤 + 白短袜 + 深蓝玛丽珍鞋（带搭扣小蝶）
inline void DrawLeg(Graphics& g, float cx, float topY, bool right) {
    // 小腿皮肤（裙摆下露出的一小截）
    {
        GraphicsPath leg;
        AddClosed(leg, {
            PointF(cx - 6.8f, topY - 4.0f), PointF(cx - 7.4f, topY + 3.0f), PointF(cx - 6.2f, topY + 8.5f),
            PointF(cx + 6.4f, topY + 8.5f), PointF(cx + 7.4f, topY + 3.0f), PointF(cx + 6.8f, topY - 4.0f)
        }, 0.42f);
        FillVGrad(g, leg, topY - 4.0f, topY + 9.0f, C(255, 240, 213, 204), C(255, 224, 187, 180));
        Stroke(g, leg, C(160, 180, 134, 128), 1.0f);
    }
    // 白短袜（袜口微荷叶）
    {
        GraphicsPath sock;
        AddClosed(sock, {
            PointF(cx - 8.6f, topY + 1.0f), PointF(cx - 9.4f, topY + 5.2f), PointF(cx - 8.8f, topY + 9.6f),
            PointF(cx - 2.0f, topY + 11.6f), PointF(cx + 5.6f, topY + 11.6f), PointF(cx + 9.2f, topY + 9.2f),
            PointF(cx + 9.4f, topY + 5.0f), PointF(cx + 8.6f, topY + 1.0f), PointF(cx, topY - 0.6f)
        }, 0.45f);
        FillVGradN(g, sock, topY, topY + 12.0f, { C(255, 242, 236, 242), C(255, 230, 222, 234), C(255, 206, 198, 216) });
        GraphicsState cs = g.Save();
        g.SetClip(&sock);
        FillBlob(g, cx + 3.0f, topY + 9.0f, 8.0f, 4.0f, C(110, 150, 142, 168), C(0, 150, 142, 168));
        // 袜口小荷叶弧
        Stroke(g, Open({ PointF(cx - 8.4f, topY + 3.4f), PointF(cx - 4.2f, topY + 4.6f), PointF(cx, topY + 2.8f),
                         PointF(cx + 4.4f, topY + 4.6f), PointF(cx + 8.4f, topY + 3.2f) }, 0.5f), C(120, 186, 178, 198), 1.0f);
        g.Restore(cs);
        Stroke(g, sock, C(170, 138, 132, 160), 1.0f);
    }
    // 深蓝玛丽珍鞋
    {
        GraphicsPath shoe;
        AddClosed(shoe, {
            PointF(cx - 10.6f, topY + 8.8f), PointF(cx - 10.2f, topY + 13.0f), PointF(cx - 6.0f, topY + 17.6f),
            PointF(cx + 0.6f, topY + 19.2f), PointF(cx + 7.2f, topY + 18.2f), PointF(cx + 10.6f, topY + 14.0f),
            PointF(cx + 10.4f, topY + 9.0f), PointF(cx + 5.6f, topY + 6.2f), PointF(cx - 2.0f, topY + 5.8f), PointF(cx - 8.0f, topY + 6.6f)
        }, 0.45f);
        FillVGradN(g, shoe, topY + 5.6f, topY + 19.4f, { C(255, 80, 80, 112), kShoe, C(255, 46, 46, 70), C(255, 32, 32, 52) });
        GraphicsState cs = g.Save();
        g.SetClip(&shoe);
        // 鞋头柔光
        FillBlob(g, cx - 2.4f, topY + 12.2f, 7.6f, 5.4f, C(120, 100, 102, 142), C(0, 100, 102, 142));
        FillEllipseC(g, cx - 3.4f, topY + 10.6f, 3.2f, 1.5f, C(120, 134, 140, 178));
        // 鞋底暗边
        Stroke(g, Open({ PointF(cx - 9.4f, topY + 15.6f), PointF(cx, topY + 18.6f), PointF(cx + 9.4f, topY + 15.2f) }, 0.5f),
               C(130, 18, 18, 34), 1.5f);
        g.Restore(cs);
        Stroke(g, shoe, C(215, 26, 26, 44), 1.25f);
        // 横跨鞋背的搭扣带
        GraphicsPath strap;
        AddClosed(strap, {
            PointF(cx - 9.8f, topY + 9.6f), PointF(cx, topY + 11.8f), PointF(cx + 9.8f, topY + 9.6f),
            PointF(cx + 9.6f, topY + 12.4f), PointF(cx, topY + 14.6f), PointF(cx - 9.6f, topY + 12.4f)
        }, 0.42f);
        FillVGrad(g, strap, topY + 9.4f, topY + 14.8f, C(255, 86, 86, 120), C(255, 48, 48, 74));
        Stroke(g, strap, C(205, 24, 24, 42), 0.9f);
        // 外侧小银扣
        const float bx = cx + (right ? 5.6f : -5.6f), by = topY + 11.6f;
        FillEllipseC(g, bx, by, 1.7f, 1.5f, C(255, 206, 204, 222));
        FillEllipseC(g, bx, by, 0.8f, 0.7f, C(255, 120, 124, 150));
        // 鞋头外侧小蝴蝶结
        const float rx = cx + (right ? -5.0f : 5.0f), ry = topY + 14.2f;
        GraphicsPath b1, b2;
        AddClosed(b1, { PointF(rx - 0.3f, ry - 0.2f), PointF(rx - 3.2f, ry - 2.2f), PointF(rx - 3.9f, ry + 0.6f), PointF(rx - 2.8f, ry + 2.0f), PointF(rx - 0.2f, ry + 0.8f) }, 0.45f);
        AddClosed(b2, { PointF(rx + 0.3f, ry - 0.2f), PointF(rx + 3.2f, ry - 2.2f), PointF(rx + 3.9f, ry + 0.6f), PointF(rx + 2.8f, ry + 2.0f), PointF(rx + 0.2f, ry + 0.8f) }, 0.45f);
        FillSolid(g, b1, C(255, 98, 102, 140)); Stroke(g, b1, C(205, 24, 24, 44), 0.7f);
        FillSolid(g, b2, C(255, 98, 102, 140)); Stroke(g, b2, C(205, 24, 24, 44), 0.7f);
        FillEllipseC(g, rx, ry + 0.2f, 1.0f, 1.0f, C(255, 130, 136, 170));
    }
}

// ================================================================ 4. 裙：白衬裙大荷叶边 + 深板岩蓝钟形裙 + 浅金线饰
inline void DrawPetticoat(Graphics& g) {
    // 沿下摆一圈蓬松圆瓣（23 瓣，量测弧线：左 x≈111、底 y≈285.5、右 x≈250）
    static const int N = 23;
    static const float px[N] = { 123.2f, 119.4f, 118.0f, 119.6f, 124.2f, 130.2f, 137.3f, 144.7f, 152.2f, 159.7f, 167.3f, 174.9f, 182.6f, 190.5f, 198.3f, 206.1f, 213.8f, 221.3f, 228.6f, 235.3f, 240.2f, 243.2f, 244.8f };
    static const float py[N] = { 235.6f, 240.8f, 247.0f, 253.9f, 260.1f, 264.8f, 268.7f, 271.8f, 274.5f, 276.8f, 278.7f, 280.1f, 280.9f, 280.9f, 280.2f, 278.9f, 276.9f, 274.2f, 270.8f, 266.3f, 261.2f, 255.6f, 249.4f };
    auto rad = [](int i) {
        float r = 5.0f + ((i % 2 == 0) ? 0.18f : -0.10f);
        if (i <= 1 || i >= N - 2) r -= 0.85f;           // 两端收小，藏进裙摆侧缘后
        else if (i <= 3 || i >= N - 3) r -= 0.30f;
        return r;
    };
    // 联合区域一次填充（避免逐瓣“串珠”感）
    GraphicsPath uni;
    uni.SetFillMode(FillModeWinding);
    for (int i = 0; i < N; ++i) {
        const float r = rad(i);
        uni.AddEllipse(px[i] - r, py[i] - r, r * 2.0f, r * 2.0f);
    }
    FillVGradN(g, uni, 226.0f, 286.0f, { C(255, 250, 247, 248), C(255, 241, 235, 240), C(255, 227, 221, 231) });
    {
        GraphicsState cs = g.Save();
        g.SetClip(&uni);
        // 靠裙摆内侧整条柔影（压出蓬松体积）
        for (int i = 0; i < N; ++i) {
            const float r = rad(i);
            const float ox = px[i] - 180.0f, oy = py[i] - 238.0f;
            const float d = std::sqrt(ox * ox + oy * oy);
            if (d < 1.0f) continue;
            const float nx = ox / d, ny = oy / d;
            FillBlob(g, px[i] - nx * r * 0.62f, py[i] - ny * r * 0.62f, r * 0.95f, r * 0.70f, C(70, 166, 154, 174), C(0, 166, 154, 174));
        }
        // 外缘受光（很淡）
        for (int i = 0; i < N; ++i) {
            if (i % 2) continue;
            FillEllipseC(g, px[i] - 0.4f, py[i] + 1.2f, 2.6f, 1.4f, C(70, 253, 251, 252));
        }
        g.Restore(cs);
    }
    // 外缘扇贝弧线 + 瓣间折痕
    for (int i = 0; i < N; ++i) {
        const float r = rad(i);
        const float ang = std::atan2(py[i] - 238.0f, px[i] - 180.0f) * 180.0f / kPi;
        Pen pen(C(150, 160, 152, 168), 0.95f);
        pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
        g.DrawArc(&pen, px[i] - r, py[i] - r, r * 2.0f, r * 2.0f, ang - 58.0f, 116.0f);
    }
    for (int i = 0; i + 1 < N; ++i) {
        const float mx = (px[i] + px[i + 1]) * 0.5f, my = (py[i] + py[i + 1]) * 0.5f;
        const float ang = std::atan2(my - 238.0f, mx - 180.0f);
        const float dx = std::cos(ang), dy = std::sin(ang);
        StrokeStraight(g, mx - dx * 1.8f, my - dy * 1.8f, mx + dx * 1.6f, my + dy * 1.6f, C(92, 158, 150, 176), 0.85f);
    }
}

// 裙摆浅金线稿蝴蝶结
inline void DrawRibbonBow(Graphics& g, float cx, float cy, float s, float rot) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.RotateTransform(rot);
    g.ScaleTransform(s, s);
    // 飘带（两条下垂带尾）
    GraphicsPath t1, t2;
    AddClosed(t1, { PointF(-1.4f, 1.0f), PointF(-5.8f, 11.2f), PointF(-2.6f, 12.2f), PointF(0.8f, 2.4f) }, 0.45f);
    AddClosed(t2, { PointF(0.8f, 1.0f), PointF(4.6f, 10.6f), PointF(1.4f, 11.8f), PointF(-0.8f, 2.4f) }, 0.45f);
    FillSolid(g, t1, C(52, 206, 191, 164)); Stroke(g, t1, kGold, 1.15f);
    FillSolid(g, t2, C(52, 206, 191, 164)); Stroke(g, t2, kGold, 1.15f);
    // 两环（细线描边 + 极淡填充）
    GraphicsPath l, r;
    AddClosed(l, { PointF(-1.0f, -0.4f), PointF(-6.2f, -5.4f), PointF(-11.4f, -4.2f), PointF(-12.0f, 1.8f), PointF(-7.4f, 4.8f), PointF(-1.2f, 1.6f) }, 0.45f);
    AddClosed(r, { PointF(1.0f, -0.4f), PointF(6.2f, -5.4f), PointF(11.4f, -4.2f), PointF(12.0f, 1.8f), PointF(7.4f, 4.8f), PointF(1.2f, 1.6f) }, 0.45f);
    FillSolid(g, l, C(56, 210, 196, 170)); Stroke(g, l, kGold, 1.15f);
    FillSolid(g, r, C(56, 210, 196, 170)); Stroke(g, r, kGold, 1.15f);
    // 环内折线
    StrokeStraight(g, -4.2f, -0.4f, -8.2f, -1.8f, kGoldDark, 0.95f);
    StrokeStraight(g, 4.2f, -0.4f, 8.2f, -1.8f, kGoldDark, 0.95f);
    // 结
    GraphicsPath kn;
    AddClosed(kn, { PointF(-2.2f, -2.0f), PointF(0.0f, -2.8f), PointF(2.2f, -2.0f), PointF(2.7f, 0.4f), PointF(2.1f, 2.5f), PointF(0.0f, 3.0f), PointF(-2.1f, 2.5f), PointF(-2.7f, 0.4f) }, 0.5f);
    FillSolid(g, kn, C(72, 214, 200, 174)); Stroke(g, kn, kGold, 1.05f);
    g.Restore(st);
}

inline void DrawSkirt(Graphics& g) {
    GraphicsPath sk;
    AddClosed(sk, {
        PointF(150, 203), PointF(138, 207.5f), PointF(127, 214), PointF(119.5f, 223), PointF(115.8f, 233),
        PointF(114.8f, 243), PointF(117.6f, 251.2f), PointF(123.4f, 257.4f), PointF(130.6f, 262.4f),
        PointF(139, 267), PointF(148.6f, 271.4f), PointF(160, 274.8f), PointF(172, 276.8f), PointF(185, 277.6f),
        PointF(198, 276.8f), PointF(210, 274.2f), PointF(221, 270.4f), PointF(230, 265.4f), PointF(236.6f, 259.4f),
        PointF(240.4f, 251.0f), PointF(240.2f, 241.5f), PointF(236.2f, 232), PointF(228.5f, 222.5f),
        PointF(217, 213.5f), PointF(204, 206.5f), PointF(190, 203.4f), PointF(170, 202.6f)
    }, 0.42f);
    FillVGradN(g, sk, 203.0f, 278.0f, { C(255, 82, 78, 110), C(255, 68, 65, 95), C(255, 56, 54, 81), C(255, 46, 45, 69) });

    GraphicsState cs = g.Save();
    g.SetClip(&sk);
    // 围裙下方的大片投影
    FillBlob(g, 172.0f, 238.0f, 58.0f, 34.0f, C(115, 26, 26, 46), C(0, 26, 26, 46));
    // 底缘暗带
    FillBlob(g, 180.0f, 279.0f, 78.0f, 9.0f, C(84, 22, 22, 40), C(0, 22, 22, 40));
    // 两侧受光面
    FillBlob(g, 123.0f, 246.0f, 16.0f, 24.0f, C(52, 94, 92, 130), C(0, 94, 92, 130));
    FillBlob(g, 234.0f, 242.0f, 18.0f, 28.0f, C(58, 100, 100, 142), C(0, 100, 100, 142));
    // 褶皱暗线（腰 → 摆）
    auto fold = [&](float x0, float y0, float x1, float y1, float w, int a) {
        const float mx = (x0 + x1) * 0.5f + (x1 > 185 ? 4.0f : -4.0f);
        Stroke(g, Open({ PointF(x0, y0), PointF(mx, (y0 + y1) * 0.5f), PointF(x1, y1) }, 0.5f), C(a, 24, 22, 44), w);
    };
    fold(142, 214, 126, 258, 2.6f, 70);
    fold(158, 211, 148, 270, 2.8f, 64);
    fold(196, 213, 203, 268, 2.8f, 60);
    fold(216, 214, 232, 256, 2.6f, 66);
    fold(230, 218, 244, 244, 2.4f, 56);
    // 褶皱受光脊
    Stroke(g, Open({ PointF(160, 216), PointF(154, 248), PointF(153, 268) }, 0.5f), C(42, 104, 100, 144), 2.2f);
    Stroke(g, Open({ PointF(198, 216), PointF(201, 244), PointF(204, 262) }, 0.5f), C(42, 100, 98, 140), 2.2f);
    Stroke(g, Open({ PointF(232, 222), PointF(240, 238), PointF(243, 250) }, 0.5f), C(50, 118, 114, 158), 2.4f);
    // 左侧边缘反光
    Stroke(g, Open({ PointF(119.5f, 236), PointF(116.2f, 246), PointF(119.4f, 255.4f), PointF(127, 261.4f) }, 0.5f), C(92, 84, 96, 134), 2.0f);
    // 裙摆上沿浅金细滚边
    Stroke(g, Open({ PointF(119, 259), PointF(139, 266.8f), PointF(160, 272.6f), PointF(184, 275.0f), PointF(207, 272.2f),
                     PointF(226, 264.6f), PointF(238, 255.6f) }, 0.5f), C(60, 164, 154, 172), 1.2f);
    g.Restore(cs);
    Stroke(g, sk, kDressLine, 1.55f);

    // 裙摆浅金饰（线稿风蝴蝶结 + 星星）
    DrawRibbonBow(g, 120.6f, 235.0f, 0.78f, -10.0f);
    DrawRibbonBow(g, 209.6f, 259.4f, 0.84f, 8.0f);
    Star4(g, 228.4f, 246.2f, 4.2f, kGold, 6.0f);
    Star4(g, 242.6f, 238.8f, 2.6f, kGold, 14.0f);
    Star4(g, 195.6f, 262.4f, 2.6f, kGold, 0.0f);
    Star4(g, 115.6f, 251.4f, 3.0f, kGold, 10.0f);
    Star4(g, 140.0f, 220.6f, 2.2f, kGoldHi, 0.0f);
}

// ================================================================ 5. 围裙（暖白兜形 + 大荷叶圆瓣 + 小鲸鱼刺绣）
// ================================================================ 5. 围裙（暖白兜形 + 大荷叶圆瓣 + 小鲸鱼刺绣）
inline void DrawWhaleMark(Graphics& g, float cx, float cy, float s) {
    GraphicsState st = g.Save();
    g.TranslateTransform(cx, cy);
    g.ScaleTransform(s, s);
    // 鲸身（头朝左）
    GraphicsPath body;
    AddClosed(body, {
        PointF(-12.4f, 1.0f), PointF(-11.2f, -3.4f), PointF(-6.6f, -6.2f), PointF(0.4f, -6.4f),
        PointF(6.0f, -4.6f), PointF(9.6f, -1.4f), PointF(10.4f, 2.2f), PointF(7.2f, 5.0f),
        PointF(1.0f, 6.2f), PointF(-5.8f, 5.4f), PointF(-10.8f, 3.4f)
    }, 0.45f);
    FillSolid(g, body, kWhaleInk);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&body);
        // 白色肚皮弧（下缘）
        GraphicsPath bel;
        AddClosed(bel, { PointF(-9.6f, 2.8f), PointF(-4.0f, 4.0f), PointF(3.0f, 4.0f), PointF(8.2f, 2.6f),
                         PointF(10.0f, 6.0f), PointF(0.0f, 8.0f), PointF(-10.0f, 6.0f) }, 0.45f);
        FillSolid(g, bel, C(255, 242, 238, 240));
        g.Restore(cs);
    }
    // 尾柄与尾鳍（右上扬）
    GraphicsPath fluke;
    AddClosed(fluke, {
        PointF(8.2f, 1.8f), PointF(11.0f, -0.8f), PointF(13.2f, -5.2f), PointF(15.2f, -6.6f), PointF(15.4f, -4.2f),
        PointF(14.2f, -1.4f), PointF(16.4f, -1.0f), PointF(15.8f, 1.6f), PointF(13.0f, 2.6f), PointF(10.2f, 3.2f)
    }, 0.45f);
    FillSolid(g, fluke, kWhaleInk);
    // 眼睛小白点
    FillEllipseC(g, -8.0f, -1.4f, 1.0f, 1.0f, C(240, 240, 244, 248));
    // 头顶喷水（三笔小水花 + 水珠）
    Stroke(g, Open({ PointF(-2.6f, -7.2f), PointF(-3.0f, -9.0f), PointF(-4.2f, -10.2f) }, 0.5f), C(220, 104, 122, 158), 1.0f);
    Stroke(g, Open({ PointF(-0.8f, -7.4f), PointF(-0.6f, -10.4f) }, 0.5f), C(220, 104, 122, 158), 1.0f);
    Stroke(g, Open({ PointF(1.0f, -7.2f), PointF(1.6f, -9.0f), PointF(2.8f, -10.0f) }, 0.5f), C(220, 104, 122, 158), 1.0f);
    FillEllipseC(g, -4.4f, -10.9f, 0.7f, 0.7f, C(220, 104, 122, 158));
    FillEllipseC(g, 0.0f, -11.2f, 0.7f, 0.7f, C(220, 104, 122, 158));
    FillEllipseC(g, 3.2f, -10.7f, 0.7f, 0.7f, C(220, 104, 122, 158));
    g.Restore(st);
}

inline void DrawApron(Graphics& g) {
    // 1) 外圈大荷叶圆瓣（26 瓣，沿参考兜形外缘：x134.3..207.2、y208..263；
    //    联合区域一次填充 + 只描朝外弧线，得到连续蓬松荷叶边而非“串珠”）
    {
        static const int N = 26;
        static const float ax[N] = { 153.0f, 146.3f, 141.6f, 138.7f, 137.4f, 137.7f, 139.8f, 144.0f, 150.2f, 157.2f, 164.6f, 172.1f, 179.7f, 187.1f, 194.1f, 200.0f, 204.3f, 206.4f, 206.7f, 205.1f, 201.3f, 195.5f, 188.5f, 181.1f, 173.6f, 166.0f };
        static const float ay[N] = { 208.4f, 211.9f, 217.8f, 224.7f, 232.2f, 239.7f, 247.0f, 253.2f, 257.6f, 260.3f, 261.9f, 262.5f, 262.2f, 260.7f, 257.8f, 253.1f, 246.9f, 239.7f, 232.1f, 224.8f, 218.2f, 213.4f, 210.5f, 209.0f, 208.3f, 208.0f };
        auto rad = [](int i) { return 4.45f + ((i % 2 == 0) ? 0.16f : -0.10f); };
        GraphicsPath uni;
        uni.SetFillMode(FillModeWinding);
        for (int i = 0; i < N; ++i) {
            const float r = rad(i);
            uni.AddEllipse(ax[i] - r, ay[i] - r, r * 2.0f, r * 2.0f);
        }
        FillVGradN(g, uni, 204.0f, 266.0f, { C(255, 251, 246, 248), C(255, 240, 234, 239), C(255, 225, 218, 229) });
        {
            GraphicsState cs = g.Save();
            g.SetClip(&uni);
            // 靠主面内侧整圈柔影（压出荷叶立体感）
            for (int i = 0; i < N; ++i) {
                const float r = rad(i);
                const float ox = ax[i] - 173.0f, oy = ay[i] - 236.0f;
                const float d = std::sqrt(ox * ox + oy * oy);
                if (d < 1.0f) continue;
                const float nx = ox / d, ny = oy / d;
                FillBlob(g, ax[i] - nx * r * 0.64f, ay[i] - ny * r * 0.64f, r * 0.95f, r * 0.70f, C(70, 166, 154, 176), C(0, 166, 154, 176));
            }
            // 外缘受光（很淡）
            for (int i = 0; i < N; ++i) {
                if (i % 2) continue;
                FillEllipseC(g, ax[i] - 0.3f, ay[i] + 0.9f, 2.2f, 1.25f, C(70, 253, 251, 252));
            }
            g.Restore(cs);
        }
        // 外缘扇贝弧线 + 瓣间折痕
        for (int i = 0; i < N; ++i) {
            const float r = rad(i);
            const float ang = std::atan2(ay[i] - 236.0f, ax[i] - 173.0f) * 180.0f / kPi;
            Pen pen(C(152, 160, 152, 168), 0.95f);
            pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
            g.DrawArc(&pen, ax[i] - r, ay[i] - r, r * 2.0f, r * 2.0f, ang - 56.0f, 112.0f);
        }
        for (int i = 0; i + 1 < N; ++i) {
            const float mx = (ax[i] + ax[i + 1]) * 0.5f, my = (ay[i] + ay[i + 1]) * 0.5f;
            const float ang = std::atan2(my - 236.0f, mx - 173.0f);
            const float dx = std::cos(ang), dy = std::sin(ang);
            StrokeStraight(g, mx - dx * 1.6f, my - dy * 1.6f, mx + dx * 1.5f, my + dy * 1.5f, C(92, 158, 150, 174), 0.85f);
        }
    }
    // 2) 主面（圆底兜形 x139.4..203.8, y210.2..262）
    GraphicsPath ap;
    AddClosed(ap, {
        PointF(157.0f, 211.0f), PointF(149.6f, 215.4f), PointF(144.2f, 222.0f), PointF(141.0f, 229.4f), PointF(139.6f, 237.0f),
        PointF(140.0f, 244.0f), PointF(142.0f, 250.0f), PointF(145.6f, 255.0f), PointF(150.8f, 258.6f), PointF(157.2f, 260.8f),
        PointF(164.2f, 261.8f), PointF(171.6f, 262.0f), PointF(179.0f, 261.4f), PointF(186.0f, 259.6f), PointF(192.0f, 256.6f),
        PointF(197.0f, 252.4f), PointF(200.8f, 247.0f), PointF(203.0f, 240.6f), PointF(203.8f, 234.0f), PointF(203.0f, 227.4f),
        PointF(200.8f, 221.4f), PointF(197.4f, 216.4f), PointF(192.4f, 212.6f), PointF(186.0f, 210.6f), PointF(178.0f, 210.2f),
        PointF(168.0f, 210.2f)
    }, 0.45f);
    FillVGradN(g, ap, 210.0f, 262.0f, { C(255, 247, 242, 244), C(255, 237, 231, 234), C(255, 222, 215, 226) });
    GraphicsState cs = g.Save();
    g.SetClip(&ap);
    // 右侧与底部柔影
    FillBlob(g, 203.4f, 242.0f, 19.0f, 26.0f, C(92, 160, 150, 176), C(0, 150, 142, 170));
    FillBlob(g, 174.0f, 264.0f, 38.0f, 9.0f, C(84, 162, 152, 180), C(0, 152, 144, 174));
    // 左缘亮面
    FillBlob(g, 148.0f, 228.0f, 9.0f, 17.0f, C(115, 251, 247, 249), C(0, 247, 243, 247));
    // 柔和垂坠褶皱
    Stroke(g, Open({ PointF(158, 216), PointF(160, 230), PointF(159, 246) }, 0.5f), C(44, 160, 150, 172), 2.0f);
    Stroke(g, Open({ PointF(190, 215), PointF(191, 228), PointF(190, 240) }, 0.5f), C(34, 162, 152, 174), 1.8f);
    Stroke(g, Open({ PointF(197, 219), PointF(199, 230), PointF(198, 242) }, 0.5f), C(48, 158, 148, 170), 1.8f);
    g.Restore(cs);
    Stroke(g, ap, C(168, 144, 134, 160), 0.95f);

    // 3) 小鲸鱼刺绣（带一点刺绣投影；量测：x168.5..191, y231..247，中心 (179.4,241.2)）
    FillBlob(g, 180.0f, 247.6f, 13.5f, 2.8f, C(52, 152, 142, 166), C(0, 152, 142, 166));
    DrawWhaleMark(g, 179.2f, 241.2f, 0.80f);
}

// ================================================================ 6. 上身：白衬衫（荷叶门襟+小扣）+ 深蓝肩带 + 高腰束带
inline void DrawBodice(Graphics& g) {
    // 1) 深蓝肩带（左右各一条，白衬衫两侧）
    {
        GraphicsPath stL, stR;
        AddClosed(stL, { PointF(150.5f, 178), PointF(161.0f, 177.0f), PointF(161.6f, 190), PointF(161.4f, 204.5f), PointF(151.6f, 204.5f), PointF(150.8f, 190) }, 0.35f);
        AddClosed(stR, { PointF(188.0f, 178), PointF(197.5f, 177.5f), PointF(198.4f, 190), PointF(198.2f, 204.5f), PointF(187.8f, 204.5f), PointF(187.6f, 190) }, 0.35f);
        FillVGradN(g, stL, 177.0f, 205.0f, { C(255, 82, 78, 110), C(255, 66, 64, 94), C(255, 54, 52, 80) });
        FillVGradN(g, stR, 177.0f, 205.0f, { C(255, 82, 78, 110), C(255, 66, 64, 94), C(255, 54, 52, 80) });
        Stroke(g, stL, kDressLine, 1.15f);
        Stroke(g, stR, kDressLine, 1.15f);
        Stroke(g, Open({ PointF(153.0f, 182), PointF(153.4f, 200) }, 0.5f), C(70, 104, 100, 142), 1.4f);
        Stroke(g, Open({ PointF(195.2f, 182), PointF(195.0f, 200) }, 0.5f), C(70, 104, 100, 142), 1.4f);
    }
    // 2) 白衬衫前襟（中央 + 两侧竖向荷叶小瓣 + 门襟小扣）
    {
        GraphicsPath sh;
        AddClosed(sh, { PointF(160.6f, 178.5f), PointF(187.8f, 178.5f), PointF(188.2f, 190), PointF(188.0f, 205.0f), PointF(161.0f, 205.0f), PointF(160.6f, 190) }, 0.3f);
        FillVGradN(g, sh, 178.0f, 205.5f, { C(255, 242, 236, 242), C(255, 233, 226, 234), C(255, 216, 208, 222) });
        GraphicsState cs = g.Save();
        g.SetClip(&sh);
        FillBlob(g, 176.0f, 207.5f, 26.0f, 7.0f, C(110, 150, 140, 164), C(0, 150, 140, 164));
        // 竖向荷叶小瓣（门襟两侧，上下相叠成褶边）
        for (int i = 0; i < 8; ++i) {
            const float y = 182.2f + i * 2.75f;
            GraphicsPath fl, fr;
            fl.AddEllipse(166.2f - 1.75f, y - 1.75f, 3.5f, 3.5f);
            fr.AddEllipse(177.7f - 1.75f, y - 1.75f, 3.5f, 3.5f);
            FillSolid(g, fl, C(255, 247, 242, 246)); Stroke(g, fl, C(176, 158, 152, 178), 0.7f);
            FillSolid(g, fr, C(255, 247, 242, 246)); Stroke(g, fr, C(176, 158, 152, 178), 0.7f);
        }
        // 中央门襟亮面
        GraphicsPath pl;
        pl.AddRectangle(RectF(168.8f, 179.0f, 6.6f, 26.0f));
        FillSolid(g, pl, C(255, 246, 241, 245));
        StrokeStraight(g, 168.8f, 180.0f, 168.8f, 203.0f, C(160, 148, 140, 172), 0.8f);
        StrokeStraight(g, 175.4f, 180.0f, 175.4f, 203.0f, C(160, 148, 140, 172), 0.8f);
        g.Restore(cs);
        Stroke(g, sh, C(160, 134, 128, 158), 1.0f);
        // 门襟深蓝小扣
        DrawCircle(g, 172.1f, 187.4f, 1.65f, C(255, 68, 64, 96), C(220, 28, 26, 46), 0.6f);
        DrawCircle(g, 172.1f, 194.2f, 1.65f, C(255, 68, 64, 96), C(220, 28, 26, 46), 0.6f);
        FillEllipseC(g, 171.7f, 186.9f, 0.5f, 0.5f, C(160, 130, 134, 168));
        FillEllipseC(g, 171.7f, 193.7f, 0.5f, 0.5f, C(160, 130, 134, 168));
    }
    // 3) 高腰束带（深蓝宽带 + 2×2 浅色小扣）
    {
        GraphicsPath wb;
        AddClosed(wb, {
            PointF(151.0f, 203.6f), PointF(170.0f, 203.0f), PointF(199.0f, 203.6f), PointF(199.4f, 208.4f),
            PointF(197.6f, 212.6f), PointF(175.0f, 213.4f), PointF(153.4f, 212.6f), PointF(150.8f, 208.2f)
        }, 0.42f);
        FillVGradN(g, wb, 203.0f, 213.6f, { C(255, 82, 78, 110), C(255, 66, 64, 94), C(255, 48, 46, 72) });
        GraphicsState cs = g.Save();
        g.SetClip(&wb);
        Stroke(g, Open({ PointF(152, 205.0f), PointF(174, 204.4f), PointF(198, 205.0f) }, 0.5f), C(120, 112, 108, 152), 1.7f);
        FillBlob(g, 175.0f, 214.0f, 30.0f, 3.6f, C(90, 26, 24, 44), C(0, 26, 24, 44));
        g.Restore(cs);
        Stroke(g, wb, kDressLine, 1.3f);
        DrawCircle(g, 165.0f, 206.6f, 1.25f, C(255, 214, 206, 222), C(150, 112, 106, 140), 0.55f);
        DrawCircle(g, 165.0f, 210.0f, 1.25f, C(255, 214, 206, 222), C(150, 112, 106, 140), 0.55f);
        DrawCircle(g, 181.2f, 206.6f, 1.25f, C(255, 214, 206, 222), C(150, 112, 106, 140), 0.55f);
        DrawCircle(g, 181.2f, 210.0f, 1.25f, C(255, 214, 206, 222), C(150, 112, 106, 140), 0.55f);
    }
}

// ================================================================ 7. 手臂：深蓝泡袖 + 白袖口环 + 握拳小手举在胸前
inline void DrawFist(Graphics& g, float cx, float cy, float r) {
    GraphicsPath f;
    f.AddEllipse(cx - r, cy - r * 0.98f, r * 2.0f, r * 1.96f);
    FillVGradN(g, f, cy - r, cy + r, { C(255, 253, 237, 227), C(255, 247, 218, 206), C(255, 230, 185, 174) });
    GraphicsState cs = g.Save();
    g.SetClip(&f);
    // 左上受光
    FillBlob(g, cx - r * 0.28f, cy - r * 0.34f, r * 0.70f, r * 0.60f, C(190, 255, 248, 239), C(0, 255, 248, 239));
    // 右下阴影
    FillBlob(g, cx + r * 0.42f, cy + r * 0.52f, r * 0.85f, r * 0.62f, C(118, 214, 160, 152), C(0, 214, 160, 152));
    // 手指分缝（两笔柔和压痕）
    Stroke(g, Open({ PointF(cx - r * 0.28f, cy + r * 0.16f), PointF(cx - r * 0.22f, cy + r * 0.42f), PointF(cx - r * 0.10f, cy + r * 0.62f) }, 0.5f), C(140, 188, 126, 120), 1.0f);
    Stroke(g, Open({ PointF(cx + r * 0.12f, cy + r * 0.18f), PointF(cx + r * 0.16f, cy + r * 0.42f), PointF(cx + r * 0.24f, cy + r * 0.60f) }, 0.5f), C(140, 188, 126, 120), 1.0f);
    g.Restore(cs);
    Stroke(g, f, C(182, 148, 114, 116), 1.0f);
}

inline void DrawArms(Graphics& g, const Pose& p, float arm) {
    const float dy = -arm * 3.2f;
    const float rot = arm * 4.0f;
    (void)p;
    // ---- 左臂（画面左，稍高） ----
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(145.6f, 194.0f + dy);
        g.RotateTransform(-rot);
        g.TranslateTransform(-145.6f, -194.0f);
        // 深蓝泡袖
        GraphicsPath sl;
        AddClosed(sl, {
            PointF(150.5f, 184.6f), PointF(143.0f, 183.2f), PointF(135.2f, 185.6f), PointF(129.8f, 191.2f),
            PointF(129.4f, 197.6f), PointF(133.4f, 203.0f), PointF(140.2f, 205.4f), PointF(147.2f, 204.4f),
            PointF(152.0f, 199.4f), PointF(153.2f, 191.6f)
        }, 0.5f);
        FillVGradN(g, sl, 183.0f, 206.0f, { C(255, 82, 78, 110), C(255, 66, 64, 94), C(255, 50, 48, 74) });
        GraphicsState cs = g.Save();
        g.SetClip(&sl);
        FillBlob(g, 136.6f, 189.4f, 8.0f, 6.6f, C(105, 116, 122, 170), C(0, 116, 122, 170));
        FillBlob(g, 146.0f, 205.0f, 14.0f, 6.0f, C(96, 26, 24, 46), C(0, 26, 24, 46));
        g.Restore(cs);
        Stroke(g, sl, kDressLine, 1.35f);
        // 白袖口环（只露出拳头外侧的一圈柔白边）
        GraphicsPath cf;
        cf.AddEllipse(142.9f - 8.9f, 193.5f - 8.9f, 17.8f, 17.8f);
        FillVGradN(g, cf, 184.6f, 202.4f, { C(255, 244, 238, 243), C(255, 228, 220, 230), C(255, 200, 191, 214) });
        Stroke(g, cf, C(168, 146, 138, 166), 0.95f);
        // 握拳
        DrawFist(g, 145.4f, 194.0f, 8.2f);
        g.Restore(st);
    }
    // ---- 右臂（画面右，稍低） ----
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(206.6f, 205.6f + dy);
        g.RotateTransform(rot);
        g.TranslateTransform(-206.6f, -205.6f);
        GraphicsPath sr;
        AddClosed(sr, {
            PointF(203.0f, 196.2f), PointF(210.6f, 195.0f), PointF(218.2f, 197.6f), PointF(223.4f, 203.2f),
            PointF(223.8f, 209.8f), PointF(219.8f, 215.2f), PointF(213.0f, 217.6f), PointF(206.0f, 216.6f),
            PointF(201.2f, 211.6f), PointF(200.2f, 203.8f)
        }, 0.5f);
        FillVGradN(g, sr, 195.0f, 218.0f, { C(255, 82, 78, 110), C(255, 66, 64, 94), C(255, 50, 48, 74) });
        GraphicsState cs = g.Save();
        g.SetClip(&sr);
        FillBlob(g, 216.6f, 201.6f, 8.0f, 6.8f, C(100, 116, 122, 170), C(0, 116, 122, 170));
        FillBlob(g, 207.0f, 217.2f, 15.0f, 6.0f, C(96, 26, 24, 46), C(0, 26, 24, 46));
        g.Restore(cs);
        Stroke(g, sr, kDressLine, 1.35f);
        GraphicsPath cf;
        cf.AddEllipse(209.5f - 8.9f, 205.1f - 8.9f, 17.8f, 17.8f);
        FillVGradN(g, cf, 196.2f, 214.0f, { C(255, 244, 238, 243), C(255, 228, 220, 230), C(255, 200, 191, 214) });
        Stroke(g, cf, C(168, 146, 138, 166), 0.95f);
        DrawFist(g, 206.4f, 205.8f, 8.2f);
        g.Restore(st);
    }
}

// ================================================================ 8. 领口：白色圆翻领 + 深蓝领结 + 青色菱形宝石
inline void DrawCollar(Graphics& g) {
    // 1) 白翻领（圆瓣，左右各一）
    GraphicsPath cL, cR;
    AddClosed(cL, {
        PointF(172.6f, 169.6f), PointF(165.4f, 168.6f), PointF(159.0f, 169.6f), PointF(154.4f, 173.4f), PointF(153.8f, 178.2f),
        PointF(156.4f, 182.0f), PointF(161.6f, 183.0f), PointF(167.2f, 181.6f), PointF(171.8f, 178.6f), PointF(174.0f, 174.4f)
    }, 0.45f);
    AddClosed(cR, {
        PointF(175.2f, 169.6f), PointF(182.4f, 168.6f), PointF(188.8f, 169.6f), PointF(193.4f, 173.4f), PointF(194.0f, 178.2f),
        PointF(191.4f, 182.0f), PointF(186.2f, 183.0f), PointF(180.6f, 181.6f), PointF(176.0f, 178.6f), PointF(173.8f, 174.4f)
    }, 0.45f);
    FillVGrad(g, cL, 168.0f, 184.0f, C(255, 248, 243, 246), C(255, 222, 214, 226));
    FillVGrad(g, cR, 168.0f, 184.0f, C(255, 248, 243, 246), C(255, 222, 214, 226));
    Stroke(g, cL, C(160, 138, 132, 162), 1.0f);
    Stroke(g, cR, C(160, 138, 132, 162), 1.0f);
    Stroke(g, Open({ PointF(161.0f, 172.0f), PointF(158.2f, 177.4f), PointF(160.6f, 181.4f) }, 0.5f), C(140, 168, 160, 180), 0.9f);
    Stroke(g, Open({ PointF(186.4f, 172.0f), PointF(189.2f, 177.4f), PointF(186.8f, 181.4f) }, 0.5f), C(140, 168, 160, 180), 0.9f);
    // 肩部小荷叶边（领口两侧，贴着肩带顶端的白褶）
    {
        const float fx[6] = { 154.8f, 152.2f, 150.6f, 189.2f, 191.8f, 193.4f };
        const float fy[6] = { 179.8f, 182.8f, 185.8f, 179.8f, 182.8f, 185.8f };
        for (int i = 0; i < 6; ++i) {
            GraphicsPath fr;
            fr.AddEllipse(fx[i] - 2.4f, fy[i] - 2.4f, 4.8f, 4.8f);
            FillVGrad(g, fr, fy[i] - 2.4f, fy[i] + 2.4f, C(255, 246, 241, 245), C(255, 222, 214, 227));
            Pen pen(C(168, 150, 144, 172), 0.85f);
            g.DrawArc(&pen, fx[i] - 2.4f, fy[i] - 2.4f, 4.8f, 4.8f, 60.0f, 230.0f);
        }
    }
    // 2) 深蓝领结（飘带 + 两翼 + 结 + 菱形宝石）
    GraphicsPath tL, tR;
    AddClosed(tL, { PointF(172.6f, 179.0f), PointF(166.8f, 190.2f), PointF(170.4f, 191.6f), PointF(175.2f, 181.4f) }, 0.45f);
    AddClosed(tR, { PointF(178.2f, 179.0f), PointF(183.6f, 190.2f), PointF(180.2f, 191.6f), PointF(175.6f, 181.4f) }, 0.45f);
    FillSolid(g, tL, C(255, 48, 46, 72)); Stroke(g, tL, C(225, 26, 24, 42), 1.0f);
    FillSolid(g, tR, C(255, 48, 46, 72)); Stroke(g, tR, C(225, 26, 24, 42), 1.0f);
    GraphicsPath wL, wR, kn;
    AddClosed(wL, {
        PointF(172.8f, 173.4f), PointF(168.6f, 169.6f), PointF(163.0f, 169.4f), PointF(160.2f, 173.6f), PointF(160.6f, 179.2f),
        PointF(164.2f, 183.4f), PointF(169.4f, 183.0f), PointF(173.4f, 179.2f)
    }, 0.46f);
    AddClosed(wR, {
        PointF(178.0f, 173.4f), PointF(182.2f, 169.6f), PointF(187.8f, 169.4f), PointF(190.6f, 173.6f), PointF(190.2f, 179.2f),
        PointF(186.6f, 183.4f), PointF(181.4f, 183.0f), PointF(177.4f, 179.2f)
    }, 0.46f);
    FillVGradN(g, wL, 169.0f, 184.0f, { C(255, 86, 82, 114), C(255, 62, 60, 88), C(255, 46, 44, 70) });
    FillVGradN(g, wR, 169.0f, 184.0f, { C(255, 86, 82, 114), C(255, 62, 60, 88), C(255, 46, 44, 70) });
    Stroke(g, wL, C(225, 24, 22, 40), 1.15f);
    Stroke(g, wR, C(225, 24, 22, 40), 1.15f);
    Stroke(g, Open({ PointF(171.0f, 174.6f), PointF(166.0f, 173.2f), PointF(162.6f, 175.2f) }, 0.5f), C(92, 76, 82, 122), 1.15f);
    Stroke(g, Open({ PointF(179.8f, 174.6f), PointF(184.8f, 173.2f), PointF(188.2f, 175.2f) }, 0.5f), C(92, 76, 82, 122), 1.15f);
    Stroke(g, Open({ PointF(168.6f, 170.6f), PointF(163.6f, 171.2f) }, 0.5f), C(110, 120, 146, 176), 1.3f);
    Stroke(g, Open({ PointF(182.2f, 170.6f), PointF(187.2f, 171.2f) }, 0.5f), C(110, 120, 146, 176), 1.3f);
    // 结
    AddClosed(kn, {
        PointF(173.0f, 171.8f), PointF(175.6f, 171.2f), PointF(178.2f, 171.8f), PointF(179.4f, 175.6f),
        PointF(178.0f, 179.6f), PointF(175.6f, 180.4f), PointF(173.2f, 179.6f), PointF(171.8f, 175.6f)
    }, 0.5f);
    FillSolid(g, kn, C(255, 64, 60, 92));
    Stroke(g, kn, C(225, 24, 22, 40), 1.1f);
    // 菱形宝石
    GraphicsPath gem;
    gem.AddPolygon((const PointF[]) { PointF(175.6f, 172.0f), PointF(178.4f, 175.6f), PointF(175.6f, 179.2f), PointF(172.8f, 175.6f) }, 4);
    FillSolid(g, gem, C(255, 134, 174, 192));
    Stroke(g, gem, C(235, 44, 64, 90), 0.8f);
    FillEllipseC(g, 174.8f, 174.7f, 0.8f, 0.8f, C(225, 220, 244, 246));
}

// ================================================================ 9. 鲸鳍耳（深藏青鳍面 + 浅灰紫腹面带，量测自参考）
inline void DrawFins(Graphics& g, float wig) {
    // 左鳍（画面左，小鳍片斜向左下：深色鳍面 x92.5..113.5 y130..143 + 腹面带 y141..148）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(112.0f, 138.0f);
        g.RotateTransform(wig * 5.0f);
        g.TranslateTransform(-112.0f, -138.0f);
        // 腹面带（在下层，被深色鳍面压住上缘）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(93.4f, 141.4f), PointF(94.6f, 143.6f), PointF(97.4f, 145.4f), PointF(101.4f, 146.8f),
            PointF(106.0f, 147.8f), PointF(110.4f, 148.0f), PointF(113.4f, 147.4f), PointF(114.6f, 145.6f),
            PointF(114.6f, 142.4f), PointF(108.0f, 142.2f), PointF(101.0f, 142.2f), PointF(96.4f, 141.8f)
        }, 0.42f);
        FillVGradN(g, belly, 141.5f, 148.2f, { C(255, 176, 175, 201), C(255, 158, 158, 188), C(255, 130, 130, 164) });
        // 腹面波浪折痕
        Stroke(g, Open({ PointF(99.6f, 143.0f), PointF(100.0f, 146.2f) }, 0.5f), C(120, 104, 110, 146), 0.9f);
        Stroke(g, Open({ PointF(104.6f, 143.2f), PointF(104.8f, 147.0f) }, 0.5f), C(120, 104, 110, 146), 0.9f);
        Stroke(g, Open({ PointF(109.6f, 143.4f), PointF(109.8f, 147.2f) }, 0.5f), C(120, 104, 110, 146), 0.9f);
        Stroke(g, belly, kFinLine, 1.25f);
        // 深色鳍面（鲨鱼鳍：向右上接头发，向左下收尖）
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(115.0f, 128.0f), PointF(109.6f, 127.6f), PointF(105.0f, 129.4f), PointF(100.4f, 132.0f),
            PointF(96.2f, 135.0f), PointF(93.2f, 137.8f), PointF(92.4f, 139.8f), PointF(93.8f, 141.0f),
            PointF(97.4f, 142.0f), PointF(102.6f, 142.9f), PointF(108.2f, 143.5f), PointF(115.0f, 143.6f)
        }, 0.42f);
        FillVGradN(g, fin, 127.5f, 143.8f, { C(255, 96, 102, 138), C(255, 76, 82, 118), C(255, 56, 62, 98) });
        {
            GraphicsState cs = g.Save();
            g.SetClip(&fin);
            Stroke(g, Open({ PointF(112.0f, 129.4f), PointF(104.6f, 131.6f), PointF(98.0f, 136.0f), PointF(94.0f, 139.8f) }, 0.5f),
                   C(130, 122, 130, 164), 1.6f);
            FillBlob(g, 101.0f, 140.0f, 7.0f, 2.2f, C(110, 38, 44, 80), C(0, 38, 44, 80));
            g.Restore(cs);
        }
        Stroke(g, fin, kFinLine, 1.35f);
        g.Restore(st);
    }
    // 右鳍（画面右，大鲨鱼鳍：鳍面从蝴蝶结后伸出，向右下收尖 (297.4,143)，腹面带沿下缘斜垂）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(250.0f, 114.0f);
        g.RotateTransform(-wig * 5.0f);
        g.TranslateTransform(-250.0f, -114.0f);
        // 深色鳍面
        GraphicsPath fin;
        AddClosed(fin, {
            PointF(244.0f, 103.0f), PointF(252.0f, 103.4f), PointF(259.0f, 107.2f), PointF(267.0f, 112.2f),
            PointF(275.6f, 119.0f), PointF(284.2f, 126.6f), PointF(291.6f, 133.6f), PointF(297.4f, 140.4f),
            PointF(297.6f, 142.8f), PointF(294.6f, 144.0f), PointF(288.0f, 144.4f), PointF(279.0f, 144.0f),
            PointF(270.0f, 142.8f), PointF(261.0f, 140.6f), PointF(252.0f, 137.0f), PointF(245.0f, 131.6f),
            PointF(240.6f, 124.0f), PointF(240.2f, 113.0f)
        }, 0.42f);
        FillVGradN(g, fin, 102.0f, 144.0f, { C(255, 88, 94, 130), C(255, 70, 76, 112), C(255, 58, 64, 100) });
        {
            GraphicsState cs = g.Save();
            g.SetClip(&fin);
            // 上缘受光
            Stroke(g, Open({ PointF(254.0f, 105.6f), PointF(266.0f, 111.6f), PointF(277.6f, 120.0f), PointF(288.0f, 129.4f), PointF(296.0f, 139.0f) }, 0.5f),
                   C(135, 122, 128, 164), 2.0f);
            // 中部柔光
            FillBlob(g, 266.0f, 122.0f, 12.0f, 5.0f, C(56, 100, 106, 148), C(0, 100, 106, 148));
            // 下缘暗部
            FillBlob(g, 270.0f, 141.0f, 20.0f, 4.0f, C(120, 38, 42, 78), C(0, 38, 42, 78));
            g.Restore(cs);
        }
        Stroke(g, fin, kFinLine, 1.45f);
        // 浅灰紫腹面带（沿鳍下缘斜垂的扇贝边长带）
        GraphicsPath belly;
        AddClosed(belly, {
            PointF(244.4f, 120.4f), PointF(250.0f, 123.4f), PointF(259.6f, 127.4f), PointF(268.6f, 132.2f),
            PointF(278.0f, 137.0f), PointF(286.6f, 141.2f), PointF(292.6f, 144.0f), PointF(295.4f, 145.2f),
            PointF(296.8f, 144.4f), PointF(295.0f, 145.8f), PointF(289.6f, 146.4f), PointF(283.0f, 146.0f),
            PointF(276.6f, 145.2f), PointF(270.6f, 143.8f), PointF(264.6f, 142.6f), PointF(258.4f, 140.4f),
            PointF(252.8f, 137.4f), PointF(247.8f, 132.4f), PointF(243.8f, 126.6f), PointF(243.4f, 122.8f)
        }, 0.42f);
        FillVGradN(g, belly, 122.0f, 146.6f, { C(255, 186, 184, 210), C(255, 162, 162, 190), C(255, 130, 130, 164) });
        {
            GraphicsState cs = g.Save();
            g.SetClip(&belly);
            // 腹面受光（上沿亮边）
            Stroke(g, Open({ PointF(247.0f, 123.4f), PointF(258.0f, 128.4f), PointF(270.0f, 134.4f), PointF(282.0f, 140.4f), PointF(292.0f, 144.6f) }, 0.5f),
                   C(150, 206, 204, 228), 1.6f);
            // 波浪折痕（扇贝分瓣）
            Stroke(g, Open({ PointF(254.6f, 130.4f), PointF(255.6f, 138.6f) }, 0.5f), C(140, 112, 114, 150), 1.0f);
            Stroke(g, Open({ PointF(263.6f, 135.0f), PointF(264.2f, 142.4f) }, 0.5f), C(140, 112, 114, 150), 1.0f);
            Stroke(g, Open({ PointF(272.6f, 139.2f), PointF(273.2f, 145.0f) }, 0.5f), C(140, 112, 114, 150), 1.0f);
            Stroke(g, Open({ PointF(281.6f, 142.4f), PointF(282.0f, 146.0f) }, 0.5f), C(140, 112, 114, 150), 1.0f);
            Stroke(g, Open({ PointF(289.6f, 144.2f), PointF(289.8f, 146.2f) }, 0.5f), C(140, 112, 114, 150), 0.95f);
            g.Restore(cs);
        }
        Stroke(g, belly, kFinLine, 1.3f);
        g.Restore(st);
    }
}

// ================================================================ 10. 眼睛（大圆眼：虹膜几乎填满眼眶，上深靛→下亮天蓝，左上大高光）
// eyeCx/eyeCy = 眼眶中心；ix = 虹膜中心 x；rxo = 眼眶半宽；irx/iry = 虹膜半径；dir = 外眼角方向（左眼 -1，右眼 +1）
inline void DrawEye(Graphics& g, float cx, float cy, int dir, float rxo, float ix, float irx, float iry, const Pose& p) {
    const bool closed = p.blink > 0.5f || p.sleep > 0.5f;
    const bool happyEye = p.happy > 0.5f && !closed;
    const bool angryEye = p.angry > 0.5f && !closed && !happyEye;
    const float lookX = Sat(p.lookX, -1.0f, 1.0f);
    const float lookY = Sat(p.lookY, -1.0f, 1.0f);
    const float rxi = rxo - 0.3f;

    // ---- 眉毛（细而短，半藏在刘海下，内端靠近鼻梁）
    {
        float x0 = cx - dir * (rxo * 0.56f), y0 = cy - 5.0f;
        float x1 = cx + dir * (rxo * 0.80f), y1 = cy - 7.4f;
        float mx = cx + dir * rxo * 0.10f, my = cy - 8.0f;
        if (angryEye) { x0 = cx - dir * (rxo * 0.50f); y0 = cy - 3.4f; x1 = cx + dir * (rxo * 0.80f); y1 = cy - 8.6f; my = cy - 7.6f; }
        if (happyEye) { y0 -= 1.0f; y1 -= 1.0f; my -= 1.2f; }
        Stroke(g, Open({ PointF(x0, y0), PointF(mx, my), PointF(x1, y1) }, 0.5f), C(228, 82, 62, 80), 2.1f);
    }

    if (closed) {
        // 闭眼：下弯弧 + 外眼角睫毛
        Stroke(g, Open({ PointF(cx + dir * (rxo - 0.6f), cy - 1.2f), PointF(cx + dir * rxo * 0.56f, cy + 3.8f), PointF(cx, cy + 5.0f),
                         PointF(cx - dir * rxo * 0.56f, cy + 3.6f), PointF(cx - dir * (rxi - 0.6f), cy - 2.0f) }, 0.5f), kLash, 2.8f);
        StrokeStraight(g, cx + dir * (rxo - 0.6f), cy - 1.4f, cx + dir * (rxo + 3.0f), cy - 3.4f, kLash, 1.5f);
        StrokeStraight(g, cx + dir * (rxo - 1.2f), cy + 0.8f, cx + dir * (rxo + 2.4f), cy + 0.6f, kLash, 1.2f);
        return;
    }
    if (happyEye) {
        // 开心眯眼：上弯月牙
        Stroke(g, Open({ PointF(cx + dir * (rxo - 0.8f), cy + 3.4f), PointF(cx + dir * rxo * 0.60f, cy - 3.6f), PointF(cx, cy - 6.6f),
                         PointF(cx - dir * rxo * 0.60f, cy - 3.4f), PointF(cx - dir * (rxi - 0.8f), cy + 3.2f) }, 0.5f), kLash, 3.1f);
        StrokeStraight(g, cx + dir * (rxo - 0.8f), cy + 2.6f, cx + dir * (rxo + 2.6f), cy + 4.6f, kLash, 1.5f);
        return;
    }

    // ---- 眼白（大眼眶，虹膜几乎填满，只在外眼角露一弯白）
    const float lidDrop = angryEye ? 3.2f : 0.0f;
    GraphicsPath sclera;
    AddClosed(sclera, {
        PointF(cx + dir * rxo, cy - 0.8f), PointF(cx + dir * rxo * 0.84f, cy - 8.2f), PointF(cx + dir * 2.0f, cy - 12.4f + lidDrop * 0.4f),
        PointF(cx - dir * rxi * 0.56f, cy - 11.6f + lidDrop * 0.5f), PointF(cx - dir * rxi * 0.94f, cy - 6.2f + lidDrop * 0.6f),
        PointF(cx - dir * rxi, cy + 0.6f), PointF(cx - dir * rxi * 0.86f, cy + 7.4f), PointF(cx - dir * 2.6f, cy + 11.4f),
        PointF(cx + dir * rxo * 0.60f, cy + 11.0f), PointF(cx + dir * rxo * 0.88f, cy + 6.8f)
    }, 0.46f);
    FillVGradN(g, sclera, cy - 13.0f, cy + 12.5f, { C(255, 251, 247, 244), C(255, 242, 235, 233), C(255, 224, 214, 222) });

    // ---- 虹膜（竖椭圆：上深靛蓝 → 下亮天蓝，反差强）
    const float fsx = angryEye ? 0.92f : 1.0f;
    const float fsy = angryEye ? 0.92f : 1.0f;
    const float ixc = ix + lookX * 1.9f;
    const float iyc = cy + 0.3f + lookY * 1.6f;
    const float rX = irx * fsx;
    const float rY = iry * fsy;
    GraphicsPath iris;
    iris.AddEllipse(ixc - rX, iyc - rY, rX * 2.0f, rY * 2.0f);
    FillVGradN(g, iris, iyc - rY, iyc + rY, {
        C(255, 46, 42, 74), C(255, 47, 48, 86), C(255, 50, 58, 100), C(255, 56, 72, 118),
        C(255, 68, 92, 140), C(255, 92, 124, 168), C(255, 132, 164, 198), C(255, 186, 212, 232), C(255, 212, 230, 242)
    });
    {
        GraphicsState cs = g.Save();
        g.SetClip(&iris);
        // 上半暗部（上睑投影，压住虹膜上 45%）
        FillEllipseC(g, ixc, iyc - rY * 0.80f, rX * 1.30f, rY * 0.54f, C(140, 34, 34, 66));
        // 瞳孔（偏上，深藏青）
        FillBlob(g, ixc + dir * 0.2f, iyc - rY * 0.12f, rX * 0.34f, rY * 0.30f, C(230, 28, 32, 60), C(0, 30, 34, 62));
        // 下半亮天蓝反光新月
        FillBlob(g, ixc + dir * 0.4f, iyc + rY * 0.68f, rX * 0.82f, rY * 0.34f, C(215, 200, 224, 244), C(0, 206, 228, 246));
        // 下缘亮弧
        StrokeArc(g, ixc, iyc + rY * 0.04f, rX * 0.84f, rY * 0.84f, 28.0f, 124.0f, C(150, 232, 247, 252), 1.7f);
        // 暗色上缘弧（内圈描边感）
        StrokeArc(g, ixc - rX * 0.03f, iyc, rX - 0.8f, rY - 0.8f, 176.0f, 128.0f, C(135, 32, 30, 58), 1.35f);
        g.Restore(cs);
    }
    Stroke(g, iris, C(190, 38, 36, 66), 0.95f);

    // ---- 高光（左上大块 + 补点 + 右上小点 + 下方小反光，裁剪在虹膜内）
    {
        GraphicsState cs = g.Save();
        g.SetClip(&iris);
        FillEllipseC(g, ixc - rX * 0.34f, iyc - rY * 0.42f, rX * 0.31f, rY * 0.24f, C(255, 249, 248, 254));
        FillEllipseC(g, ixc + rX * 0.12f, iyc - rY * 0.60f, rX * 0.14f, rY * 0.095f, C(250, 247, 249, 253));
        FillEllipseC(g, ixc + rX * 0.46f, iyc - rY * 0.32f, rX * 0.11f, rY * 0.085f, C(248, 244, 247, 250));
        FillEllipseC(g, ixc - rX * 0.20f, iyc + rY * 0.66f, rX * 0.14f, rY * 0.085f, C(215, 200, 230, 246));
        g.Restore(cs);
    }

    // ---- 上睫毛（粗弧压在虹膜上缘 + 外眼角翘尾，深棕黑）
    GraphicsPath lash;
    AddClosed(lash, {
        PointF(cx + dir * (rxo + 2.8f), cy - 2.0f + lidDrop),
        PointF(cx + dir * (rxo * 0.90f), cy - 9.4f + lidDrop * 0.5f),
        PointF(cx + dir * 1.8f, cy - 15.8f + lidDrop * 0.5f),
        PointF(cx - dir * rxi * 0.54f, cy - 14.2f + lidDrop * 0.5f),
        PointF(cx - dir * (rxi + 1.0f), cy - 6.6f + lidDrop * 0.5f),
        PointF(cx - dir * (rxi - 0.3f), cy - 5.4f + lidDrop * 0.5f),
        PointF(cx - dir * rxi * 0.50f, cy - 11.8f + lidDrop * 0.5f),
        PointF(cx + dir * 1.8f, cy - 12.6f + lidDrop * 0.5f),
        PointF(cx + dir * rxo * 0.86f, cy - 7.8f + lidDrop * 0.5f),
        PointF(cx + dir * (rxo - 0.2f), cy - 1.0f + lidDrop)
    }, 0.5f);
    FillSolid(g, lash, kLash);
    Stroke(g, Open({ PointF(cx - dir * 0.4f, cy - 13.8f + lidDrop * 0.5f), PointF(cx + dir * rxo * 0.62f, cy - 11.4f + lidDrop * 0.5f),
                     PointF(cx + dir * (rxo + 1.2f), cy - 2.2f + lidDrop) }, 0.5f), kLash, 2.2f);
    // 外眼角翘睫毛
    StrokeStraight(g, cx + dir * (rxo + 1.4f), cy - 4.6f + lidDrop, cx + dir * (rxo + 5.6f), cy - 7.8f + lidDrop, kLash, 1.8f);
    StrokeStraight(g, cx + dir * (rxo + 2.0f), cy - 1.8f + lidDrop, cx + dir * (rxo + 6.2f), cy - 2.6f + lidDrop, kLash, 1.5f);
    StrokeStraight(g, cx + dir * (rxo + 1.8f), cy + 0.8f + lidDrop, cx + dir * (rxo + 4.8f), cy + 1.6f + lidDrop, kLash, 1.15f);
    // 内眼角小睫毛
    StrokeStraight(g, cx - dir * (rxi + 0.2f), cy - 6.4f + lidDrop * 0.5f, cx - dir * (rxi + 2.6f), cy - 8.6f + lidDrop * 0.5f, kLash, 1.2f);
    // 下眼睑极淡阴影（只在外下方一小段）
    Stroke(g, Open({ PointF(cx + dir * rxo * 0.62f, cy + 9.0f), PointF(cx + dir * rxo * 0.84f, cy + 7.0f) }, 0.5f), C(135, 166, 134, 134), 1.0f);
}

// ================================================================ 11. 嘴（张嘴笑：上缘近乎平、左角略尖、下缘圆弧的珊瑚色小口 + 上膛暗影 + 舌）
// 量测自参考：x160.4..177.6，y152.4..165.4，中心 (169,159)
inline void DrawMouth(Graphics& g, const Pose& p) {
    const float mx = 169.2f, my = 159.0f;
    if (p.angry > 0.5f) {
        // 生气嘟嘴：小小的倒弧
        Stroke(g, Open({ PointF(mx - 6.2f, my + 3.6f), PointF(mx - 2.4f, my + 1.0f), PointF(mx + 2.4f, my + 1.0f), PointF(mx + 6.2f, my + 3.6f) }, 0.5f),
               C(255, 124, 92, 100), 1.9f);
        Stroke(g, Open({ PointF(mx - 12.6f, my - 2.0f), PointF(mx - 13.4f, my + 1.4f) }, 0.5f), C(150, 208, 130, 126), 1.2f);
        Stroke(g, Open({ PointF(mx + 12.6f, my - 2.0f), PointF(mx + 13.4f, my + 1.4f) }, 0.5f), C(150, 208, 130, 126), 1.2f);
        return;
    }
    if (p.sleep > 0.5f) {
        // 睡着：小圆嘴（轻轻呼吸）
        FillEllipseC(g, mx - 0.6f, my + 1.6f, 3.0f, 3.6f, C(255, 216, 200, 200));
        StrokeArc(g, mx - 0.6f, my + 1.6f, 3.0f, 3.6f, 0.0f, 360.0f, C(230, 130, 110, 130), 1.15f);
        return;
    }
    float k = 1.0f + 0.24f * Sat(p.mouth, 0.0f, 1.0f);
    if (p.happy > 0.5f && k < 1.10f) k = 1.10f;
    auto S = [&](float dx, float dy) { return PointF(mx + dx * k, my + dy * k); };

    GraphicsPath m;
    AddClosed(m, {
        S(-8.6f, -6.0f), S(-4.6f, -6.7f), S(-0.6f, -6.5f), S(3.8f, -6.8f), S(8.2f, -6.3f),
        S(9.2f, -3.2f), S(8.8f, 1.0f), S(6.6f, 4.4f), S(2.8f, 6.1f), S(-1.4f, 6.4f),
        S(-5.4f, 4.9f), S(-8.7f, 1.4f), S(-9.1f, -2.8f)
    }, 0.44f);
    {
        GraphicsState cs = g.Save();
        g.SetClip(&m);
        FillVGradN(g, m, my - 7.0f * k, my + 6.8f * k, { C(255, 208, 146, 140), C(255, 231, 161, 153), C(255, 243, 181, 169) });
        // 上缘内侧暗影（左上更重）
        FillBlob(g, mx - 1.4f, my - 5.6f * k, 8.0f * k, 2.4f * k, C(150, 188, 126, 122), C(0, 188, 126, 122));
        // 左侧内沿暗影
        FillBlob(g, mx - 7.6f * k, my - 1.2f * k, 2.2f * k, 4.2f * k, C(90, 190, 128, 122), C(0, 190, 128, 122));
        // 舌头（下部偏右的暖色亮区）
        FillBlob(g, mx + 0.6f, my + 4.8f * k, 6.2f * k, 2.8f * k, C(150, 246, 196, 182), C(0, 246, 196, 182));
        g.Restore(cs);
    }
    Stroke(g, m, C(206, 172, 116, 108), 1.1f);
    // 左嘴角略尖的短挑线
    StrokeStraight(g, mx - 8.6f * k, my - 6.0f * k, mx - 9.6f * k, my - 6.6f * k, C(196, 160, 110, 102), 1.0f);
}

// ================================================================ 12. 头部（脸、五官、鬓发、刘海分缕、呆毛、发箍荷叶、蓝色蝴蝶结）
inline void DrawHead(Graphics& g, const Pose& p, float hairSway) {
    (void)hairSway;
    auto P = [&](float x, float y) { return PointF(x, y); };

    // ======== 脸（宽脸颊圆下巴，暖白肤色；x133..214, 下巴 y≈173） ========
    GraphicsPath face;
    AddClosed(face, {
        P(170, 111.6f), P(152, 114), P(140.2f, 121.4f), P(134.8f, 133.6f), P(133.8f, 147), P(136.8f, 158), P(144, 166.4f),
        P(153.6f, 171.2f), P(164, 173), P(174, 173), P(185, 171.4f), P(197, 167.2f), P(207, 159.4f),
        P(213.6f, 147.6f), P(213.4f, 134.6f), P(208.0f, 122.0f), P(196, 114.2f), P(182, 111.6f)
    }, 0.45f);
    FillVGradN(g, face, 112.0f, 173.0f, { C(255, 244, 221, 208), C(255, 241, 212, 199), C(255, 235, 198, 184) });
    {
        GraphicsState cs = g.Save();
        g.SetClip(&face);
        // 刘海投在额头的阴影
        FillBlob(g, 172, 118, 44, 11, C(130, 224, 186, 178), C(0, 224, 186, 178));
        // 下巴微高光
        FillBlob(g, 171, 170, 14, 4.2f, C(100, 252, 233, 226), C(0, 252, 233, 226));
        // 两颊柔和红晕
        FillBlob(g, 146.8f, 156.6f, 12.6f, 7.4f, C(205, 244, 182, 172), C(0, 244, 182, 172));
        FillBlob(g, 146.2f, 157.0f, 7.2f, 4.4f, C(120, 246, 176, 168), C(0, 246, 176, 168));
        FillBlob(g, 201.6f, 155.8f, 12.6f, 7.4f, C(205, 243, 180, 168), C(0, 243, 180, 168));
        FillBlob(g, 202.2f, 156.2f, 7.2f, 4.4f, C(120, 245, 174, 164), C(0, 245, 174, 164));
        // 侧颊柔影（靠近发际）
        FillBlob(g, 135.6f, 151.0f, 5.6f, 15.0f, C(96, 226, 184, 178), C(0, 226, 184, 178));
        FillBlob(g, 212.6f, 149.0f, 5.6f, 14.0f, C(90, 228, 190, 184), C(0, 228, 190, 184));
        g.Restore(cs);
    }
    Stroke(g, face, C(185, 172, 120, 114), 1.1f);

    // ======== 嘴 / 眼 ========
    DrawMouth(g, p);
    DrawEye(g, 147.2f, 137.2f, -1, 11.4f, 147.6f, 9.6f, 11.5f, p);
    DrawEye(g, 195.8f, 136.4f, +1, 13.0f, 195.8f, 10.9f, 11.4f, p);

    // ======== 刘海底盖（发箍罩住的头顶 + 分缕刘海；含左侧小露额孔 gap1 (140.5,117)） ========
    GraphicsPath fr;
    AddClosed(fr, {
        // 左侧发际（鬓角）
        P(128.0f, 138.5f), P(121.0f, 133.0f), P(115.0f, 124.0f), P(112.5f, 113.0f), P(112.5f, 102.0f),
        P(116.0f, 92.0f), P(122.0f, 82.0f), P(130.5f, 72.5f), P(141.0f, 64.0f), P(152.5f, 57.5f), P(165.0f, 52.6f),
        P(177.0f, 49.8f), P(189.0f, 48.6f), P(202.0f, 50.0f), P(215.0f, 53.6f), P(227.0f, 59.6f),
        P(237.5f, 67.6f), P(247.0f, 76.5f), P(255.0f, 86.0f), P(262.0f, 95.5f), P(268.0f, 105.0f),
        P(271.2f, 115.0f), P(271.6f, 126.0f), P(270.0f, 136.0f), P(265.0f, 143.0f),
        // 右下缘回到脸颊
        P(250.0f, 142.0f), P(232.0f, 140.0f), P(217.2f, 139.0f),
        // ---- 刘海下缘（右→左）----
        P(217.0f, 134.0f), P(216.2f, 128.6f), P(214.6f, 124.0f), P(212.2f, 120.6f), P(209.6f, 119.0f),
        P(206.4f, 119.2f), P(202.6f, 119.6f), P(199.2f, 119.4f), P(197.4f, 118.2f),
        // 右额 V 形开口右缘（下→上到顶）
        P(195.6f, 116.8f), P(192.8f, 114.6f), P(190.4f, 111.2f), P(188.6f, 107.2f), P(186.9f, 102.6f),
        // V 形开口左缘（顶→下）
        P(186.3f, 104.4f), P(185.0f, 110.5f), P(183.4f, 117.0f), P(181.2f, 123.2f), P(179.2f, 127.6f),
        P(177.4f, 131.2f),
        // 中央发瓣下缘（右→左）
        P(176.6f, 133.2f), P(174.6f, 135.0f), P(172.0f, 136.2f), P(168.0f, 136.5f), P(164.0f, 137.0f),
        P(160.8f, 136.3f), P(159.0f, 134.6f), P(158.6f, 132.0f), P(158.2f, 126.5f), P(156.8f, 121.8f),
        P(154.0f, 119.2f), P(149.5f, 118.6f), P(145.6f, 120.2f), P(144.2f, 121.0f),
        // 露额孔 gap1 右缘（下→上）
        P(144.3f, 117.5f), P(143.6f, 113.5f), P(141.6f, 110.6f), P(139.5f, 110.2f), P(137.5f, 111.6f),
        // gap1 左缘（上→下回到太阳穴）
        P(137.2f, 116.0f), P(135.5f, 124.0f), P(131.5f, 132.0f)
    }, 0.42f);
    FillVGradN(g, fr, 48.0f, 139.0f, {
        C(255, 93, 104, 152), C(255, 89, 101, 149), C(255, 85, 97, 144), C(255, 77, 89, 136)
    });
    Stroke(g, fr, C(215, 46, 54, 93), 1.3f);

    // 底盖内部明暗（裁剪在刘海内）
    {
        GraphicsState cs = g.Save();
        g.SetClip(&fr);
        // 发箍下沿投影弧带（压在头顶，半径比箍带内缘略小）
        StrokeArc(g, 189.0f, 86.0f, 36.0f, 36.0f, 188.0f, 180.0f, C(96, 36, 44, 74), 6.0f);
        // 头顶高光团（柔光叠加，避免硬椭圆印章感）
        FillBlob(g, 162.0f, 79.0f, 26.0f, 10.5f, C(40, 122, 146, 188), C(0, 122, 146, 188));
        FillBlob(g, 154.0f, 79.4f, 14.0f, 5.6f, C(92, 120, 143, 188), C(0, 120, 143, 188));
        FillBlob(g, 170.0f, 75.6f, 11.0f, 4.6f, C(78, 118, 139, 180), C(0, 118, 139, 180));
        FillBlob(g, 195.5f, 74.4f, 12.0f, 4.6f, C(76, 114, 134, 176), C(0, 114, 134, 176));
        FillBlob(g, 204.6f, 78.0f, 7.6f, 3.6f, C(64, 106, 124, 164), C(0, 106, 124, 164));
        FillBlob(g, 157.0f, 77.4f, 4.6f, 2.1f, C(56, 154, 176, 212), C(0, 154, 176, 212));
        FillBlob(g, 166.8f, 74.6f, 3.4f, 1.7f, C(52, 148, 170, 206), C(0, 148, 170, 206));
        FillBlob(g, 197.8f, 73.8f, 3.4f, 1.7f, C(50, 144, 166, 202), C(0, 144, 166, 202));
        // 两侧弧面暗部
        FillBlob(g, 121.5f, 112.0f, 12.0f, 21.0f, C(95, 58, 68, 112), C(0, 58, 68, 112));
        FillBlob(g, 258.0f, 88.0f, 13.0f, 22.0f, C(120, 34, 42, 80), C(0, 34, 42, 80));
        FillBlob(g, 255.0f, 120.0f, 12.0f, 16.0f, C(86, 48, 58, 100), C(0, 48, 58, 100));
        // 发旋散开的暗分缝（细而柔，略带弧度，避免直硬裂纹）
        Stroke(g, Open({ P(183.4f, 57.0f), P(180.6f, 74.0f), P(175.4f, 94.0f), P(168.8f, 111.0f) }, 0.5f), C(62, 66, 80, 122), 1.05f);
        Stroke(g, Open({ P(187.6f, 57.6f), P(193.6f, 74.0f), P(200.6f, 91.0f), P(206.6f, 106.0f) }, 0.5f), C(58, 66, 80, 118), 1.0f);
        Stroke(g, Open({ P(180.6f, 59.4f), P(170.4f, 75.0f), P(162.6f, 92.0f), P(157.6f, 107.0f) }, 0.5f), C(54, 64, 78, 114), 1.0f);
        Stroke(g, Open({ P(189.6f, 62.0f), P(204.0f, 78.4f), P(215.6f, 92.0f), P(223.6f, 103.0f) }, 0.5f), C(52, 62, 76, 106), 0.95f);
        // 受光发丝细线（短弧、低对比）
        Stroke(g, Open({ P(158.6f, 69.0f), P(152.6f, 86.0f), P(149.4f, 103.0f) }, 0.5f), C(56, 124, 146, 186), 1.15f);
        Stroke(g, Open({ P(168.2f, 65.0f), P(164.4f, 82.0f), P(162.6f, 98.0f) }, 0.5f), C(50, 118, 140, 176), 1.1f);
        Stroke(g, Open({ P(196.4f, 66.6f), P(203.0f, 80.0f), P(207.2f, 95.0f) }, 0.5f), C(48, 114, 136, 170), 1.1f);
        Stroke(g, Open({ P(178.4f, 68.6f), P(173.4f, 88.0f), P(170.4f, 108.0f) }, 0.5f), C(46, 112, 132, 164), 1.05f);
        // 发瓣下缘内侧暗部（让发瓣显厚）
        FillBlob(g, 150.0f, 119.6f, 7.0f, 2.6f, C(110, 58, 68, 104), C(0, 58, 68, 104));
        FillBlob(g, 205.0f, 119.0f, 7.5f, 2.8f, C(110, 58, 68, 104), C(0, 58, 68, 104));
        FillBlob(g, 167.0f, 136.2f, 9.0f, 3.0f, C(105, 56, 66, 100), C(0, 56, 66, 100));
        FillBlob(g, 140.6f, 110.6f, 3.4f, 1.6f, C(100, 56, 66, 104), C(0, 56, 66, 104));
        FillBlob(g, 186.6f, 102.6f, 2.8f, 1.8f, C(100, 56, 66, 104), C(0, 56, 66, 104));
        // 中央发瓣表面亮面
        FillBlob(g, 164.0f, 124.0f, 5.0f, 7.0f, C(60, 104, 118, 162), C(0, 104, 118, 162));
        FillBlob(g, 151.0f, 110.0f, 5.0f, 6.0f, C(56, 100, 116, 160), C(0, 100, 116, 160));
        FillBlob(g, 202.0f, 108.0f, 6.0f, 7.0f, C(56, 98, 112, 158), C(0, 98, 112, 158));
        g.Restore(cs);
    }
    // 露额孔 gap1（小水滴形：上方圆、下方尖）
    {
        GraphicsPath gp;
        AddClosed(gp, { P(140.5f, 111.8f), P(142.3f, 113.8f), P(143.2f, 117.2f), P(142.3f, 120.2f), P(140.4f, 121.8f),
                        P(138.6f, 120.2f), P(137.8f, 117.0f), P(138.4f, 113.6f) }, 0.5f);
        FillVGrad(g, gp, 111.5f, 122.2f, C(255, 238, 212, 200), C(255, 228, 196, 184));
        Stroke(g, gp, C(168, 84, 76, 118), 0.95f);
    }
    // 刘海内部发缕分界（几条柔和的弧形暗线，避免发帘感）
    {
        GraphicsState cs = g.Save();
        g.SetClip(&fr);
        Stroke(g, Open({ P(170.6f, 108.0f), P(169.4f, 122.0f), P(167.4f, 134.6f) }, 0.5f), C(140, 58, 70, 108), 1.5f);
        Stroke(g, Open({ P(152.0f, 104.0f), P(150.0f, 112.0f), P(149.6f, 119.0f) }, 0.5f), C(120, 58, 70, 106), 1.4f);
        Stroke(g, Open({ P(200.0f, 102.0f), P(202.4f, 111.0f), P(203.0f, 119.2f) }, 0.5f), C(120, 58, 70, 106), 1.4f);
        Stroke(g, Open({ P(179.4f, 124.0f), P(180.4f, 128.0f), P(178.0f, 131.6f) }, 0.5f), C(130, 56, 68, 104), 1.3f);
        g.Restore(cs);
    }

    // ======== 鬓发（左右贴脸垂发束，压在脸颊外缘） ========
    {
        // 左鬓
        GraphicsPath sl;
        AddClosed(sl, {
            P(133.0f, 102.0f), P(126.6f, 110.0f), P(123.2f, 122.0f), P(123.8f, 135.0f), P(128.0f, 146.0f),
            P(134.8f, 153.4f), P(141.2f, 156.4f), P(137.2f, 150.4f), P(133.2f, 141.0f), P(131.4f, 129.0f),
            P(132.0f, 116.0f), P(134.8f, 104.0f)
        }, 0.45f);
        FillVGrad(g, sl, 102.0f, 157.0f, C(255, 92, 105, 152), C(255, 78, 92, 136));
        Stroke(g, sl, kHairLine, 1.4f);
        Stroke(g, Open({ P(128.6f, 112.0f), P(126.2f, 126.0f), P(128.4f, 141.0f), P(134.6f, 151.8f) }, 0.5f), C(140, 128, 148, 190), 1.6f);
        Stroke(g, Open({ P(131.8f, 108.0f), P(130.2f, 122.0f), P(131.4f, 136.0f) }, 0.5f), C(95, 48, 56, 90), 1.0f);
        // 右鬓
        GraphicsPath sr;
        AddClosed(sr, {
            // 贴脸宽发束：内缘贴脸颊，外缘与右後发相接（左→下到尖）
            P(235.2f, 102.0f), P(231.6f, 113.0f), P(227.8f, 127.0f), P(223.4f, 141.0f), P(218.6f, 151.6f),
            P(214.6f, 157.4f),
            // 外缘回升（右→上）
            P(220.0f, 156.4f), P(225.8f, 149.8f), P(231.8f, 139.4f), P(236.0f, 125.4f), P(238.6f, 112.4f),
            P(239.0f, 102.4f)
        }, 0.45f);
        FillVGrad(g, sr, 102.0f, 158.0f, C(255, 88, 100, 148), C(255, 80, 96, 138));
        Stroke(g, sr, kHairLine, 1.4f);
        Stroke(g, Open({ P(234.2f, 111.0f), P(230.8f, 126.0f), P(226.4f, 140.0f), P(220.6f, 151.4f), P(216.4f, 156.0f) }, 0.5f), C(138, 128, 150, 190), 1.65f);
        Stroke(g, Open({ P(236.4f, 107.0f), P(233.4f, 124.0f), P(228.8f, 140.0f) }, 0.5f), C(92, 46, 54, 88), 1.0f);
    }

    // ======== 呆毛（粗根弯钩，向左上再垂尖，根藏发箍荷叶后） ========
    {
        GraphicsPath ah;
        AddClosed(ah, {
            P(171.6f, 30.0f), P(169.4f, 22.4f), P(162.4f, 17.4f), P(152.4f, 15.4f), P(142.4f, 17.4f),
            P(134.8f, 23.6f), P(131.2f, 32.2f), P(133.4f, 31.2f), P(138.2f, 25.0f), P(145.0f, 20.2f),
            P(152.4f, 18.4f), P(160.2f, 20.0f), P(165.4f, 24.2f), P(166.8f, 29.6f), P(167.4f, 34.4f), P(170.8f, 34.0f)
        }, 0.42f);
        FillVGradN(g, ah, 15.0f, 35.0f, { C(255, 96, 108, 156), C(255, 84, 94, 142), C(255, 70, 78, 124) });
        Stroke(g, ah, kHairLine, 1.35f);
        Stroke(g, Open({ P(135.6f, 29.4f), P(141.6f, 22.0f), P(150.4f, 17.4f), P(160.0f, 17.8f), P(166.8f, 21.4f) }, 0.5f),
               C(120, 132, 152, 194), 1.5f);
    }

    // ======== 发箍（量测：圆心 (189,86)；光滑白箍带 r39.6..43.3；外侧荷叶 15 瓣，外扩到 r≈59） ========
    {
        const float hbx = 189.0f, hby = 86.0f;
        const float a0 = 189.0f, a1 = 366.0f;
        const float sweep = a1 - a0;
        // 荷叶瓣：径向朝外，右端先画、左端压上
        const int N = 15;
        const float dA = sweep / (float)N;
        for (int i = N - 1; i >= 0; --i) {
            const float aDeg = a0 + dA * ((float)i + 0.5f);
            const float a = aDeg * kPi / 180.0f;
            const float ca = std::cos(a), sa = std::sin(a);
            const float ry = 7.5f + ((i % 3 == 0) ? 0.95f : ((i % 3 == 1) ? 0.15f : -0.35f));
            const float rx = 5.9f + ((i % 2) ? 0.25f : 0.0f);
            const float rC = 43.4f + ry;                     // 瓣根 r=43.4，瓣尖 r=43.4+2ry
            const float px = hbx + rC * ca;
            const float py = hby + rC * sa;
            const float rot = aDeg + 90.0f;                  // 局部 -y 指向圆外
            GraphicsState st = g.Save();
            g.TranslateTransform(px, py);
            g.RotateTransform(rot);
            GraphicsPath pt;
            pt.AddEllipse(-rx, -ry, rx * 2.0f, ry * 2.0f);
            FillVGradN(g, pt, -ry, ry, { C(255, 247, 242, 243), C(255, 239, 231, 236), C(255, 220, 212, 226) });
            {
                GraphicsState cs = g.Save();
                g.SetClip(&pt);
                // 瓣根（靠内）阴影（柔化，避免串珠硬边）
                FillBlob(g, 0.6f, ry * 0.60f, rx * 1.08f, ry * 0.60f, C(112, 172, 160, 188), C(0, 172, 160, 188));
                // 瓣面中缝折痕
                Stroke(g, Open({ P(0.2f, ry * 0.36f), P(-0.15f, 0.0f), P(0.2f, -ry * 0.42f) }, 0.5f), C(74, 150, 142, 174), 0.8f);
                // 瓣尖高光（柔光）
                FillBlob(g, -0.7f, -ry * 0.44f, rx * 0.56f, ry * 0.34f, C(108, 252, 249, 251), C(0, 252, 249, 251));
                // 一侧微暗（相邻瓣遮挡感）
                FillBlob(g, rx * 0.74f, 0.0f, rx * 0.52f, ry * 0.82f, C(60, 190, 178, 200), C(0, 190, 178, 200));
                g.Restore(cs);
            }
            // 只描朝外半圈（局部 184°→356°）
            Pen pen(C(205, 62, 68, 104), 1.25f);
            pen.SetStartCap(LineCapRound); pen.SetEndCap(LineCapRound);
            g.DrawArc(&pen, -rx, -ry, rx * 2.0f, ry * 2.0f, 184.0f, 172.0f);
            g.Restore(st);
        }
        // 光滑白箍带（淡紫白缎带，r 39.6..43.4）
        {
            const float rMid = 41.5f;
            Pen band(C(255, 237, 231, 247), 3.9f);
            band.SetStartCap(LineCapFlat); band.SetEndCap(LineCapFlat);
            g.DrawArc(&band, hbx - rMid, hby - rMid, rMid * 2.0f, rMid * 2.0f, a0, sweep);
            Pen hi(C(235, 253, 251, 255), 1.2f);
            g.DrawArc(&hi, hbx - 42.2f, hby - 42.2f, 84.4f, 84.4f, a0 + 1.0f, sweep - 2.0f);
            Pen edgeI(C(238, 92, 86, 120), 1.5f);
            g.DrawArc(&edgeI, hbx - 39.6f, hby - 39.6f, 79.2f, 79.2f, a0, sweep);
            Pen edgeO(C(226, 124, 114, 152), 1.1f);
            g.DrawArc(&edgeO, hbx - 43.5f, hby - 43.5f, 87.0f, 87.0f, a0, sweep);
        }
    }

    // ======== 蓝色蝴蝶结（右鬓发箍尾端，浅钢蓝，圆润双环 + 飘带 + 结） ========
    {
        // 两条小飘带
        GraphicsPath tl, tr;
        AddClosed(tl, { P(253.6f, 103.0f), P(249.2f, 111.8f), P(253.4f, 113.8f), P(257.8f, 105.0f) }, 0.45f);
        AddClosed(tr, { P(260.6f, 103.6f), P(264.4f, 112.6f), P(268.4f, 111.2f), P(264.2f, 104.4f) }, 0.45f);
        FillVGrad(g, tl, 103.0f, 114.0f, C(255, 118, 152, 190), C(255, 82, 112, 152));
        FillVGrad(g, tr, 103.5f, 112.8f, C(255, 118, 152, 190), C(255, 82, 112, 152));
        Stroke(g, tl, kBowLine, 1.15f);
        Stroke(g, tr, kBowLine, 1.15f);
        // 左环（偏左下）与右环（偏右上），圆润团状
        GraphicsPath lb, rb;
        AddClosed(lb, {
            P(255.2f, 97.8f), P(252.6f, 93.6f), P(247.4f, 91.4f), P(242.2f, 92.2f), P(239.4f, 95.8f),
            P(239.8f, 100.6f), P(243.0f, 105.2f), P(247.6f, 107.8f), P(251.6f, 107.2f), P(254.6f, 103.6f), P(255.8f, 100.6f)
        }, 0.48f);
        AddClosed(rb, {
            P(260.6f, 97.4f), P(264.6f, 92.6f), P(270.6f, 90.4f), P(276.2f, 92.4f), P(279.0f, 97.4f),
            P(278.2f, 103.0f), P(274.6f, 107.2f), P(269.6f, 108.0f), P(265.0f, 106.0f), P(261.6f, 102.6f), P(260.2f, 99.6f)
        }, 0.48f);
        FillVGradN(g, lb, 91.0f, 108.0f, { C(255, 172, 202, 226), kBowMid, kBowDark });
        FillVGradN(g, rb, 90.0f, 108.0f, { C(255, 176, 205, 228), kBowMid, kBowDark });
        Stroke(g, lb, kBowLine, 1.3f);
        Stroke(g, rb, kBowLine, 1.3f);
        // 环内折痕
        Stroke(g, Open({ P(253.4f, 99.6f), P(247.0f, 97.6f), P(242.4f, 99.4f) }, 0.5f), C(230, 72, 96, 138), 1.25f);
        Stroke(g, Open({ P(262.6f, 99.4f), P(268.6f, 96.8f), P(274.6f, 97.6f) }, 0.5f), C(230, 72, 96, 138), 1.25f);
        // 环面亮光
        Stroke(g, Open({ P(249.6f, 93.8f), P(244.4f, 94.2f), P(241.4f, 97.4f) }, 0.5f), C(170, 214, 236, 248), 1.7f);
        Stroke(g, Open({ P(266.0f, 92.8f), P(271.4f, 91.6f), P(275.8f, 94.2f) }, 0.5f), C(176, 218, 240, 248), 1.7f);
        // 结
        GraphicsPath kn;
        AddClosed(kn, {
            P(254.6f, 95.4f), P(258.2f, 94.4f), P(261.8f, 95.6f), P(263.0f, 99.8f), P(261.6f, 104.2f),
            P(258.0f, 105.4f), P(254.4f, 104.2f), P(253.2f, 99.8f)
        }, 0.5f);
        FillVGrad(g, kn, 94.4f, 105.6f, C(255, 166, 198, 224), C(255, 104, 136, 178));
        Stroke(g, kn, kBowLine, 1.25f);
        FillEllipseC(g, 257.4f, 98.4f, 1.7f, 1.2f, C(160, 206, 232, 246));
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

    // ---- 1. 鲸尾（在裙后、后发后）
    DrawTail(g, tailWag);

    // ---- 2. 后发（两侧大波浪卷发，发尾一路垂到裙摆旁；随头和呼吸轻摆）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 110.0f);
        g.RotateTransform(p.headTilt * 0.35f);
        g.TranslateTransform(-170.0f, -110.0f + bodyDy * 0.3f);
        DrawBackHair(g, hairSway);
        g.Restore(st);
    }

    // ---- 3. 双腿：小腿 + 白短袜 + 玛丽珍鞋；踢腿时右腿绕胯部转出，画在裙子前面
    DrawLeg(g, 153.0f, 277.0f, false);
    const bool kicking = std::fabs(p.kick) > 0.05f;
    if (!kicking) DrawLeg(g, 205.5f, 277.0f, true);

    // ---- 4. 身体（呼吸时腰腹轻微鼓起）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(172.0f, 232.0f);
        g.ScaleTransform(1.0f + 0.010f * br * amp, 1.0f + 0.007f * br * amp);
        g.TranslateTransform(-172.0f, -232.0f + bodyDy * 0.35f);
        DrawPetticoat(g);
        DrawSkirt(g);
        DrawApron(g);
        DrawBodice(g);
        DrawArms(g, p, arm);
        DrawCollar(g);
        g.Restore(st);
    }

    // ---- 4c. 飞踢：右腿从裙下向右踢出
    if (kicking) {
        GraphicsState ks = g.Save();
        g.TranslateTransform(204.0f, 264.0f);
        g.RotateTransform(p.kick);
        g.TranslateTransform(-204.0f, -264.0f);
        DrawLeg(g, 205.5f, 277.0f, true);
        g.Restore(ks);
    }

    // ---- 5. 鲸鳍耳（从两鬓发际伸出，压在侧发之上、头之前）
    DrawFins(g, finWig);

    // ---- 6. 头部（绕脖子歪头）
    {
        GraphicsState st = g.Save();
        g.TranslateTransform(170.0f, 164.0f);
        g.RotateTransform(p.headTilt);
        g.TranslateTransform(-170.0f, -164.0f + bodyDy);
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
