// shaders.h —— 运行期用 D3DCompile 编译的 HLSL 源码
#pragma once

// ---------------------------------------------------------------- 全屏三角形
static const char* kFullscreenVS = R"(
struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
FSOut VSMain(uint id : SV_VertexID)
{
    float2 p = float2((id << 1) & 2, id & 2);
    FSOut o;
    o.pos = float4(p * 2.0 - 1.0, 0.0, 1.0);
    o.uv  = p;
    return o;
}
)";

// ---------------------------------------------------------------- 拖尾衰减
// 混合状态：SrcBlend = ZERO, DestBlend = BLEND_FACTOR  →  输出 = 旧图 * fade
static const char* kFadePS = R"(
struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float4 PSMain(FSOut i) : SV_Target
{
    return float4(0, 0, 0, 0);
}
)";

// ---------------------------------------------------------------- 粒子（实例化软光条）
static const char* kParticleVS = R"(
cbuffer Frame : register(b0)
{
    float4 gViewport;   // xy = 宽高, z = 时间
};

struct VSIn
{
    float2 corner : POSITION;
    float4 p      : INSTANCE0;   // xy = 位置(px), z = 半长, w = 半宽
    float4 c      : INSTANCE1;   // rgb = 亮度色, w = 运动方向角
};

struct PSIn
{
    float4 pos   : SV_Position;
    float2 local : TEXCOORD0;
    float4 col   : COLOR0;
};

PSIn VSMain(VSIn i)
{
    float2 dir  = float2(cos(i.c.w), sin(i.c.w));
    float2 perp = float2(-dir.y, dir.x);
    float2 off  = dir * (i.corner.x * i.p.z) + perp * (i.corner.y * i.p.w);
    float2 px   = i.p.xy + off;

    PSIn o;
    o.pos   = float4(px.x / gViewport.x * 2.0 - 1.0,
                     1.0 - px.y / gViewport.y * 2.0, 0.0, 1.0);
    o.local = i.corner;
    o.col   = float4(i.c.rgb, 1.0);
    return o;
}
)";

static const char* kParticlePS = R"(
struct PSIn
{
    float4 pos   : SV_Position;
    float2 local : TEXCOORD0;
    float4 col   : COLOR0;
};

float4 PSMain(PSIn i) : SV_Target
{
    float d = saturate(length(i.local));
    float halo = 1.0 - d; halo *= halo;
    float core = saturate(1.0 - d * 2.7); core *= core; core *= core;
    float a = halo * 0.72 + core * 1.20;
    return float4(i.col.rgb * a, a);
}
)";

// ---------------------------------------------------------------- 合成：星云雾 + tonemap + 暗角 + 抖动
static const char* kCompositePS = R"(
cbuffer Comp : register(b0)
{
    float4 gParams;   // x=宽 y=高 z=时间 w=曝光
    float4 gTint;     // rgb = 背景雾色
    float4 gExtra;    // x = 雾浓度 y = 暗角 z = 用户拖尾 w = 备用
};

Texture2D    gAcc : register(t0);
SamplerState gSmp : register(s0);

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float vnoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1, 0));
    float c = hash21(i + float2(0, 1));
    float d = hash21(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm(float2 p)
{
    float s = 0.0;
    float a = 0.5;
    for (int k = 0; k < 4; ++k)
    {
        s += a * vnoise(p);
        p = p * 2.03 + 17.1;
        a *= 0.5;
    }
    return s;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gParams.xy;
    float  t   = gParams.z;
    float2 px  = 1.0 / res;

    float3 acc = gAcc.Sample(gSmp, i.uv).rgb;

    // 廉价辉光：一圈十字采样 + 一圈大半径采样，模拟粒子的光晕扩散
    float3 b1 = (gAcc.Sample(gSmp, i.uv + float2( 4.0,  0.0) * px).rgb +
                 gAcc.Sample(gSmp, i.uv + float2(-4.0,  0.0) * px).rgb +
                 gAcc.Sample(gSmp, i.uv + float2( 0.0,  4.0) * px).rgb +
                 gAcc.Sample(gSmp, i.uv + float2( 0.0, -4.0) * px).rgb) * 0.25;
    float3 glow = b1 * 0.55;

    // 极缓慢漂移的星云薄雾
    float2 q = (i.uv - 0.5) * float2(res.x / res.y, 1.0);
    float n1 = fbm(q * 1.15 + float2(t * 0.010, -t * 0.007));
    float n2 = fbm(q * 2.70 + float2(-t * 0.017, t * 0.012) + 31.7);
    float shade = n1 * 0.80 + n2 * 0.42;

    float3 col = gTint.rgb * (0.55 + shade * 1.05) * gExtra.x + (acc + glow) * gParams.w;

    // 柔和的 filmic 压缩，避免高光糊成白团
    col = col / (1.0 + col);
    col = pow(saturate(col), 1.0 / 2.2);

    // 暗角
    float v = 1.0 - gExtra.y * smoothstep(0.15, 1.15, length(q) * 1.02);
    col *= saturate(v);

    // 抖动，消除暗部色带
    col += (hash21(i.uv * res + frac(t) * 97.0) - 0.5) * (1.0 / 255.0);

    return float4(col, 1.0);
}
)";

// ---------------------------------------------------------------- 海底世界：水体
static const char* kOceanBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; };   // xy = 屏幕宽高, z = 时间

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float vnoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1, 0));
    float c = hash21(i + float2(0, 1));
    float d = hash21(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm2(float2 p)
{
    return 0.62 * vnoise(p) + 0.28 * vnoise(p * 2.03 + 7.1) + 0.10 * vnoise(p * 4.11 - 3.7);
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  t   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);   // 全屏三角形 uv.y 是反的，翻回来
    float2 q   = float2(uv.x * res.x / res.y, uv.y);
    float  y   = uv.y;

    // ---- 水体垂直渐变：浅层青绿 → 中层蓝 → 深海靛蓝（带一点色相变化）
    float3 cTop = float3(0.14, 0.56, 0.62);
    float3 cMid = float3(0.035, 0.21, 0.34);
    float3 cBot = float3(0.010, 0.045, 0.095);
    float3 col  = lerp(cTop, cMid, smoothstep(0.0, 0.50, y));
    col = lerp(col, cBot, smoothstep(0.40, 1.05, y));
    col += float3(0.010, 0.020, 0.030) * sin(q.x * 1.7 + t * 0.05) * (1.0 - y);

    // ---- 水面波纹亮带与光斑
    float surfLine = 0.012 + 0.010 * sin(q.x * 7.0 + t * 0.8) + 0.004 * sin(q.x * 17.0 - t * 1.3);
    float surf  = smoothstep(0.030, 0.0, abs(y - surfLine));
    float crest = smoothstep(0.022, 0.0, abs(y - 0.050 - 0.012 * sin(q.x * 11.0 + t * 1.1)));
    col += float3(0.42, 0.80, 0.86) * surf * 0.50;
    col += float3(0.28, 0.58, 0.66) * crest * 0.22;
    col += float3(0.22, 0.52, 0.55) * exp(-y * 9.0) * 0.55;

    // ---- 斜向光柱：多层柔和体积光，随水流缓慢摇摆
    float rays = 0.0;
    float rayWide = 0.0;
    [unroll] for (int k = 0; k < 6; ++k)
    {
        float fk = (float)k;
        float off = fk * 0.317 + 0.21;
        float slant = 0.20 + 0.035 * sin(t * 0.05 + fk * 1.7);
        float x = uv.x * 1.45 + y * slant + off + sin(t * 0.07 + fk * 2.3) * 0.03;
        float w = 0.5 + 0.5 * sin(x * 6.0 + t * 0.09 + fk);
        float b = pow(saturate(w), 5.0);
        float shimmer = 0.72 + 0.28 * sin(t * 0.20 + fk * 1.9 + uv.x * 9.0);
        rays += b * shimmer * (0.65 + 0.35 * sin(fk * 3.1 + 1.0));
        rayWide += pow(saturate(w), 2.2);
    }
    rays /= 6.0; rayWide /= 6.0;
    float rayFade = (1.0 - smoothstep(0.0, 0.78, y)) * smoothstep(0.015, 0.10, y + 0.06);
    col += float3(0.42, 0.76, 0.78) * rays * 0.36 * rayFade;
    col += float3(0.10, 0.28, 0.36) * rayWide * 0.14 * rayFade;

    // ---- 水体中的漂浮雾团（体积感）
    float fog = fbm2(float2(q.x * 1.8 + t * 0.015, y * 3.2 - t * 0.010));
    col += float3(0.06, 0.15, 0.19) * smoothstep(0.42, 0.92, fog) * (1.0 - smoothstep(0.45, 0.95, y)) * 0.40;

    // ---- 远景礁石轮廓
    float floorBase = 0.818;
    float waves = 0.018 * sin(q.x * 2.4 + 0.6) + 0.010 * sin(q.x * 5.3 + 1.7)
                + 0.018 * (fbm2(float2(q.x * 2.1, 4.2)) - 0.5);
    float fy = floorBase + waves;
    float farRidge = 0.775 + 0.035 * vnoise(float2(q.x * 2.8 + 11.0, 1.3)) + 0.018 * sin(q.x * 8.0 + 2.0);
    float farRock = smoothstep(farRidge - 0.006, farRidge + 0.006, y)
                  * smoothstep(farRidge + 0.060, farRidge + 0.010, y);
    farRock *= smoothstep(0.35, 0.75, vnoise(float2(q.x * 5.2, 3.0)));
    col = lerp(col, float3(0.020, 0.060, 0.085), farRock * 0.55);

    // ---- 海床：沙丘明暗 + 波纹 + 砂砾 + 小石子
    float sand = smoothstep(fy - 0.004, fy + 0.004, y);
    float depthT = saturate((y - fy) / max(1.0 - fy, 0.001));
    float3 sandC = lerp(float3(0.34, 0.30, 0.22), float3(0.060, 0.070, 0.090), smoothstep(0.0, 1.0, depthT));
    float ripple = sin((q.x * 30.0 + depthT * 5.0) + sin(q.x * 7.0 + depthT * 12.0) * 1.6 + vnoise(q * 6.0) * 2.5);
    sandC *= 0.86 + 0.10 * ripple + 0.06 * sin(q.x * 9.0 + 1.2);
    float grain = hash21(floor(uv * res * 0.45));
    sandC += (grain - 0.5) * 0.055;
    float2 peb = q * 34.0;
    float2 pi = floor(peb);
    float2 pf = frac(peb) - 0.5;
    float ph = hash21(pi + 3.1);
    float pebble = step(0.955, ph) * smoothstep(0.24, 0.10,
                  length(pf + (float2(hash21(pi + 1.7), hash21(pi + 2.3)) - 0.5) * 0.28));
    sandC = lerp(sandC, float3(0.14, 0.15, 0.16), pebble * 0.55 * smoothstep(0.06, 0.20, depthT));
    col = lerp(col, sandC, sand);

    // ---- 焦散：水面折射光网随深度衰减，海床上更明显
    float2 cuv = q * 4.2 + float2(t * 0.05, t * 0.018);
    float c1 = 1.0 - abs(2.0 * vnoise(cuv) - 1.0);
    float c2 = 1.0 - abs(2.0 * vnoise(cuv * 1.9 + float2(3.0, t * 0.04)) - 1.0);
    float ca = pow(saturate(c1 * c2 * 1.55), 3.4);
    float caMask = (1.0 - y * 0.35) * (0.45 + 0.55 * smoothstep(0.1, 0.7, y));
    col += float3(0.20, 0.48, 0.46) * ca * 0.62 * caMask;
    col += float3(0.55, 0.78, 0.66) * ca * ca * 0.25 * sand;

    // ---- 悬浮微粒 / 海雪（三层视差，缓慢漂移）
    float snow = 0.0;
    [unroll] for (int l = 0; l < 3; ++l)
    {
        float fl = (float)l;
        float sc = 70.0 + fl * 55.0;
        float2 sp = q * sc + float2(sin(t * 0.11 + fl) * 0.6, t * (0.035 + 0.02 * fl));
        float2 gi = floor(sp);
        float2 gf = frac(sp) - 0.5;
        float hh = hash21(gi + fl * 17.3);
        float tw = 0.55 + 0.45 * sin(t * (0.7 + fl * 0.4) + hh * 40.0);
        float dotp = step(0.82, hh) * smoothstep(0.20, 0.02,
                     length(gf + (float2(hash21(gi + 1.1), hash21(gi + 2.7)) - 0.5) * 0.4));
        snow += dotp * tw * (0.22 + 0.10 * fl);
    }
    col += float3(0.72, 0.90, 0.92) * snow * (0.42 + 0.58 * saturate(1.0 - y * 0.6));

    // ---- 暗角与噪点
    float vig = 1.0 - 0.45 * smoothstep(0.30, 1.18, length((uv - 0.5) * float2(res.x / res.y, 1.0)));
    col *= vig;
    col += (hash21(uv * res + frac(t)) - 0.5) * (1.0 / 255.0);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 海底世界：鱼群 / 水草 / 气泡 / 鱼食
static const char* kPropVS = R"(
cbuffer Prop : register(b0) { float4 gP; };    // xy = 屏幕宽高, z = 时间

struct VSIn
{
    float2 corner : POSITION;
    float4 a : INSTA;   // xy=位置, z=半宽, w=半高
    float4 b : INSTB;   // rgb, w=朝向角
    float4 c : INSTC;   // x=类型, y=相位, z=透明度, w=物种/标记
};

struct PSIn
{
    float4 pos  : SV_Position;
    float2 loc  : TEXCOORD0;
    float4 col  : COLOR0;
    float4 info : TEXCOORD1;
};

PSIn VSMain(VSIn i)
{
    float cs = cos(i.b.w), sn = sin(i.b.w);
    float2 p = float2(i.corner.x * i.a.z, i.corner.y * i.a.w);
    float2 r = float2(p.x * cs - p.y * sn, p.x * sn + p.y * cs);
    float2 px = i.a.xy + r;

    PSIn o;
    o.pos  = float4(px.x / gP.x * 2.0 - 1.0, 1.0 - px.y / gP.y * 2.0, 0.0, 1.0);
    o.loc  = i.corner;
    o.col  = float4(i.b.rgb, i.b.w);
    o.info = i.c;
    return o;
}
)";

static const char* kPropPS = R"(
cbuffer Prop : register(b0) { float4 gP; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}
float vnoise2(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i), b = hash21(i + float2(1, 0));
    float c = hash21(i + float2(0, 1)), d = hash21(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

struct PSIn
{
    float4 pos  : SV_Position;
    float2 loc  : TEXCOORD0;
    float4 col  : COLOR0;
    float4 info : TEXCOORD1;
};

float4 PSMain(PSIn i) : SV_Target
{
    float  t     = gP.z;
    float  kind  = i.info.x;
    float  phase = i.info.y;
    float  alpha = i.info.z;
    float  flag  = i.info.w;
    float2 p     = i.loc;
    float3 rgb   = i.col.rgb;
    float  a     = 0.0;

    if (kind < 0.5)
    {
        // ---------- 鱼：程序化流线体（身体/尾柄/叉尾/背鳍/臀鳍/胸鳍/眼睛/鳃/条纹）
        float2 pp = p;
        if (cos(i.col.w) < 0.0) pp.y = -pp.y;          // 朝左时折回 y，鱼肚永远朝下
        float2 q  = float2(pp.x, pp.y * 0.72);

        float variant = flag;                           // 0 蓝吊 1 小丑鱼 2 银鱼 3 黄金蝶鱼 4 鲨鱼 5 金龙鱼
        float shark = (variant > 3.5 && variant < 4.5) ? 1.0 : 0.0;
        float sway = sin(t * 7.2 + phase);

        float yc = -0.015 * saturate(q.x * 0.5 + 0.5);   // 中轴微弯

        // ===== 身体：u=0 尾柄 → u=1 吻端，连续不开口
        float u  = (q.x + 0.60) / 1.46;
        float uc = saturate(u);
        float th = 0.315 * pow(sin(3.14159265 * pow(uc, 0.80)), 0.86)
                 + 0.050 * (1.0 - smoothstep(0.0, 0.30, uc));
        float yy  = q.y - yc;
        float n   = yy / max(th, 0.001);
        float bt  = yc + th;
        float bb  = yc - th;
        float body = (1.0 - smoothstep(th - 0.020, th + 0.020, abs(yy)))
                   * step(0.0, u) * step(u, 1.0);

        // ===== 尾鳍：叉尾 + 摆动
        float tb = -0.58 - q.x;
        float v  = saturate(tb / 0.44);
        float so = sway * 0.17 * v * v;
        float fh = 0.075 + 0.245 * pow(v, 0.85);
        float dy = abs(q.y - yc - so);
        float tbMax = 0.44 * (0.30 + 0.70 * pow(saturate(dy / max(fh, 0.001)), 0.85));
        float tail = (1.0 - smoothstep(fh - 0.028, fh + 0.008, dy))
                   * (1.0 - smoothstep(tbMax - 0.02, tbMax + 0.02, tb))
                   * step(0.0, tb);

        // ===== 背鳍
        float dtl = saturate((q.x + 0.26) / 0.60);
        float hf  = 0.150 * pow(sin(3.14159265 * dtl), 0.70) * (1.0 + 0.85 * shark) + 0.004;
        float dorsal = (1.0 - smoothstep(hf - 0.016, hf + 0.010, q.y - bt))
                     * step(bt - 0.02, q.y) * step(-0.26, q.x) * step(q.x, 0.34);

        // ===== 臀鳍
        float atl = saturate((q.x + 0.44) / 0.42);
        float anH = 0.100 * pow(sin(3.14159265 * atl), 0.70) + 0.003;
        float anal = (1.0 - smoothstep(anH - 0.014, anH + 0.008, bb - q.y))
                   * step(q.y, bb + 0.02) * step(-0.44, q.x) * step(q.x, -0.02);

        // ===== 胸鳍
        float2 pf = q - float2(0.26, -0.09);
        float pang = 0.50 + 0.40 * sin(t * 6.0 + phase);
        float2 pr = float2(pf.x * cos(pang) - pf.y * sin(pang),
                           pf.x * sin(pang) + pf.y * cos(pang));
        float pect = 1.0 - smoothstep(0.78, 1.0, length(pr / float2(0.165, 0.058)));

        float finCov = saturate(tail + dorsal + anal);
        float upn = saturate(n * 0.5 + 0.5);           // 0 腹 → 1 背

        // ===== 体色
        float3 bodyCol = rgb;
        if (variant > 3.5 && variant < 4.5)
        {
            // 鲨鱼：钢灰背 + 银白腹 + 深色背脊
            bodyCol = lerp(float3(0.20, 0.29, 0.38), float3(0.66, 0.77, 0.86),
                           smoothstep(0.05, 0.92, upn));
            bodyCol = lerp(bodyCol, float3(0.94, 0.97, 0.99), smoothstep(0.30, 0.0, n) * 0.92);
            bodyCol = lerp(bodyCol, float3(0.28, 0.38, 0.48), smoothstep(0.55, 1.0, upn) * 0.40);
        }
        else if (variant > 4.5)
        {
            // 金龙鱼：鎏金鳞片 + 流动高光
            bodyCol = lerp(float3(0.88, 0.30, 0.02), float3(1.0, 0.84, 0.22),
                           smoothstep(0.06, 0.88, upn));
            float shimmer = 0.5 + 0.5 * sin(q.x * 17.0 + q.y * 21.0 + t * 4.2 + phase);
            bodyCol += float3(0.32, 0.24, 0.05) * pow(shimmer, 6.0) * smoothstep(0.20, 0.95, upn);
            bodyCol = lerp(bodyCol, float3(1.0, 0.72, 0.28), smoothstep(0.32, 0.0, n) * 0.45);
        }
        else if (variant > 2.5)
        {
            // 黄金蝶鱼：亮黄渐变 + 眼后黑带 + 白腹 + 尾柄白斑
            bodyCol = lerp(float3(0.98, 0.62, 0.08), float3(1.0, 0.94, 0.34),
                           smoothstep(0.10, 0.90, upn));
            bodyCol = lerp(bodyCol, float3(1.0, 0.99, 0.88), smoothstep(0.18, 0.0, n) * 0.45);
            float bandX = 0.42 - 0.12 * n;
            float band = 1.0 - smoothstep(0.060, 0.085, abs(q.x - bandX));
            bodyCol = lerp(bodyCol, float3(0.045, 0.045, 0.060), band * 0.88);
            float tailSpot = smoothstep(0.12, 0.02, length(q - float2(-0.58, 0.02)));
            bodyCol = lerp(bodyCol, float3(1.0, 0.98, 0.92), tailSpot * 0.85);
        }
        else if (variant > 1.5)
        {
            // 银鱼群：银蓝渐变 + 侧线
            bodyCol = lerp(float3(0.30, 0.48, 0.62), float3(0.97, 0.99, 1.0),
                           smoothstep(0.08, 0.85, upn));
            float lat = 1.0 - smoothstep(0.010, 0.035, abs(yy + 0.02));
            bodyCol = lerp(bodyCol, float3(0.20, 0.44, 0.66), lat * 0.50);
        }
        else if (variant > 0.5)
        {
            bodyCol = lerp(float3(0.76, 0.16, 0.03), float3(1.0, 0.54, 0.11),
                           smoothstep(0.12, 0.95, upn));
        }
        else
        {
            bodyCol = lerp(float3(0.03, 0.18, 0.72), float3(0.34, 0.72, 1.0),
                           smoothstep(0.05, 0.95, upn));
            bodyCol = lerp(bodyCol, float3(0.02, 0.06, 0.35), smoothstep(0.72, 1.0, upn) * 0.60);
        }

        // ===== 小丑鱼白带（带黑描边）
        if (variant > 0.5 && variant < 1.5)
        {
            float3 white = float3(1.0, 0.97, 0.92);
            float3 edge  = float3(0.06, 0.03, 0.02);
            [unroll] for (int k = 0; k < 3; ++k)
            {
                float c = (k == 0) ? 0.30 : ((k == 1) ? -0.02 : -0.34);
                float w = (k == 0) ? 0.082 : ((k == 1) ? 0.098 : 0.072);
                float d = abs(q.x - c + (c > 0.0 ? 1.0 : -1.0) * 0.07 * n * n);
                float band = 1.0 - smoothstep(w - 0.015, w + 0.005, d);
                float brd  = 1.0 - smoothstep(0.008, 0.026, abs(d - w - 0.022));
                bodyCol = lerp(bodyCol, edge, brd * body * 0.90);
                bodyCol = lerp(bodyCol, white, band * body);
            }
        }

        // ===== 鳍色
        float3 finCol = bodyCol * 1.22 + float3(0.05, 0.06, 0.06);
        if (variant < 0.5)
        {
            finCol = lerp(float3(0.28, 0.60, 1.0), float3(1.0, 0.80, 0.15), tail);
        }
        else if (variant < 1.5)
        {
            finCol = float3(1.0, 0.48, 0.10);
        }
        else if (variant < 2.5)
        {
            finCol = lerp(float3(0.52, 0.70, 0.84), float3(0.95, 0.99, 1.0), 0.55);
        }
        else if (variant < 3.5)
        {
            // 黄金蝶鱼
            finCol = lerp(float3(1.0, 0.66, 0.14), float3(1.0, 0.94, 0.46), tail);
        }
        else if (variant < 4.5)
        {
            // 鲨鱼：深灰蓝鳍
            finCol = lerp(float3(0.24, 0.33, 0.43), float3(0.50, 0.60, 0.70), 0.55);
        }
        else
        {
            // 金龙鱼：焰红尾 + 金鳍
            finCol = lerp(float3(1.0, 0.42, 0.06), float3(1.0, 0.90, 0.46), tail);
        }

        float3 col = lerp(finCol, bodyCol, body);

        // ===== 体积：背侧光带 / 腹部提亮 / 轮廓压暗
        col += float3(0.13, 0.17, 0.20) * exp(-pow((n - 0.42) / 0.28, 2.0)) * body * 0.60;
        col += float3(0.05, 0.07, 0.08) * smoothstep(0.55, 1.0, -n) * body;
        col *= 1.0 - 0.30 * smoothstep(0.80, 0.99, abs(n)) * body;

        // ===== 鳞片细闪与侧线
        float scales = sin(q.x * 46.0 + phase) * sin(q.y * 34.0 + n * 6.0);
        col += float3(0.035, 0.045, 0.050) * scales * body * (0.30 + 0.25 * smoothstep(0.1, 0.9, upn));
        float lateral = 1.0 - smoothstep(0.0, 0.025, abs(yy + 0.02));
        col = lerp(col, col * 1.18 + float3(0.03, 0.04, 0.04), lateral * 0.35 * body);
        col += float3(0.05, 0.06, 0.07) * abs(sin(q.x * 55.0)) * finCov * 0.35;

        // ===== 鳃盖弧
        float2 gq = q - float2(0.24, -0.01);
        float gr = length(gq / float2(0.26, 0.30));
        float gill = (1.0 - smoothstep(0.00, 0.045, abs(gr - 1.0))) * step(0.06, gq.x) * body;
        col = lerp(col, col * 0.60, gill * 0.75);

        // ===== 嘴
        float mo = (1.0 - smoothstep(0.0, 0.022, abs(yy + 0.012)))
                 * smoothstep(0.76, 0.84, q.x) * body;
        col = lerp(col, col * 0.40, mo * 0.85);
        // 鲨鱼：锯齿白牙
        col = lerp(col, float3(0.97, 0.98, 1.0),
                   mo * shark * step(0.5, frac(q.x * 30.0)) * 0.85);

        // ===== 眼
        float2 ep = q - float2(0.525, 0.030);
        float er = length(ep);
        col = lerp(col, float3(0.96, 0.95, 0.90), (1.0 - smoothstep(0.040, 0.052, er)) * body);
        col = lerp(col, float3(0.03, 0.03, 0.05), (1.0 - smoothstep(0.024, 0.034, er)) * body);
        col = lerp(col, float3(1.0, 1.0, 1.0),
                   (1.0 - smoothstep(0.0, 0.014, length(ep - float2(-0.012, -0.014)))) * 0.90 * body);

        // ===== 胸鳍压在最上层
        col = lerp(col, bodyCol * 1.35 + float3(0.06, 0.08, 0.09), pect * 0.55);

        a   = saturate(body + finCov * 0.88);
        rgb = col;
    }
    else if (kind < 1.5)
    {
        // ---------- 气泡：圆环 + 双高光 + 淡折射内圈
        float r = length(p);
        float ring = smoothstep(0.64, 0.90, r) * smoothstep(1.0, 0.90, r);
        float inner = smoothstep(0.86, 0.60, r);
        float hl   = smoothstep(0.30, 0.0, length(p - float2(-0.30, -0.34)));
        float hl2  = smoothstep(0.13, 0.0, length(p - float2(0.34, 0.40)));
        float rim  = smoothstep(0.12, 0.0, abs(r - 0.88));
        a = ring * 0.72 + hl * 0.95 + hl2 * 0.45 + inner * 0.06;
        rgb = lerp(float3(0.50, 0.86, 1.0), float3(1.0, 1.0, 1.0), saturate(hl + hl2 * 0.6 + rim * 0.25));
    }
    else if (kind < 2.5)
    {
        // ---------- 水草：随高度摆动、顶端收窄，带叶脉和嫩尖
        float yy = saturate(0.5 - p.y * 0.5);           // 0 根部（下） 1 顶端（上）
        float swing = sin(t * 0.85 + phase + yy * 2.3) * 0.34
                    + sin(t * 1.7 + phase * 1.3 + yy * 4.1) * 0.08;
        float sway = swing * yy;
        float halfW = 0.95 * (1.0 - yy * 0.80) * (0.45 + 0.55 * sin(yy * 3.14));
        float dx = abs(p.x - sway);
        float body = smoothstep(halfW, halfW * 0.40, dx) * smoothstep(0.0, 0.12, yy);
        float vein = smoothstep(0.09, 0.0, abs(p.x - sway * 0.92)) * step(0.05, yy);
        float3 c = lerp(rgb * 0.42, rgb * 1.28, smoothstep(0.0, 0.85, yy));
        c = lerp(c, rgb * 1.22 + float3(0.05, 0.09, 0.04), smoothstep(0.65, 1.0, yy) * 0.45);
        c = lerp(c, c * 0.78, vein * 0.6);
        c += float3(0.04, 0.07, 0.04) * saturate(sin(yy * 14.0 + phase) * 0.5 + 0.5)
           * smoothstep(halfW, halfW * 0.2, dx) * 0.35;
        rgb = c;
        a = body * (0.84 + 0.16 * smoothstep(0.1, 0.9, yy));
    }
    else if (kind < 3.5)
    {
        // ---------- 鱼食：发光小颗粒
        float r = length(p);
        a = smoothstep(0.95, 0.30, r);
        rgb = float3(1.0, 0.82, 0.42) + float3(0.25, 0.16, 0.05) * smoothstep(0.6, 0.0, r);
        a *= 0.88 + 0.12 * sin(t * 6.0 + phase);
    }
    else if (kind < 4.5)
    {
        // ---------- 礁石：不规则轮廓 + 岩层纹理 + 顶部青苔
        float lump = 0.16 * sin(p.x * 3.2 + phase) + 0.12 * sin(p.y * 4.6 + phase * 2.0)
                   + 0.08 * sin((p.x + p.y) * 6.5 + phase * 0.7);
        float2 rp = float2(p.x * 0.92, (p.y + 0.12) * 1.05);
        float d = length(rp) - (0.78 + lump * 0.35);
        float mask = (1.0 - smoothstep(-0.05, 0.05, d)) * (1.0 - smoothstep(0.74, 0.96, p.y));
        float n = vnoise2(p * 3.1 + phase * 2.0);
        float light = saturate(0.62 - p.y * 0.36 - p.x * 0.22 + (n - 0.5) * 0.30);
        float3 col = rgb * (0.42 + 0.90 * light);
        float strata = sin(p.y * 16.0 + n * 5.0 + p.x * 2.5);
        col *= 0.90 + 0.10 * strata;
        float moss = smoothstep(0.30, 0.78, light)
                   * smoothstep(0.36, 0.66, n + 0.25 * sin(p.x * 5.0 + phase));
        col = lerp(col, float3(0.16, 0.36, 0.24) * (0.65 + 0.5 * light), moss * 0.55);
        col *= 1.0 - 0.32 * smoothstep(-0.10, 0.02, d);
        rgb = col;
        a = mask;
    }
    else if (kind < 5.5)
    {
        // ---------- 海扇珊瑚：扇形 + 放射/同心网状脉络 + 亮色尖端
        float2 v = float2(p.x, 0.92 - p.y);
        float r = length(v);
        float th = atan2(v.x, max(v.y, 0.001));
        float R = 1.15 + 0.10 * sin(th * 8.0 + phase) + 0.06 * sin(th * 17.0 + phase * 2.0)
                - 0.30 * pow(abs(th) / 1.3, 1.5);
        float inFan = step(0.0, v.y) * (1.0 - smoothstep(1.05, 1.30, abs(th)))
                    * (1.0 - smoothstep(R - 0.05, R + 0.04, r));
        float veins = abs(sin(th * 13.0 + sin(r * 5.0 + phase) * 0.8));
        float rings = abs(sin(r * 12.0 - abs(th) * 4.0 + phase * 0.6));
        float mesh = smoothstep(0.10, 0.36, min(veins, rings));
        float rib = smoothstep(0.72, 0.98, max(veins * 0.85, rings * 0.55));
        float3 col = lerp(rgb * 0.45, rgb * 1.25, smoothstep(0.05, R, r));
        col = lerp(col, rgb * 0.70, (1.0 - mesh) * 0.55);
        col += float3(0.30, 0.24, 0.20) * rib * 0.35 * smoothstep(0.2, R, r);
        col = lerp(float3(0.10, 0.14, 0.12), col, smoothstep(0.0, 0.18, r));
        col = lerp(col, float3(0.98, 0.94, 0.82), smoothstep(R * 0.86, R, r) * 0.28);
        rgb = col;
        a = inFan * (0.58 + 0.42 * mesh);
    }
    else if (kind < 6.5)
    {
        // ---------- 海星：五角星 + 中脊 + 斑点
        float ang = atan2(p.y, p.x);
        float rr = length(p);
        float l5 = abs(cos(ang * 2.5));
        float R = 0.30 + 0.62 * pow(l5, 1.45);
        float mask = 1.0 - smoothstep(R - 0.045, R + 0.02, rr);
        float ridge = pow(l5, 5.0) * smoothstep(R, 0.15, rr) * smoothstep(0.05, 0.30, rr);
        float3 col = rgb * (0.70 + 0.55 * ridge);
        float light = saturate(0.60 - p.y * 0.25 - p.x * 0.18 + ridge * 0.25);
        col = lerp(col * 0.55, col * 1.28 + float3(0.06, 0.04, 0.03), light);
        float cen = smoothstep(0.26, 0.12, rr);
        col = lerp(col, rgb * 1.30 + float3(0.10, 0.07, 0.05), cen * 0.55);
        float spots = step(0.80, hash21(floor(p * 11.0) + phase));
        col += float3(0.22, 0.16, 0.10) * spots * smoothstep(R, 0.1, rr) * 0.45;
        col *= 1.0 - 0.30 * smoothstep(R - 0.14, R, rr);
        rgb = col;
        a = mask;
    }
    else if (kind < 7.5)
    {
        // ---------- 贝壳：扇贝纹 + 生长环
        float2 hinge = float2(0.0, 0.72);
        float2 v = float2(p.x, hinge.y - p.y);
        float r = length(v);
        float th = atan2(v.x, max(v.y, 0.001));
        float lim = 1.10 * (1.0 - 0.10 * abs(th)) + 0.035 * sin(th * 24.0);
        float inside = step(0.0, v.y) * (1.0 - smoothstep(0.95, 1.18, abs(th)))
                     * (1.0 - smoothstep(lim - 0.04, lim + 0.02, r));
        float ribs = 0.5 + 0.5 * sin(th * 32.0 + phase);
        float rings = 0.5 + 0.5 * sin(r * 22.0 + phase * 0.5);
        float3 col = rgb * (0.72 + 0.32 * ribs + 0.10 * rings);
        col = lerp(col, float3(1.0, 0.98, 0.92), smoothstep(0.78, 1.0, r / lim) * 0.35);
        float hingeShade = smoothstep(0.22, 0.0, length(p - hinge));
        col = lerp(col, col * 0.55, hingeShade * 0.6);
        rgb = col;
        a = inside;
    }
    else if (kind < 8.5)
    {
        // ---------- 水母：脉动伞盖 + 内发光 + 细长触手
        float pulse = sin(t * 1.6 + phase);
        float sx = 1.0 / (0.92 + 0.10 * pulse);
        float2 bp = float2(p.x * sx, p.y + 0.16);
        float2 bq = float2(bp.x / 0.86, (bp.y + 0.26) / 0.58);
        float dd = length(bq);
        float skirtLine = 0.10 + 0.06 * sin(bp.x * 11.0 + t * 2.2 + phase) * (1.0 + 0.5 * pulse);
        float domeMask = (1.0 - smoothstep(0.94, 1.04, dd))
                       * (1.0 - smoothstep(skirtLine + 0.04, skirtLine - 0.02, bp.y));
        float rim = smoothstep(0.72, 0.96, dd) * (1.0 - smoothstep(0.96, 1.04, dd));
        float3 col = rgb * (0.55 + 0.45 * (1.0 - saturate((bp.y + 0.7) / 1.0)));
        col += float3(0.18, 0.20, 0.22) * rim * 0.8;
        float innerGlow = smoothstep(0.45, 0.0, length(bp - float2(-0.18, -0.28))) * 0.35;
        col += rgb * innerGlow;
        float arcs = 0.5 + 0.5 * sin(dd * 22.0 - t * 2.0);
        col += rgb * 0.10 * arcs * domeMask;
        float alphaJ = domeMask * (0.24 + 0.30 * rim + 0.18 * innerGlow);
        float below = saturate((p.y - 0.02) / 0.95);
        [unroll] for (int k = 0; k < 5; ++k)
        {
            float fk = (float)k - 2.0;
            float xc = fk * 0.17 * (0.85 + 0.15 * (0.5 + 0.5 * pulse));
            float sway = sin(t * 1.9 + phase + fk * 1.3 + p.y * 5.5) * 0.12 * below;
            float tx = abs(p.x - xc * (1.0 - below * 0.35) - sway);
            float tw = 0.030 * (1.0 - 0.55 * below) + 0.008;
            float tent = smoothstep(tw, tw * 0.25, tx) * smoothstep(0.05, 0.22, p.y)
                       * (1.0 - smoothstep(0.72, 0.98, p.y));
            col = lerp(col, rgb * 1.20 + float3(0.10, 0.10, 0.12), tent * 0.65);
            alphaJ = max(alphaJ, tent * 0.52);
        }
        rgb = col;
        a = alphaJ;
    }
    else if (kind < 9.5)
    {
        // ---------- 捕鱼炮管：流线型深蓝金属炮身 + 立体金箍 + 能量导槽 + 发光炮口
        float2 q = p;
        float u = saturate(q.x * 0.5 + 0.5);                 // 0 尾部 → 1 炮口
        float taper = lerp(0.80, 0.54, u) + 0.05 * smoothstep(0.70, 0.84, q.x);   // 炮口处略微外扩
        float side  = smoothstep(taper, taper - 0.10, abs(q.y));
        float front = 1.0 - smoothstep(0.93, 0.995, q.x);
        // 尾端整圆收口（半椭圆）
        float rearRound = 1.0;
        if (q.x < -0.82) {
            float2 cq = float2((q.x + 0.82) / 0.18, q.y / max(taper, 0.001));
            rearRound = 1.0 - smoothstep(0.92, 1.01, length(cq));
        }
        float body = side * front * rearRound;

        float n = clamp(q.y / max(taper, 0.001), -1.0, 1.0);  // 横截面坐标：-1 上缘 → +1 下缘
        float diff = saturate(0.56 - 0.62 * n);
        float spec = exp(-pow((n + 0.44) / 0.17, 2.0));       // 顶部纵向高光带
        float3 cDeep = float3(0.020, 0.085, 0.190);
        float3 cMid  = float3(0.075, 0.330, 0.660);
        float3 cLit  = float3(0.360, 0.760, 1.000);
        float3 col = lerp(cDeep, cMid, diff) + cLit * spec * 0.78;
        // 下缘环境反光 + 上缘暗边（圆柱体积感）
        col += float3(0.48, 0.34, 0.12) * smoothstep(0.42, 0.95, n) * 0.30;
        col *= 0.74 + 0.26 * smoothstep(1.0, 0.60, abs(n));
        // 金属拉丝细纹
        col *= 0.95 + 0.07 * (0.5 + 0.5 * sin(q.x * 44.0 + n * 10.0));

        // 金色箍环用圆柱明暗
        float gLit = saturate(0.46 - 0.58 * n);
        float3 goldCol = lerp(float3(0.34, 0.17, 0.025), float3(0.90, 0.62, 0.15), gLit);
        goldCol += float3(1.00, 0.94, 0.64) * exp(-pow((n + 0.40) / 0.20, 2.0)) * 0.85;
        goldCol *= 0.78 + 0.22 * smoothstep(1.0, 0.55, abs(n));

        // 面板接缝（细暗线）
        float seam = (1.0 - smoothstep(0.006, 0.020, abs(q.x + 0.30)))
                   + (1.0 - smoothstep(0.006, 0.020, abs(q.x - 0.48)));
        col *= 1.0 - 0.38 * saturate(seam);

        // 三枚金箍：炮口粗箍 / 中部细环 / 尾部箍
        [unroll] for (int k = 0; k < 3; ++k)
        {
            float cxr = (k == 0) ? 0.78 : ((k == 1) ? 0.14 : -0.72);
            float cw  = (k == 0) ? 0.105 : ((k == 1) ? 0.040 : 0.062);
            float d   = abs(q.x - cxr);
            float band  = 1.0 - smoothstep(cw - 0.012, cw + 0.012, d);
            float edgeG = 1.0 - smoothstep(0.006, 0.024, abs(d - (cw + 0.020)));
            col = lerp(col, col * 0.30, edgeG * 0.75);
            col = lerp(col, goldCol, band);
        }

        // 侧面能量导槽：深色凹槽 + 呼吸青光
        float slitY = q.y - 0.085;
        float slX = clamp(q.x, -0.58, 0.60);
        float slD = length(float2(q.x - slX, slitY * 1.55));
        float slGroove = 1.0 - smoothstep(0.085, 0.135, slD);
        float slCore   = 1.0 - smoothstep(0.030, 0.065, slD);
        col = lerp(col, float3(0.010, 0.040, 0.075), slGroove * 0.85);
        float pulse = 0.80 + 0.20 * sin(t * 4.6 + phase);
        col = lerp(col, float3(0.55, 0.95, 1.00) * pulse, slCore);
        col += float3(0.16, 0.58, 0.92) * exp(-slD * slD * 46.0) * 0.50 * body;

        // 炮口端面：金唇 + 深色内腔 + 发光能量核
        float2 me = float2((q.x - 0.915) / 0.080, q.y / max(taper * 0.90, 0.001));
        float mr = length(me);
        float mFace = 1.0 - smoothstep(0.94, 1.05, mr);
        float mLip  = mFace * smoothstep(0.54, 0.70, mr);
        float mCav  = 1.0 - smoothstep(0.58, 0.72, mr);
        float2 mc = float2((q.x - 0.915) / 0.048, q.y / max(taper * 0.58, 0.001));
        float mCore = 1.0 - smoothstep(0.18, 0.95, length(mc));
        float mPulse = 0.78 + 0.22 * sin(t * 5.2 + phase);
        col = lerp(col, goldCol, mLip * 0.96);
        float3 cavCol = lerp(float3(0.015, 0.070, 0.130), float3(0.42, 0.92, 1.00) * mPulse, saturate(mCore));
        col = lerp(col, cavCol, mCav);

        rgb = col;
        a = body;
    }
    else if (kind < 10.5)
    {
        // ---------- 炮台底座：暗钢托盘 + 立体金圈铆钉 + 珐琅蓝穹顶 + 脉动能量核
        float2 q = p;
        // 外圈金环
        float2 e1 = float2(q.x / 0.93, (q.y - 0.17) / 0.79);
        float r1 = length(e1);
        float ringOut = 1.0 - smoothstep(0.955, 1.015, r1);
        // 内层暗钢座
        float2 e2 = float2(q.x / 0.80, (q.y - 0.13) / 0.66);
        float r2 = length(e2);
        float deck = 1.0 - smoothstep(0.955, 1.005, r2);
        // 中央蓝穹顶
        float2 e3 = float2(q.x / 0.69, (q.y - 0.08) / 0.535);
        float r3 = length(e3);
        float dome = 1.0 - smoothstep(0.955, 1.005, r3);

        // 底座投影
        float sh = 1.0 - smoothstep(0.45, 1.0, length(float2(q.x / 0.99, (q.y - 0.66) / 0.37)));
        float3 col = float3(0.004, 0.022, 0.045);
        a = sh * 0.55;

        // ---- 外圈金环（立体斜边 + 左上高光 + 12 颗铆钉）
        float litG = saturate(0.55 - 0.62 * e1.y - 0.34 * e1.x);
        float3 gold = lerp(float3(0.30, 0.15, 0.025), float3(0.90, 0.64, 0.18), litG);
        gold += float3(1.00, 0.95, 0.68) * pow(saturate(1.0 - abs(e1.y + 0.62) * 1.8), 4.0) * 0.50;
        gold *= 1.0 - 0.42 * smoothstep(0.935, 1.00, r1);
        gold += float3(0.55, 0.46, 0.26) * exp(-pow((r1 - 0.86) / 0.055, 2.0)) * 0.45 * smoothstep(0.25, -0.65, e1.y);
        col = lerp(col, gold, ringOut);
        a = max(a, ringOut);

        float ang1 = atan2(e1.y, e1.x);
        float da = abs(frac(ang1 * 12.0 / 6.2831853 + 0.5) - 0.5) * 6.2831853 / 12.0;
        float rvD = length(float2(da * 0.92, r1 - 0.895));
        float rv = (1.0 - smoothstep(0.030, 0.052, rvD)) * ringOut;
        col = lerp(col, float3(0.24, 0.12, 0.02), rv * 0.85);
        col += float3(1.0, 0.90, 0.58) * (1.0 - smoothstep(0.0, 0.030, length(float2(da * 0.92 + 0.014, r1 - 0.882)))) * 0.55 * ringOut;

        // ---- 暗钢内座（车削细纹 + 内沿高光）
        float litS = saturate(0.52 - 0.58 * e2.y - 0.30 * e2.x);
        float3 steel = lerp(float3(0.015, 0.055, 0.105), float3(0.075, 0.215, 0.38), litS);
        steel *= 0.82 + 0.18 * (0.5 + 0.5 * sin(atan2(e2.y, e2.x) * 24.0));
        float groove = 1.0 - smoothstep(0.030, 0.085, abs(r2 - 0.905));
        steel *= 1.0 - 0.55 * groove;
        steel += float3(0.22, 0.42, 0.62) * exp(-pow((r2 - 0.86) / 0.035, 2.0)) * 0.40 * smoothstep(0.10, -0.55, e2.y);
        col = lerp(col, steel, deck);
        a = max(a, deck);

        // ---- 珐琅蓝穹顶：径向明暗 + 玻璃反光弧 + 细金边
        float litD = saturate(0.58 - 0.52 * e3.y - 0.36 * e3.x);
        float3 blue = lerp(float3(0.010, 0.055, 0.140), float3(0.060, 0.330, 0.700), litD);
        blue += float3(0.16, 0.50, 0.86) * pow(saturate(0.55 - e3.y * 0.7 - e3.x * 0.35), 3.0) * 0.55;
        float glossR = exp(-pow((r3 - 0.66) / 0.075, 2.0));
        float glossM = smoothstep(0.05, -0.55, e3.y) * smoothstep(0.25, -0.45, e3.x);
        blue += float3(0.52, 0.80, 1.00) * glossR * glossM * 0.42;
        float trim = (1.0 - smoothstep(0.955, 1.005, r3)) * smoothstep(0.855, 0.91, r3);
        blue = lerp(blue, gold, trim * 0.90);
        blue *= 1.0 - 0.30 * smoothstep(0.80, 1.0, r3);
        col = lerp(col, blue, dome);
        a = max(a, dome);

        // ---- 能量核心：金属镶座 + 脉动青蓝宝石 + 旋纹 + 高光
        float2 gq = float2(q.x / 0.285, (q.y - 0.035) / 0.245);
        float gr = length(gq);
        float gBezel = 1.0 - smoothstep(0.98, 1.06, gr);
        float gGold  = gBezel * smoothstep(0.76, 0.86, gr);
        float gOrb   = 1.0 - smoothstep(0.74, 0.84, gr);
        float gGa = atan2(gq.y, gq.x);
        float gLit = saturate(0.55 - 0.55 * gq.y - 0.30 * gq.x);
        float3 gbCol = lerp(float3(0.32, 0.16, 0.03), float3(0.98, 0.78, 0.30), gLit);
        col = lerp(col, float3(0.010, 0.045, 0.080), gBezel * 0.90);
        col = lerp(col, gbCol, gGold);
        float pulse = 0.84 + 0.16 * sin(t * 2.8 + phase);
        float swirl = 0.5 + 0.5 * sin(gGa * 3.0 + gr * 8.0 - t * 3.2);
        float3 orb = lerp(float3(0.10, 0.62, 0.95), float3(0.72, 0.98, 1.00), saturate(1.15 - gr * 1.05));
        orb += float3(0.25, 0.55, 0.55) * swirl * 0.30;
        orb *= pulse;
        float glint = 1.0 - smoothstep(0.05, 0.22, length(gq - float2(-0.28, -0.30)));
        orb += float3(0.75, 0.90, 1.00) * glint * 0.65;
        col = lerp(col, orb, gOrb);
        // 核心外溢光 + 穹顶扩散能量环
        col += float3(0.16, 0.62, 0.96) * exp(-gr * gr * 2.6) * 0.42 * dome;
        float ripT = frac(t * 0.30);
        float ripR = 0.44 + ripT * 0.56;
        float rip = (1.0 - smoothstep(0.030, 0.075, abs(r3 - ripR))) * (1.0 - ripT) * dome;
        col += float3(0.30, 0.82, 1.00) * rip * 0.42;

        rgb = col;
        a = saturate(a);
    }
    else if (kind < 11.5)
    {
        // ---------- 渔网：金绳外圈 + 发光网眼 + 径向筋
        float r = length(p);
        float ang = atan2(p.y, p.x);
        float cells = lerp(3.2, 5.2, flag);
        float ca = cos(phase), sa = sin(phase);
        float2 q = float2(p.x * ca - p.y * sa, p.x * sa + p.y * ca);
        float l1 = abs(frac(q.x * cells + 0.5) - 0.5);
        float l2 = abs(frac(q.y * cells + 0.5) - 0.5);
        float mesh = smoothstep(0.075, 0.025, min(l1, l2)) * (1.0 - smoothstep(0.80, 0.98, r));
        float ringIn = 1.0 - smoothstep(0.045, 0.10, abs(r - 0.58));
        float rim  = smoothstep(0.78, 0.86, r) * (1.0 - smoothstep(0.95, 1.03, r));
        float rope = 0.5 + 0.5 * sin(ang * 16.0 + phase * 2.0);
        float3 rimCol  = lerp(float3(0.78, 0.52, 0.14), float3(1.0, 0.95, 0.66), rope);
        float3 meshCol = lerp(float3(0.55, 0.92, 1.0), float3(1.0, 1.0, 1.0), 0.35 + 0.35 * rope);
        float3 col = rimCol * rim;
        col = lerp(col, meshCol, saturate(mesh + ringIn * 0.62));
        float glow = exp(-pow((r - 0.88) / 0.12, 2.0)) * 0.55 + exp(-r * r * 2.2) * 0.18;
        col += float3(0.30, 0.78, 1.0) * glow;
        rgb = col;
        a = saturate(rim * 0.98 + mesh * 0.80 + ringIn * 0.55 + glow * 0.60)
          * (1.0 - smoothstep(1.0, 1.08, r));
    }
    else if (kind < 12.5)
    {
        // ---------- 准星：旋转刻线环
        float ca = cos(phase), sa = sin(phase);
        float2 q = float2(p.x * ca - p.y * sa, p.x * sa + p.y * ca);
        float r = length(p);
        float ring = 1.0 - smoothstep(0.035, 0.075, abs(r - 0.58));
        float tick = max(
            (1.0 - smoothstep(0.030, 0.065, abs(q.x))) * step(0.68, abs(q.y)) * step(abs(q.y), 0.96),
            (1.0 - smoothstep(0.030, 0.065, abs(q.y))) * step(0.68, abs(q.x)) * step(abs(q.x), 0.96));
        float dotc = 1.0 - smoothstep(0.06, 0.11, r);
        float m = saturate(max(max(ring, tick), dotc));
        rgb = lerp(rgb, float3(1.0, 1.0, 1.0), dotc * 0.8);
        a = m * 0.85;
    }
    else if (kind < 13.5)
    {
        // ---------- 金币：旋转厚边 + 鱼形压印 + 流光
        float spinX = 0.28 + 0.72 * abs(cos(t * 4.2 + phase));
        float2 q = float2(p.x / max(spinX, 0.22), p.y);
        float r = length(q);
        float coin = 1.0 - smoothstep(0.86, 0.93, r);
        float rim  = smoothstep(0.66, 0.74, r);
        float shade = saturate(0.58 - q.y * 0.72);
        float3 col = lerp(float3(0.86, 0.55, 0.08), float3(1.0, 0.94, 0.58), shade);
        col = lerp(col, lerp(float3(0.78, 0.46, 0.05), float3(1.0, 0.88, 0.42), shade), rim * 0.65);
        col = lerp(col, float3(0.70, 0.42, 0.06), (1.0 - smoothstep(0.03, 0.07, abs(r - 0.62))) * 0.55);
        // 小鱼压印
        float fb = 1.0 - smoothstep(0.84, 1.0, length(float2((q.x + 0.07) / 0.36, q.y / 0.24)));
        float ft = 1.0 - smoothstep(0.80, 1.0, length(float2((q.x + 0.40) / 0.22, q.y / 0.28)));
        col = lerp(col, float3(0.74, 0.44, 0.06), saturate(max(fb, ft)) * 0.85);
        // 流光
        float shine = exp(-pow((q.x * 0.8 + q.y * 0.5 - 0.55) / 0.14, 2.0)) * 0.55;
        col += float3(0.55, 0.50, 0.30) * shine;
        rgb = col;
        a = coin;
    }
    else if (kind < 14.5)
    {
        // ---------- 星芒：十字闪光
        float2 q = abs(p);
        float sp = exp(-q.x * 10.0) * exp(-q.y * 2.4) + exp(-q.y * 10.0) * exp(-q.x * 2.4);
        float core = exp(-dot(p, p) * 12.0);
        rgb = lerp(rgb, float3(1.0, 1.0, 1.0), core * 0.85) * 1.12;
        a = saturate(sp * 1.1 + core * 0.9);
    }
    else if (kind < 15.5)
    {
        // ---------- 柔影：椭圆软阴影（炮台落地投影）
        float r = length(p);
        rgb = float3(0.004, 0.020, 0.040);
        a = (1.0 - smoothstep(0.35, 1.0, r)) * 0.62;
    }
    else if (kind < 16.5)
    {
        // ---------- 柔光：径向渐变能量光晕（炮台底座外溢辉光）
        float r = length(p);
        float g = exp(-r * r * 3.2) * (1.0 - smoothstep(0.90, 1.02, r));
        float pulse = 0.84 + 0.16 * sin(t * 2.2 + phase);
        rgb = rgb * (0.85 + 0.35 * exp(-r * r * 9.0));
        a = g * 0.58 * pulse;
    }
    else
    {
        a = 0.0;                 // 未知类型：透明
    }

    return float4(rgb, saturate(a) * alpha);
}
)";

// ---------------------------------------------------------------- 星云磁场壁纸
// 紫色深空：多层紫罗兰 / 粉紫星云团 + 暗尘带 + 柔和星云核心 + 稀疏星点 + 漂浮星尘
// 无任何线条元素；星云仅极缓慢漂移与呼吸，鼠标处亮起柔和紫粉光晕
// gM: xy = 鼠标 uv（y=0 顶）, z = 鼠标在画面内, w = 密度
static const char* kNebulaBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };   // gP: xy = 屏幕宽高, z = 时间(秒)

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(127.1, 311.7));
    p += dot(p, p + 34.23);
    return frac(p.x * p.y);
}

float2 hash22(float2 p)
{
    float n = frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
    float m = frac(sin(dot(p, float2(269.5, 183.3))) * 43758.5453);
    return float2(n, m);
}

float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.07 + float2(7.3, 13.1); a *= 0.5; }
    return v;
}

float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.05 + float2(11.7, 5.9); a *= 0.5; }
    return v;
}

float fbm5(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 5; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.1, 17.3); a *= 0.5; }
    return v;
}

// 一层星点：圆润亮核 + 柔光晕，仅极缓慢的亮度起伏；光晕限制在网格内避免方块边
float3 starLayer(float2 uvp, float aspect, float scale, float thresh, float t, float2 seed, float dens)
{
    float2 sp = float2(uvp.x * aspect, uvp.y) * scale;
    float2 gi = floor(sp);
    float2 gf = frac(sp) - 0.5;
    float  h  = hash21(gi + seed);
    float2 r  = hash22(gi + seed + 3.7);
    float  on = step(thresh - 0.015 * saturate(dens - 1.0), h);
    float2 off = (r - 0.5) * 0.44;
    float  d   = length(gf - off);
    float  tw  = 0.86 + 0.14 * sin(t * (0.22 + r.x * 0.30) + r.y * 62.83);
    float  rad = 0.060 + 0.050 * r.x;
    float  core = saturate(1.0 - d / rad);
    float  halo = saturate(1.0 - d / (0.15 + 0.12 * r.y));
    float  b    = core * core * core * 1.60 + halo * halo * halo * 0.20;
    float3 tint = lerp(float3(0.82, 0.76, 1.00), float3(1.00, 0.84, 0.96), r.x);
    tint = lerp(tint, float3(0.72, 0.86, 1.00), step(0.86, r.y) * 0.65);
    return on * b * tw * tint;
}

// 一层漂浮星尘：随宇宙风缓慢漂移、明暗闪烁
float3 dustLayer(float2 q, float T, float scale, float speed, float dens, float2 seed)
{
    float2 sp = q * scale;
    sp.x += T * speed;
    sp.y += T * speed * 0.35;
    float2 gi = floor(sp);
    float2 gf = frac(sp) - 0.5;
    float2 r  = hash22(gi + seed);
    float  h  = hash21(gi + seed * 1.7 + 2.3);
    float  on = step(0.900 - 0.045 * clamp(dens, 0.3, 2.2), h);
    float2 off = (r - 0.5) * 0.44;
    float  d   = length(gf - off);
    float  rad = 0.035 + 0.045 * r.x;
    float  g   = saturate(1.0 - d / rad);
    float  gl  = saturate(1.0 - d / (0.13 + 0.06 * r.y));
    float  blink = 0.55 + 0.45 * sin(T * (0.35 + r.y * 0.5) + r.x * 40.0);
    float3 tint = lerp(float3(0.80, 0.58, 1.00), float3(1.00, 0.70, 0.92), r.y);
    return tint * (g * g * 0.28 + gl * gl * gl * 0.07) * blink * on;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y - 0.5);
    float  dens = clamp(gM.w, 0.05, 3.0);
    float  mAct = gM.z;
    float2 mo   = float2((gM.x - 0.5) * asp, gM.y - 0.5);
    float  md   = length(q - mo);
    float  mGlow = exp(-md * 2.25) * mAct;

    // 极缓慢的整体呼吸与漂移
    float  breathe = 0.92 + 0.08 * sin(T * 0.11);
    float2 drift = float2(0.012, -0.007) * T;

    // ---- 深空底色：墨紫 → 靛紫，中心略亮
    float  rad0 = length(q);
    float3 col = lerp(float3(0.018, 0.008, 0.042), float3(0.080, 0.026, 0.150), saturate(1.0 - rad0 * 0.85));
    col = lerp(col, float3(0.052, 0.014, 0.088), smoothstep(0.55, 1.0, saturate(rad0 * 0.75)));

    // ---- 斜向银河带：柔和基底
    float  bandD = q.y - 0.42 * q.x - 0.02;
    float  band  = exp(-bandD * bandD * 7.0);
    col += float3(0.16, 0.055, 0.28) * band * 0.35;

    // ---- 星云团：域扭曲分形云层（缓慢漂移，不形成线条）
    float2 wp = q * float2(1.15, 1.45);
    float2 w1 = float2(fbm3(wp * 1.25 + drift + float2(0.0, 0.3)),
                       fbm3(wp * 1.25 + drift + float2(5.2, 1.7)));
    float2 qw = wp + (w1 - 0.5) * 0.85;
    float  nA = fbm5(qw * 1.55 + drift * 0.6 + float2(1.3, 0.7));
    float  nB = fbm4(qw * 2.65 - drift * 0.8 + float2(7.9, 3.1));
    float  nC = fbm4(qw * 1.15 + float2(3.4, 8.2));       // 暗尘带

    float  cloud = smoothstep(0.36, 0.80, nA);
    float  wisp  = smoothstep(0.44, 0.86, nB);
    float  fine  = smoothstep(0.55, 0.92, nA * 0.6 + nB * 0.55);

    // 云体配色：深紫罗兰 → 品紫 → 粉紫高光
    float3 neb = lerp(float3(0.20, 0.075, 0.42), float3(0.52, 0.19, 0.78), wisp);
    neb = lerp(neb, float3(0.86, 0.42, 0.92), fine * 0.55);
    neb += float3(0.95, 0.34, 0.72) * smoothstep(0.72, 0.98, nB) * smoothstep(0.30, 0.75, nA) * 0.22;

    // 暗尘：把云撕出层次
    float  dust = smoothstep(0.58, 0.86, nC);
    neb *= 1.0 - 0.62 * dust;

    float  nebMask = cloud * (0.52 + 0.58 * band) * (1.0 + 0.42 * mGlow);
    col += neb * nebMask * breathe * 1.05;

    // ---- 星云核心：柔和紫白光晕（无星芒、无线条），缓慢呼吸
    float2 corePos = float2(-0.16, 0.02) + float2(0.010, -0.006) * sin(T * 0.07);
    float  cr = length(q - corePos);
    float  pulse = 0.92 + 0.08 * sin(T * 0.21);
    col += float3(0.34, 0.20, 0.78) * exp(-cr * 2.3) * 0.30 * breathe;
    col += float3(0.72, 0.50, 1.00) * exp(-cr * 4.6) * 0.26 * pulse;
    col += float3(0.95, 0.90, 1.00) * exp(-cr * 11.0) * 0.34 * pulse;

    // 第二团粉紫辉光，增加纵深
    float2 p2c = float2(0.30, -0.14);
    float  cr2 = length(q - p2c);
    col += float3(0.70, 0.22, 0.64) * exp(-cr2 * 3.0) * 0.16 * (0.9 + 0.1 * sin(T * 0.17 + 1.7));

    // ---- 鼠标：柔和紫粉光晕，轻轻照亮附近星云
    col += float3(0.64, 0.36, 1.00) * mGlow * 0.22;

    // ---- 星点（三层，稀疏）+ 两层漂浮星尘
    col += starLayer(uv, asp, 150.0, 0.955, T, float2(0.0, 0.0),   dens) * 0.90;
    col += starLayer(uv, asp, 72.0,  0.980, T, float2(71.3, 19.4), dens) * 1.25;
    col += starLayer(uv, asp, 38.0,  0.990, T, float2(17.9, 53.6), dens) * 1.35;
    col += dustLayer(q, T, 11.0, 0.016, dens, float2(3.7, 8.1))  * 0.55;
    col += dustLayer(q, T, 6.2,  0.010, dens, float2(21.4, 4.9)) * 0.75;

    // ---- 暗角 + 静态细颗粒 + 柔和色调映射
    float vig = length((uv - 0.5) * float2(asp, 1.0)) / (0.5 * length(float2(asp, 1.0)));
    col *= 1.0 - 0.55 * smoothstep(0.30, 1.02, vig);
    col += (hash21(i.pos.xy) - 0.5) * (1.2 / 255.0);
    col = col / (1.0 + 0.16 * col);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 极光雪原
// 深蓝极光夜空：多层帘幕（绿松石底边 + 垂直光丝 + 蓝紫长尾）+ 星空 + 三层雪山 + 冰湖倒影 + 飘雪
// gM: xy = 鼠标 uv（y=0 顶）, z = 鼠标在画面内, w = 密度
static const char* kAuroraBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float2 hash22(float2 p)
{
    float n = frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
    float m = frac(sin(dot(p, float2(269.5, 183.3))) * 43758.5453);
    return float2(n, m);
}

float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

// 极光帘幕：4 条不同高度 / 色调的褶皱光幕
float3 AuroraCurtains(float2 q, float uvY, float T, float mGlow)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    [unroll] for (int k = 0; k < 4; ++k)
    {
        float fk = (float)k;
        float baseY  = (k == 0) ? 0.285 : ((k == 1) ? 0.145 : ((k == 2) ? 0.455 : 0.360));
        float ampAmp = (k == 0) ? 0.075 : ((k == 1) ? 0.048 : ((k == 2) ? 0.038 : 0.085));
        float x  = q.x;
        float yc = baseY
                 + ampAmp * sin(x * 1.75 + T * 0.042 + fk * 2.1)
                 + ampAmp * 0.45 * sin(x * 4.3 - T * 0.030 + fk * 3.7)
                 + 0.065 * (fbm3(float2(x * 1.20 + fk * 9.0, fk * 4.0 + T * 0.016)) - 0.5)
                 + 0.030 * mGlow;
        float dy = yc - uvY;              // >0 位于帘幕上沿之上
        // 幕布褶皱：垂直光柱随高度扭动，避免规则条纹
        float fold = sin(x * 3.0 + fk * 2.0 + T * 0.035) * 0.085
                   + sin(x * 6.8 + fk * 4.0 - T * 0.045) * 0.030;
        float sx = x * 4.4 + fk * 13.0 + dy * (2.4 + 0.7 * sin(x * 2.3 + fk * 1.3 + T * 0.03)) + fold;
        float r1 = vnoise(float2(sx * 6.5 + T * 0.10, fk * 5.3));
        float r2 = vnoise(float2(sx * 15.0 - T * 0.15, fk * 2.7 + 3.1));
        float r3 = vnoise(float2(sx * 31.0 + T * 0.21, fk * 8.1 + 7.7));
        float rays = pow(saturate(r1 * 0.58 + r2 * 0.40 + r3 * 0.18), 1.65);
        rays *= 0.50 + 0.50 * vnoise(float2(sx * 2.1 + T * 0.04, fk * 3.3));

        // 垂直轮廓：锐利发光底边 + 向上长尾 + 下方轻微渗光
        float above = (dy >= 0.0) ? exp(-dy * (2.7 + 1.1 * fk)) : 0.0;
        float below = (dy < 0.0) ? exp(dy * 40.0) : 0.0;
        float edge  = exp(-abs(dy) * 46.0);
        float prof  = (above * 0.85 + below * 0.18 + edge * 1.05) * rays;
        prof *= smoothstep(-0.035, 0.005, dy);
        prof *= saturate(1.0 - dy * 0.9);

        // 颜色：翠绿底边 → 青 → 蓝 → 紫粉顶层
        float3 c0 = float3(0.16, 1.00, 0.56);
        float3 c1 = float3(0.08, 0.88, 0.80);
        float3 c2 = float3(0.22, 0.42, 0.98);
        float3 c3 = float3(0.72, 0.28, 0.96);
        float3 c = lerp(c0, c1, smoothstep(0.0, 0.09, dy));
        c = lerp(c, c2, smoothstep(0.09, 0.24, dy));
        c = lerp(c, c3, smoothstep(0.22, 0.44, dy));
        c = lerp(c, float3(0.28, 0.98, 0.70),
                 0.30 * saturate(0.5 + 0.5 * sin(x * 2.1 + fk * 1.7 + T * 0.04)));

        float weight = (k == 0) ? 1.00 : ((k == 1) ? 0.52 : ((k == 2) ? 0.42 : 0.72));
        sum += c * prof * weight;
    }
    return sum;
}

// 夜空 + 星空 + 极光（直接画面与湖面倒影共用）
float3 AuroraSky(float2 q, float asp, float uvY, float T, float2 mo, float mAct, float refl)
{
    float2 mp = float2((gM.x - 0.5) * asp, gM.y);
    float  md = length(q - mp);
    float  mGlow = exp(-md * 2.6) * mAct;

    float3 col = lerp(float3(0.006, 0.010, 0.040), float3(0.014, 0.034, 0.088),
                      smoothstep(0.0, 0.42, uvY));
    col = lerp(col, float3(0.028, 0.080, 0.120), smoothstep(0.38, 0.74, uvY));

    // 银河薄雾（很淡的一斜带）
    float band = exp(-abs(uvY - 0.22 - 0.12 * sin(q.x * 0.9 + 0.8)) * 6.5);
    float neb  = fbm3(float2(q.x * 1.5 + 1.2, uvY * 4.5));
    col += float3(0.045, 0.065, 0.150) * band * neb * 0.22 * (1.0 - 0.6 * refl);

    // 星空（两层，小而圆润）
    float uvx = q.x / max(asp, 0.001) + 0.5;
    [unroll] for (int l = 0; l < 2; ++l)
    {
        float  fl = (float)l;
        float  sc = 180.0 + fl * 110.0;
        float2 sp = float2(uvx * asp, uvY) * sc;
        float2 gi = floor(sp);
        float2 gf = frac(sp) - 0.5;
        float  h  = hash21(gi + fl * 37.1 + 5.0);
        float2 r  = hash22(gi + fl * 11.7);
        float  on = step(0.88, h);
        float  d  = length(gf - (r - 0.5) * 0.55);
        float  tw = 0.62 + 0.38 * sin(T * (0.7 + r.x * 1.4) + r.y * 60.0);
        float  star = smoothstep(0.13 + 0.05 * fl, 0.0, d);
        col += float3(0.78, 0.88, 1.00) * on * star * tw
             * (0.60 + 0.40 * fl) * smoothstep(0.62, 0.05, uvY) * (1.0 - 0.55 * refl);
    }

    // 极光帘幕
    float3 aur = AuroraCurtains(q, uvY, T, mGlow);
    col += aur * 1.15;

    // 极光整体漫射（地平线上方的荧绿 / 青蓝雾光）
    float haze = exp(-abs(uvY - 0.42) * 4.2) * smoothstep(0.80, 0.35, uvY);
    col += float3(0.035, 0.30, 0.24) * haze * 0.18;
    col += float3(0.14, 0.30, 0.55) * exp(-abs(uvY - 0.30) * 4.5) * 0.10;

    // 鼠标柔光
    col += float3(0.14, 0.80, 0.66) * mGlow * smoothstep(0.78, 0.10, uvY) * 0.13;
    return col;
}

float RidgeLine(float x, float seed, float freq, float base, float amp)
{
    float n  = fbm3(float2(x * freq + seed * 4.3, seed * 1.7));
    float rid = 1.0 - abs(2.0 * vnoise(float2(x * freq * 1.35 + seed * 2.1, seed * 0.6)) - 1.0);
    rid = rid * rid;
    float n2 = vnoise(float2(x * freq * 2.7 + seed * 7.0, seed * 3.1));
    return base - amp * (n * 0.82 + rid * 0.88 + n2 * 0.12);
}

float SnowFall(float2 q, float uvY, float T, float dens)
{
    float s = 0.0;
    [unroll] for (int k = 0; k < 2; ++k)
    {
        float  fk = (float)k;
        float  sc = 30.0 + fk * 24.0;
        float2 sp = float2(q.x * sc + sin(T * 0.25 + uvY * 5.0 + fk) * 0.55,
                           uvY * sc - T * (1.0 + fk * 0.65));
        float2 gi = floor(sp);
        float2 gf = frac(sp) - 0.5;
        float  h  = hash21(gi + fk * 13.1);
        float2 r  = hash22(gi + fk * 3.3);
        float  on = step(0.84, h) * saturate(dens);
        float  d  = length(gf - (r - 0.5) * 0.6);
        s += on * smoothstep(0.075 + 0.075 * r.x, 0.0, d) * (0.26 + 0.34 * fk);
    }
    return s;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y);
    float  mAct = gM.z;
    float  dens = clamp(gM.w, 0.05, 3.0);
    float2 mo   = float2((gM.x - 0.5) * asp, gM.y);

    const float flr = 0.765;
    float3 col;

    if (uv.y < flr)
    {
        col = AuroraSky(q, asp, uv.y, T, mo, mAct, 0.0);

        // ---- 三层雪山（远 → 近）：锯齿山脊 + 迎光雪面
        // 远山
        {
            float yl = RidgeLine(q.x, 1.7, 1.05, 0.700, 0.200);
            float m  = smoothstep(yl - 0.0012, yl + 0.0012, uv.y);
            float d  = max(uv.y - yl, 0.0);
            float sn = fbm4(float2(q.x * 7.5 + 3.0, uv.y * 30.0 + 2.0));
            float snow = smoothstep(0.070, 0.004, d) * (0.20 + 0.80 * smoothstep(0.32, 0.68, sn));
            snow *= 0.45 + 0.55 * vnoise(float2(q.x * 21.0 + 1.3, uv.y * 12.0));
            float3 rock = float3(0.040, 0.064, 0.120);
            float3 sc   = float3(0.50, 0.72, 0.90) * (0.62 + 0.50 * sn);
            col = lerp(col, rock, m * 0.90);
            col = lerp(col, sc, saturate(snow) * m * 0.86);
            col += float3(0.07, 0.30, 0.24) * saturate(snow) * m * 0.30;
        }
        // 中山
        {
            float yl = RidgeLine(q.x, 5.3, 1.55, 0.728, 0.165);
            float m  = smoothstep(yl - 0.0012, yl + 0.0012, uv.y);
            float d  = max(uv.y - yl, 0.0);
            float sn = fbm4(float2(q.x * 9.0 + 11.0, uv.y * 34.0 + 5.0));
            float snow = smoothstep(0.060, 0.003, d) * (0.16 + 0.84 * smoothstep(0.34, 0.70, sn));
            snow *= 0.42 + 0.58 * vnoise(float2(q.x * 26.0 + 5.7, uv.y * 14.0));
            float3 rock = float3(0.024, 0.042, 0.088);
            float3 sc   = float3(0.42, 0.63, 0.86) * (0.58 + 0.52 * sn);
            col = lerp(col, rock, m * 0.94);
            col = lerp(col, sc, saturate(snow) * m * 0.80);
            col += float3(0.05, 0.24, 0.20) * saturate(snow) * m * 0.26;
        }
        // 近山（压住湖岸）
        {
            float yl = min(RidgeLine(q.x, 9.1, 2.15, 0.762, 0.115), flr - 0.010);
            float m  = smoothstep(yl - 0.0010, yl + 0.0010, uv.y);
            float d  = max(uv.y - yl, 0.0);
            float sn = fbm4(float2(q.x * 11.0 + 21.0, uv.y * 36.0 + 8.0));
            float snow = smoothstep(0.042, 0.002, d) * (0.14 + 0.80 * smoothstep(0.36, 0.72, sn));
            snow *= 0.42 + 0.58 * vnoise(float2(q.x * 30.0 + 9.0, uv.y * 16.0));
            float3 rock = float3(0.012, 0.020, 0.042);
            float3 sc   = float3(0.30, 0.48, 0.70) * (0.55 + 0.50 * sn);
            col = lerp(col, rock, m * 0.97);
            col = lerp(col, sc, saturate(snow) * m * 0.65);
        }

        // 山间薄雾
        float mist = fbm3(float2(q.x * 1.8 + T * 0.012, uv.y * 9.0));
        col += float3(0.06, 0.15, 0.17) * mist * smoothstep(0.54, 0.70, uv.y)
             * smoothstep(flr + 0.005, flr - 0.05, uv.y) * 0.26;
    }
    else
    {
        // ---- 冰湖倒影：镜像夜空 + 极光 + 波纹扰动 + 水面碎光
        float dy = uv.y - flr;
        float depth = saturate(dy / (1.0 - flr));
        float rip = (0.0035 + 0.0095 * depth)
                  * sin(dy * (140.0 + 70.0 * depth) + T * 1.15
                        + sin(q.x * 10.0 + T * 0.35) * 1.6);
        float2 rq = float2(q.x + rip, 0.0);
        float  rY = flr - dy * 1.22;
        rY = clamp(rY, 0.001, flr - 0.004);
        float3 rc = AuroraSky(rq, asp, rY, T, mo, mAct, 1.0);

        // 倒影整体略压暗偏冷，但保留极光的通透绿光
        float3 water = rc * float3(0.86, 0.96, 1.00);

        // 远山倒影（靠近地平线的暗色剪影带 + 雪线倒影亮带）
        float mref = smoothstep(0.024, 0.0, dy) * 0.58
                   + smoothstep(0.13, 0.0, dy) * 0.24;
        water = lerp(water, float3(0.020, 0.040, 0.072), saturate(mref) * 0.66);
        float snRef = smoothstep(0.55, 0.85, vnoise(float2(rq.x * 18.0, dy * 16.0 + 3.0)));
        water += float3(0.22, 0.40, 0.54) * snRef * exp(-dy * 16.0) * 0.35;

        // 极光在湖面上的绿色辉光（近岸更明显）
        float glowK = smoothstep(0.0, 0.055, dy) * exp(-depth * 2.4);
        float glN = fbm3(float2(rq.x * 2.6 + 4.0, dy * 9.0 + T * 0.10));
        water += float3(0.06, 0.40, 0.28) * glowK * (0.40 + 0.75 * glN) * 0.55;

        // 水面细波明暗
        float rn = fbm3(float2(rq.x * 3.2 + 7.0, dy * 34.0 + T * 0.16));
        water += float3(0.12, 0.28, 0.28) * (rn - 0.5) * 0.22 * (1.0 - 0.4 * depth);
        water *= 0.88 + 0.12 * smoothstep(0.0, 0.35, depth);

        // 薄冰纹理 / 裂纹（更细更亮）
        float crack = pow(1.0 - abs(2.0 * vnoise(float2(q.x * 8.0 + dy * 2.5, dy * 22.0)) - 1.0), 22.0);
        float crack2 = pow(1.0 - abs(2.0 * vnoise(float2(q.x * 15.0 - dy * 3.0 + 5.0, dy * 34.0)) - 1.0), 26.0);
        water += float3(0.36, 0.58, 0.70) * (crack + 0.5 * crack2) * 0.34 * smoothstep(0.03, 0.45, depth);

        // 岸边冰缘亮线
        water += float3(0.46, 0.70, 0.78) * exp(-abs(dy) * 150.0) * 0.60;
        col = water;
    }

    // ---- 飘雪
    col += float3(0.82, 0.92, 1.00) * SnowFall(q, uv.y, T, dens) * 0.72;

    // ---- 暗角 / 颗粒 / 柔和色调映射
    float vig = length((uv - 0.5) * float2(asp, 1.0)) / (0.5 * length(float2(asp, 1.0)));
    col *= 1.0 - 0.36 * smoothstep(0.50, 1.05, vig);
    col += (hash21(uv * res + frac(T)) - 0.5) * (4.5 / 255.0);
    col = col / (1.0 + 0.10 * col);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 樱色黄昏
// 落日余晖：紫蓝到金橙的天空渐变、卷云、远山、水面鸟居剪影与倒影、垂枝樱花与稀疏飘落花瓣
static const char* kSakuraBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float2 hash22(float2 p)
{
    float n = frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
    float m = frac(sin(dot(p, float2(269.5, 183.3))) * 43758.5453);
    return float2(n, m);
}

float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

float sdSeg(float2 p, float2 a, float2 b, float ra, float rb)
{
    float2 pa = p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6));
    float d = length(pa - ba * h);
    return d - lerp(ra, rb, h);
}

// ---- 樱枝（右上垂下的主枝 + 左侧远枝）：返回有符号距离（<0 在枝干内）
float BranchDist(float2 q)
{
    // 主枝：从右上角斜垂向画面中部
    float d = sdSeg(q, float2( 0.92, 0.020), float2( 0.64, 0.110), 0.0170, 0.0105);
    d = min(d, sdSeg(q, float2( 0.64, 0.110), float2( 0.47, 0.205), 0.0105, 0.0068));
    d = min(d, sdSeg(q, float2( 0.47, 0.205), float2( 0.37, 0.330), 0.0068, 0.0034));
    // 侧枝
    d = min(d, sdSeg(q, float2( 0.64, 0.110), float2( 0.52, 0.058), 0.0062, 0.0026));
    d = min(d, sdSeg(q, float2( 0.47, 0.205), float2( 0.31, 0.150), 0.0052, 0.0022));
    d = min(d, sdSeg(q, float2( 0.37, 0.330), float2( 0.26, 0.372), 0.0034, 0.0018));
    d = min(d, sdSeg(q, float2( 0.47, 0.205), float2( 0.60, 0.290), 0.0048, 0.0020));
    d = min(d, sdSeg(q, float2( 0.60, 0.290), float2( 0.70, 0.300), 0.0030, 0.0016));
    // 左侧远枝
    d = min(d, sdSeg(q, float2(-0.95, 0.115), float2(-0.72, 0.170), 0.0092, 0.0056));
    d = min(d, sdSeg(q, float2(-0.72, 0.170), float2(-0.60, 0.280), 0.0056, 0.0028));
    d = min(d, sdSeg(q, float2(-0.72, 0.170), float2(-0.60, 0.110), 0.0038, 0.0018));
    d = min(d, sdSeg(q, float2(-0.60, 0.280), float2(-0.69, 0.345), 0.0028, 0.0015));
    return d;
}

float3 DuskSky(float2 uv, float asp, float T, float2 mo, float mAct)
{
    float2 q = float2((uv.x - 0.5) * asp, uv.y);
    float3 col = lerp(float3(0.070, 0.055, 0.185), float3(0.245, 0.115, 0.315), smoothstep(0.00, 0.26, uv.y));
    col = lerp(col, float3(0.600, 0.235, 0.365), smoothstep(0.22, 0.47, uv.y));
    col = lerp(col, float3(0.905, 0.440, 0.340), smoothstep(0.43, 0.61, uv.y));
    col = lerp(col, float3(1.000, 0.740, 0.440), smoothstep(0.58, 0.70, uv.y));

    // 落日：贴着水面，暖橙光晕向外扩散
    float2 sunP = float2(0.245, 0.652);
    float  sd   = length(q - sunP);
    col += float3(1.00, 0.50, 0.22) * exp(-sd * 2.3) * 0.34;
    col += float3(1.00, 0.72, 0.38) * exp(-sd * 6.5) * 0.50;
    col += float3(1.00, 0.90, 0.68) * exp(-sd * 16.0) * 0.45;
    float disc = smoothstep(0.056, 0.050, sd);
    col = lerp(col, float3(1.00, 0.955, 0.85), disc);

    // 横向卷云：被落日照亮的橙粉色云腹 + 上沿紫灰暗部
    float wx = q.x * 1.05 + T * 0.012;
    float cl  = fbm4(float2(wx, uv.y * 6.2 + 1.3 - q.x * 0.35));
    float clf = fbm3(float2(q.x * 2.4 - T * 0.010, uv.y * 11.0 + 4.1));
    float dens = smoothstep(0.50, 0.78, cl * 0.74 + clf * 0.30);
    // 云层越靠低空越薄、越亮
    float lowK = smoothstep(0.02, 0.30, uv.y) * (1.0 - smoothstep(0.56, 0.70, uv.y));
    dens *= lowK;
    float sunK = exp(-length((q - sunP) * float2(0.85, 1.55)) * 3.0);
    float3 cloudDark = float3(0.290, 0.145, 0.270);
    float3 cloudLit  = float3(1.000, 0.660, 0.470);
    float3 cloudCol  = lerp(cloudDark, cloudLit, saturate(sunK * 1.15 + 0.28 * (1.0 - uv.y / 0.70)));
    cloudCol += float3(0.25, 0.14, 0.06) * sunK * 0.4;
    // 云底暗、云顶亮
    float shade = fbm3(float2(wx * 1.2 + 4.0, uv.y * 14.0));
    cloudCol *= 0.72 + 0.40 * smoothstep(0.35, 0.75, shade);
    col = lerp(col, cloudCol, dens * 0.82);

    // 高空细长卷云丝
    float cir = fbm4(float2(q.x * 1.8 + T * 0.018, uv.y * 22.0 + 2.0));
    cir = smoothstep(0.56, 0.86, cir) * (1.0 - smoothstep(0.10, 0.42, uv.y));
    col += float3(0.95, 0.60, 0.72) * cir * 0.14;

    // 飞鸟（几只小剪影，慢慢飞向落日）
    [unroll] for (int b = 0; b < 4; ++b)
    {
        float fb = (float)b;
        float bx = 0.10 + 0.045 * fb + T * (0.006 + 0.002 * fb) + 0.02 * sin(T * 0.31 + fb * 2.1);
        float by = 0.30 + 0.05 * hash21(float2(fb, 2.3)) + 0.012 * sin(T * 0.55 + fb * 1.7);
        float2 bp = float2(q.x - bx, q.y - by);
        float flap = sin(T * (5.4 + fb * 0.4) + fb * 2.0);
        float w = 0.020 + 0.008 * hash21(float2(fb, 5.1));
        float wing = bp.y + 0.70 * abs(bp.x) * (0.45 + 0.55 * flap) - 0.02 * abs(bp.x);
        float m = smoothstep(0.0048, 0.0, abs(wing)) * smoothstep(w, w * 0.15, abs(bp.x));
        col = lerp(col, float3(0.16, 0.070, 0.120), m * 0.80);
    }
    return col;
}

// 远山剪影（两层，近深远浅 + 山脚雾）
void Mountains(inout float3 col, float2 q, float uvY)
{
    float n1 = fbm3(float2(q.x * 1.15 + 3.7, 1.9));
    float r1 = 0.650 + 0.045 * (n1 - 0.5) + 0.014 * sin(q.x * 1.9 + 0.6);
    float m1 = smoothstep(r1 - 0.0022, r1 + 0.0022, uvY);
    float3 mt1 = lerp(float3(0.400, 0.190, 0.300), float3(0.830, 0.450, 0.370), 0.34);
    col = lerp(col, mt1, m1 * 0.86);

    float n2 = fbm3(float2(q.x * 1.85 + 11.2, 4.6));
    float r2 = 0.678 + 0.032 * (n2 - 0.5) + 0.010 * sin(q.x * 3.1 + 1.9);
    float m2 = smoothstep(r2 - 0.0018, r2 + 0.0018, uvY);
    float3 mt2 = lerp(float3(0.155, 0.070, 0.150), float3(0.520, 0.250, 0.280), 0.20 + 0.30 * smoothstep(r2, r2 + 0.04, uvY));
    col = lerp(col, mt2, m2 * 0.94);

    // 山腰薄雾
    float haze = exp(-abs(uvY - 0.672) * 42.0) * 0.45 + exp(-abs(uvY - 0.690) * 70.0) * 0.30;
    col = lerp(col, float3(0.98, 0.62, 0.44), haze * 0.40);
}

// 水中鸟居剪影（浮于水面，暖光勾边）
float ToriiMask(float2 q, float asp, float2 sunP)
{
    // 鸟居居于画面左侧水面上：中心 cx，底线 by
    float2 p = q - float2(-0.520, 0.700);
    float m = 0.0;

    // 两根立柱（下粗上细）
    float ax = abs(p.x);
    float px = abs(ax - 0.088);
    float w = lerp(0.0118, 0.0088, saturate(-p.y / 0.205));
    m = max(m, smoothstep(w + 0.0018, w - 0.0006, px) * step(-0.208, p.y) * step(p.y, 0.002));
    // 柱脚石基
    m = max(m, smoothstep(0.020 + 0.0018, 0.020 - 0.0006, px) * step(-0.014, p.y) * step(p.y, 0.004));

    // 笠木（顶部弯梁，两端上翘）
    float xx = clamp(ax / 0.195, 0.0, 1.0);
    float curve = 0.030 * xx * xx;
    float yKas = -0.226 + curve;
    float thK = lerp(0.0125, 0.0090, xx);
    m = max(m, smoothstep(thK + 0.0016, thK - 0.0006, abs(p.y - yKas)) * step(ax, 0.196));
    // 岛木（笠木下第二层）
    float thS = lerp(0.0058, 0.0042, xx);
    m = max(m, smoothstep(thS + 0.0014, thS - 0.0006, abs(p.y - (yKas + 0.0185))) * step(ax, 0.172));

    // 贯（第二道横梁）
    float nukiY = -0.152;
    m = max(m, smoothstep(0.0072 + 0.0014, 0.0072 - 0.0006, abs(p.y - nukiY)) * step(ax, 0.132));

    // 额束（中央短柱）
    m = max(m, smoothstep(0.0115 + 0.0014, 0.0115 - 0.0006, ax) * step(-0.214, p.y) * step(p.y, nukiY));
    return saturate(m);
}

// 飘落花瓣层（小、薄、稀疏；鼠标附近打旋）
float4 PetalLayer(float2 q, float T, float2 mo, float mAct, float dens,
                  float seed, float scale, float fall, float windX, float size, float alphaK, float3 tint)
{
    float2 pp = q - float2(windX, fall) * T;
    pp.x += 0.028 * sin(q.y * 5.2 + T * 0.55 + seed * 2.0);
    float2 dm = q - mo;
    float  r  = length(dm) + 1e-3;
    float  infl = exp(-r * 6.5) * mAct;
    pp += (dm / r) * infl * 0.10 + float2(-dm.y, dm.x) / r * infl * 0.06;

    float2 g  = pp * scale;
    float2 gi = floor(g);
    float2 gf = frac(g) - 0.5;
    float  h  = hash21(gi + seed * 17.3);
    float  on = step(1.0 - 0.30 * clamp(dens, 0.15, 2.4), h);
    if (on < 0.5) return float4(0.0, 0.0, 0.0, 0.0);

    float2 r2 = hash22(gi + seed * 5.1 + 3.7);
    float2 c  = gf - (r2 - 0.5) * 0.62;
    c += 0.055 * float2(sin(T * (0.6 + r2.x * 0.6) + r2.y * 6.28),
                        cos(T * (0.5 + r2.y * 0.5) + r2.x * 6.28));
    float ang = T * (0.6 + 0.9 * r2.x) * ((r2.y > 0.5) ? 1.0 : -1.0) + r2.y * 6.28;
    float ca = cos(ang), sa = sin(ang);
    float2 rp = float2(ca * c.x - sa * c.y, sa * c.x + ca * c.y);

    // 翻转：绕长轴翻面时压扁并变亮
    float flip = 0.40 + 0.60 * abs(sin(T * (0.9 + 0.7 * r2.x) + r2.y * 6.28));
    rp.y /= flip;

    float sz = size * (0.62 + 0.72 * r2.x);
    float2 pd = rp / float2(sz, sz * 0.62);
    float d = length(pd);
    // 花瓣顶端缺刻
    float notch = smoothstep(0.34, 0.0, abs(pd.x)) * smoothstep(0.35, 0.92, pd.y);
    float body = smoothstep(1.0, 0.68, d) * (1.0 - 0.70 * notch);
    if (body < 0.004) return float4(0.0, 0.0, 0.0, 0.0);

    float3 pc = tint * (0.80 + 0.24 * (1.0 - saturate(d))) * (0.66 + 0.34 * flip);
    // 花瓣根部一点暖红
    pc = lerp(pc, float3(1.00, 0.52, 0.64), smoothstep(0.32, 0.0, d) * 0.35);
    return float4(pc, body * alphaK);
}

// 枝头樱花：花团（柔和粉云）+ 五瓣小花
float3 Blossoms(float2 q, float3 col, float T, float2 sunP, float dens)
{
    float bd = BranchDist(q);

    // ---- 枝干本体（近黑紫褐，朝落日一侧有一点暖边）
    float branch = smoothstep(0.0018, -0.0012, bd);
    float rim = smoothstep(0.010, 0.0, abs(bd + 0.0025)) * saturate(0.55 + 0.45 * (q.x - sunP.x) * 0.6);
    float3 bc = lerp(float3(0.085, 0.045, 0.070), float3(0.30, 0.14, 0.13), rim * 0.55);
    bc *= 0.80 + 0.35 * fbm3(q * 90.0);
    col = lerp(col, bc, branch);

    // ---- 花团：贴枝成簇的粉色花云（实心花团 + 上下明暗层次）
    float near = exp(-max(bd, 0.0) * 12.0);
    float cloudN = fbm3(float2(q.x * 6.4 + 2.3, q.y * 6.4 - 1.1));
    float cloudN2 = fbm3(float2(q.x * 16.0, q.y * 16.0 + 5.0));
    float cloud = smoothstep(0.40, 0.68, cloudN * 0.70 + cloudN2 * 0.36) * near;
    cloud = saturate(cloud * 1.60);

    float3 pLite  = float3(1.00, 0.870, 0.905);
    float3 pMid   = float3(0.930, 0.560, 0.690);
    float3 pShade = float3(0.640, 0.300, 0.440);
    float3 pcol = lerp(pShade, pMid, smoothstep(0.30, 0.62, cloudN2));
    pcol = lerp(pcol, pLite, smoothstep(0.52, 0.86, cloudN) * 0.85);
    // 朝落日方向暖亮
    pcol += float3(0.13, 0.055, 0.020) * exp(-length((q - sunP) * float2(0.9, 1.4)) * 1.9);
    col = lerp(col, pcol, saturate(cloud) * 0.95);

    // ---- 五瓣小花（两层，细看是一朵朵花）
    [unroll] for (int l = 0; l < 2; ++l)
    {
        float fl = (float)l;
        float sc = 33.0 - fl * 11.0;
        float2 sp = q * sc;
        float2 gi = floor(sp);
        float2 gf = frac(sp) - 0.5;
        float2 c  = gf * float2(1.0, 1.0) / sc;                 // 到格心的偏移（q 单位）
        float2 cw = (gi + 0.5) / sc;                            // 格心在 q 中的位置
        float cb = BranchDist(cw + float2(0.0, 0.012));
        float cn = fbm3(float2(cw.x * 7.5 + 2.3, cw.y * 7.5 - 1.1));
        // 只让贴着枝干、且噪声合适的位置开花
        if (cb > 0.062 || cn < 0.30) continue;

        float h = hash21(gi + 7.7 + fl * 31.0);
        float keep = 0.34 + 0.60 * smoothstep(0.30, 0.66, cn);
        if (h > keep) continue;

        float2 r2 = hash22(gi + 13.1 + fl * 5.0);
        float2 cc = c + (r2 - 0.5) * (0.55 / sc);
        float2 lc = cc * sc;
        float  cdist = length(lc);
        float  baseA = r2.x * 6.2831853;
        float  sz = (0.30 + 0.15 * r2.y) * (1.0 - 0.16 * fl);
        // 五片圆润小花瓣：五个小圆围绕花心
        float dmin = 1e9;
        [unroll] for (int k = 0; k < 5; ++k) {
            float a2 = baseA + (float)k * 1.2566371;
            dmin = min(dmin, length(lc - float2(cos(a2), sin(a2)) * (sz * 0.55)));
        }
        float petalR = sz * 0.50;
        float shape = smoothstep(petalR * 1.08, petalR * 0.66, dmin);
        if (shape < 0.008) continue;

        float3 fc = lerp(float3(0.900, 0.520, 0.660), float3(1.000, 0.880, 0.920), saturate(0.42 + 0.55 * r2.x));
        // 朝落日方向带一点暖色
        fc = lerp(fc, float3(1.000, 0.800, 0.720),
                  exp(-length((cw - sunP) * float2(0.9, 1.5)) * 2.2) * 0.45);
        // 花瓣内侧微暗、花心暖红
        fc *= 0.86 + 0.18 * smoothstep(sz * 0.20, sz * 0.85, cdist);
        fc = lerp(fc, float3(0.980, 0.560, 0.520), smoothstep(sz * 0.26, sz * 0.04, cdist) * 0.80);
        col = lerp(col, fc, shape * (0.88 - 0.10 * fl));
    }
    return col;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y);
    float  mAct = gM.z;
    float  dens = clamp(gM.w, 0.05, 3.0);
    float2 mo   = float2((gM.x - 0.5) * asp, gM.y);
    float2 sunP = float2(0.245, 0.652);

    const float flr = 0.700;
    float3 col;

    if (uv.y < flr)
    {
        col = DuskSky(uv, asp, T, mo, mAct);
        Mountains(col, q, uv.y);

        // 鸟居剪影
        float tm = ToriiMask(q, asp, sunP);
        float3 sil = lerp(float3(0.230, 0.095, 0.130), float3(0.060, 0.028, 0.060),
                          saturate((uv.y - 0.52) / 0.22));
        col = lerp(col, sil, tm * 0.96);

        // 枝头樱花 + 枝干
        col = Blossoms(q, col, T, sunP, dens);
    }
    else
    {
        // ---- 水面：倒映天空 / 落日 / 山 / 鸟居
        float dy = uv.y - flr;
        float depth = saturate(dy / (1.0 - flr));
        float wob = 0.0042 * sin(dy * 180.0 + T * 1.3 + sin(q.x * 22.0 + T * 0.4) * 1.5)
                  + 0.0018 * sin(dy * 410.0 - T * 1.9)
                  + 0.0022 * (vnoise(float2(q.x * 9.0, dy * 46.0 + T * 0.35)) - 0.5);
        float2 ruv = float2(uv.x + wob, flr - dy * 1.06);
        ruv.y = clamp(ruv.y, 0.002, flr - 0.003);
        float3 rc = DuskSky(ruv, asp, T, mo, mAct);
        float2 rq = float2((ruv.x - 0.5) * asp, ruv.y);
        Mountains(rc, rq, ruv.y);
        col = rc * float3(0.80, 0.74, 0.80) + float3(0.020, 0.012, 0.035) * (1.0 - depth);

        // 水波纹横向亮暗
        float rip = vnoise(float2(q.x * 6.0, dy * 90.0 + T * 0.30)) - 0.5;
        float rip2 = sin(dy * 300.0 + sin(q.x * 30.0 + T * 0.9) * 2.2 + T * 1.4);
        col *= 1.0 + 0.30 * rip * (0.35 + depth) + 0.05 * rip2;

        // 落日水光路径：竖向碎金
        float sunU = sunP.x / asp + 0.5;
        float px = uv.x - (sunU + 0.006 * sin(dy * 70.0 + T * 1.5) * (0.4 + depth));
        float colW = 0.020 + 0.085 * depth;
        float path = exp(-abs(px) / colW);
        float shim = 0.35 + 0.65 * pow(0.5 + 0.5 * sin(dy * 150.0 + sin(q.x * 46.0 + T * 0.8) * 2.4 + T), 2.0);
        col += float3(1.00, 0.68, 0.40) * path * shim * 0.58 * (0.45 + 0.55 * (1.0 - depth));
        col += float3(1.00, 0.86, 0.62) * path * path * 0.30;

        // 鸟居倒影（沿水线镜像 + 波纹错位）
        float my = 2.0 * flr - uv.y;
        float2 muv = float2(uv.x + wob * 1.6 + 0.005 * sin(dy * 120.0 + T * 1.1), my);
        float2 mq = float2((muv.x - 0.5) * asp, muv.y);
        float tmr = ToriiMask(mq, asp, sunP) * (1.0 - smoothstep(0.0, 0.19, dy)) * 0.70;
        col = lerp(col, float3(0.085, 0.036, 0.072), tmr);

        // 水面近处更暗、更沉
        col *= 1.0 - 0.30 * smoothstep(0.62, 1.0, depth);
        col = lerp(col, float3(0.055, 0.028, 0.070), smoothstep(0.78, 1.0, depth) * 0.35);
    }

    // ---- 前景暖色虚化光斑（少量，贴着落日一侧）
    [unroll] for (int k = 0; k < 2; ++k)
    {
        float fk = (float)k;
        float sc = 4.2 + fk * 2.6;
        float2 sp = float2((q.x + asp * 0.5) * sc + T * (0.04 + 0.02 * fk), uv.y * sc - T * 0.015);
        float2 gi = floor(sp);
        float2 gf = frac(sp) - 0.5;
        float h = hash21(gi + fk * 21.3 + 9.0);
        float on = step(0.80, h) * saturate(dens * 0.85);
        float2 r = hash22(gi + fk * 4.7);
        float d = length(gf - (r - 0.5) * 0.6);
        float rad = 0.14 + 0.15 * r.x;
        float b = smoothstep(rad, rad * 0.25, d) * 0.5 + smoothstep(rad * 0.55, 0.0, d) * 0.25;
        float tw = 0.55 + 0.45 * sin(T * (0.35 + r.y * 0.5) + r.x * 30.0);
        col += float3(1.00, 0.68, 0.42) * on * b * tw * (0.050 + 0.028 * fk);
    }

    // ---- 飘落樱花瓣：远 / 中 / 近三层（小而薄，稀疏飘落）
    float4 p0 = PetalLayer(q, T, mo, mAct, dens, 1.0, 24.0, 0.055, 0.020, 0.026, 0.50, float3(1.00, 0.72, 0.84));
    col = lerp(col, p0.rgb, p0.a);
    float4 p1 = PetalLayer(q, T, mo, mAct, dens, 2.3, 15.0, 0.090, 0.036, 0.044, 0.78, float3(1.00, 0.78, 0.88));
    col = lerp(col, p1.rgb, p1.a);
    float4 p2 = PetalLayer(q, T, mo, mAct, dens, 4.1, 9.0, 0.135, 0.058, 0.070, 0.90, float3(1.00, 0.82, 0.90));
    col = lerp(col, p2.rgb, p2.a);

    // ---- 暗角 / 颗粒 / 柔和色调映射
    float vig = length((uv - 0.5) * float2(asp, 1.0)) / (0.5 * length(float2(asp, 1.0)));
    col *= 1.0 - 0.30 * smoothstep(0.55, 1.08, vig);
    col += (hash21(uv * res + frac(T)) - 0.5) * (1.5 / 255.0);
    col = col / (1.0 + 0.10 * col);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 赛博霓虹
// 雨夜霓虹都市：紫蓝到霓虹粉的夜空、圆月、三层楼群（细窗格 + 侧边霓虹灯带 + 屋顶灯线 + 动态招牌）、飞车光轨、湿街倒影与斜雨
static const char* kCyberBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float2 hash22(float2 p)
{
    float n = frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
    float m = frac(sin(dot(p, float2(269.5, 183.3))) * 43758.5453);
    return float2(n, m);
}

float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

// 霓虹三色：青 / 品红 / 琥珀
float3 NeonColor(float h)
{
    if (h < 0.38) return float3(0.12, 0.95, 1.00);
    if (h < 0.72) return float3(1.00, 0.22, 0.78);
    return float3(1.00, 0.62, 0.18);
}

// 单层楼群：返回 rgb = 楼体 + 窗格 + 霓虹 + 招牌；a = 覆盖度
float4 BuildingLayer(float2 q, float uvY, float T,
                     float cellW, float off, float baseY, float hMin, float hMax,
                     float rowH, float cols, float winLit, float winGain, float seed,
                     float3 bodyLo, float3 bodyHi, float3 winWarm, float3 winCool,
                     float neonGain, float billboardAmt)
{
    float u  = (q.x + off) / cellW;
    float bi = floor(u);
    float bf = frac(u);
    float r1 = hash21(float2(bi, seed));
    float r2 = hash21(float2(bi, seed + 7.7));
    float r3 = hash21(float2(bi, seed + 13.3));
    float r4 = hash21(float2(bi, seed + 23.9));

    float hgt = lerp(hMin, hMax, r1 * 0.60 + r2 * 0.40);
    float gl  = 0.035 + 0.085 * r4;
    float gr  = 1.0 - (0.035 + 0.085 * r3);
    float invW = 1.0 / max(gr - gl, 0.01);
    float lx = (bf - gl) * invW;                    // 0..1 楼体局部横向
    float cov = smoothstep(gl - 0.004, gl + 0.004, bf) * smoothstep(gr + 0.004, gr - 0.004, bf);
    float topY = baseY - hgt;

    // 楼顶退台（塔冠）
    float hasCrown = step(0.58, r2);
    float setH  = hasCrown * (0.020 + 0.030 * r3);
    float inset = 0.18 + 0.12 * r1;
    float crown = hasCrown
                * smoothstep(inset - 0.02, inset + 0.02, lx) * smoothstep(1.0 - inset + 0.02, 1.0 - inset - 0.02, lx)
                * smoothstep(topY - setH - 0.003, topY - setH + 0.003, uvY) * smoothstep(topY + 0.003, topY - 0.003, uvY);
    float body  = cov * smoothstep(topY - 0.003, topY + 0.003, uvY);
    float alpha = saturate(max(body, crown));

    // 楼体底色：顶部受霓虹染亮一点，往下沉入暗紫
    float down = saturate((uvY - topY) / max(hgt, 0.001));
    float3 base = lerp(bodyHi, bodyLo, down);
    // 立面竖向分缝 & 细碎反光
    base *= 0.86 + 0.20 * vnoise(float2(bf * 70.0 + bi * 9.3, uvY * 7.0 + seed));
    base += float3(0.06, 0.02, 0.07) * exp(-down * 6.0) * 0.5;

    // ---- 窗格：每层窗格按楼、列、行哈希，暖/冷/青/品红混排（有灭灯、整层停电）
    float3 col = base;
    if (body > 0.001)
    {
        float wy = (uvY - topY) / rowH;
        float ri = floor(wy);
        float rf = frac(wy);
        float wx = lx * cols;
        float ci = floor(wx);
        float cf = frac(wx);
        float floors = floor(hgt / rowH);
        float inY = step(1.0, wy) * step(wy, floors - 0.2);

        float hw = hash21(float2(ci + bi * 31.7, ri + seed * 7.3));
        float floorOn = step(0.20, hash21(float2(bi * 17.0 + seed, ri * 3.1)));
        float lit = step(1.0 - winLit, hw) * floorOn;

        float frameX = smoothstep(0.14, 0.24, cf) * smoothstep(0.86, 0.76, cf);
        float frameY = smoothstep(0.20, 0.32, rf) * smoothstep(0.86, 0.74, rf);
        float win = frameX * frameY * lit * inY * body;

        float tone = hash21(float2(ci * 3.7 + bi, ri * 1.9 + seed));
        float3 wc = lerp(winWarm, winCool, step(0.62, tone));
        wc = lerp(wc, float3(0.55, 0.95, 0.95), step(0.86, tone));
        wc = lerp(wc, float3(1.00, 0.45, 0.80), step(0.94, tone));
        float bright = (0.45 + 0.55 * hash21(float2(ci + 5.0, ri + bi * 2.3 + seed))) * winGain;
        // 窗内自上而下的柔和亮暗（像拉着窗帘 / 灯在屋里）
        bright *= 0.72 + 0.42 * rf;
        col = lerp(col, wc * bright, win);
    }

    // ---- 霓虹：楼体侧边的竖向灯带（分段闪烁）+ 楼顶轮廓灯线
    float edgeD = min(abs(lx - 0.035), abs(lx - 0.965));
    float strip = step(0.52, r4) * smoothstep(0.040, 0.010, edgeD);
    float seg = step(0.26, frac((uvY - topY) * 26.0 + r1 * 7.0 + T * 0.35));
    float stripOn = strip * seg * body * neonGain;
    col += NeonColor(r1) * stripOn * 0.85;
    // 楼顶灯线
    float topLine = (1.0 - smoothstep(0.0, 0.0055, abs(uvY - (topY + 0.006)))) * cov * step(0.70, r1);
    col += NeonColor(r3) * topLine * 0.9 * neonGain;
    // 塔冠细灯
    col += NeonColor(r2) * crown * 0.10 * neonGain;
    col = lerp(col, float3(0.11, 0.07, 0.19), crown * 0.55);

    // ---- 空中招牌（仅近景层）：发光面板 + 动态条纹 + “字块”
    if (billboardAmt > 0.01)
    {
        float bb = step(0.50, r4) * billboardAmt;
        float bx0 = 0.14, bx1 = 0.86;
        float by0 = topY + 0.040 + 0.035 * r1;
        float by1 = by0 + 0.082;
        float inB = smoothstep(bx0 - 0.01, bx0 + 0.01, lx) * smoothstep(bx1 + 0.01, bx1 - 0.01, lx)
                  * smoothstep(by0 - 0.004, by0 + 0.004, uvY) * smoothstep(by1 + 0.004, by1 - 0.004, uvY)
                  * bb * body;
        float3 bcol = NeonColor(r2 * 0.99);
        float2 puv = float2((lx - bx0) / (bx1 - bx0), (uvY - by0) / (by1 - by0));   // 0..1 面板内
        // 面板底光
        float3 panel = bcol * (0.26 + 0.24 * puv.y);
        // 抽象“字行”：上下两行块状字符，逐行滚动
        float rowId = floor(puv.y * 4.0);
        float gx = frac(puv.x * 6.0 + T * 0.35 * (fmod(rowId, 2.0) * 2.0 - 1.0) + rowId * 0.27);
        float gy = frac(puv.y * 4.0);
        float on = step(0.42, hash21(float2(floor(gx * 3.0) + rowId * 5.0, rowId + r1 * 3.0)));
        float block = smoothstep(0.18, 0.28, gx) * smoothstep(0.86, 0.74, gx)
                    * smoothstep(0.18, 0.30, gy) * smoothstep(0.82, 0.70, gy);
        float glyph = on * block * step(0.22, puv.y) * step(puv.y, 0.88);
        panel += bcol * glyph * 0.85;
        // 面板亮边框
        float bd = min(min(puv.x, 1.0 - puv.x) * 0.72, min(puv.y, 1.0 - puv.y) * 0.082);
        panel += lerp(bcol, float3(1.0, 0.95, 1.0), 0.5) * (1.0 - smoothstep(0.009, 0.022, bd)) * 0.75;
        col = lerp(col, panel * 1.35, inB);
    }
    return float4(col, alpha);
}

// 城市全貌（直接画面与湿街倒影共用；uvY 可镜像）
float3 CityScene(float2 q, float uvY, float asp, float T, float2 mo, float mAct)
{
    // 夜空：墨蓝 → 紫罗兰 → 地平线霓虹粉雾
    float3 col = lerp(float3(0.016, 0.014, 0.070), float3(0.100, 0.032, 0.225), smoothstep(0.00, 0.34, uvY));
    col = lerp(col, float3(0.330, 0.080, 0.350), smoothstep(0.32, 0.58, uvY));
    col = lerp(col, float3(0.640, 0.180, 0.390), smoothstep(0.55, 0.76, uvY));
    col += float3(0.55, 0.16, 0.46) * exp(-max(0.76 - uvY, 0.0) * 5.0) * 0.50;
    col += float3(0.10, 0.42, 0.62) * exp(-max(0.76 - uvY, 0.0) * 9.0) * 0.26;

    // 月亮（被霓虹染成淡青紫，带柔和月晕）
    float2 moonP = float2(0.165, 0.165);
    float md = length(q - moonP);
    col += float3(0.34, 0.44, 0.92) * exp(-md * 4.6) * 0.34;
    col += float3(0.62, 0.74, 1.00) * exp(-md * 13.0) * 0.42;
    float disc = smoothstep(0.054, 0.050, md);
    float3 mcol = float3(0.95, 0.96, 1.00);
    mcol *= 0.94 + 0.08 * smoothstep(0.015, 0.052, md) + 0.05 * (fbm3(q * 30.0 + 1.7) - 0.5);
    col = lerp(col, mcol, disc * 0.95);

    // 稀疏星点
    float2 sp = float2((q.x / asp + 0.5) * asp, uvY) * 150.0;
    float2 gi = floor(sp), gf = frac(sp) - 0.5;
    float hh = hash21(gi + 3.3);
    float star = step(0.965, hh) * smoothstep(0.16, 0.02, length(gf - (hash22(gi) - 0.5) * 0.5));
    col += float3(0.75, 0.82, 1.00) * star * (0.5 + 0.5 * sin(T * 0.8 + hh * 40.0)) * 0.55 * smoothstep(0.55, 0.10, uvY);

    // 飞车光轨（划过夜空的两道柔光）
    [unroll] for (int k = 0; k < 3; ++k)
    {
        float fk = (float)k;
        float dir = (k == 1) ? -1.0 : 1.0;
        float spd = 0.055 + 0.025 * fk;
        float px  = frac(T * spd * dir + 0.27 * fk) * (asp + 0.6) - 0.3;
        float py  = 0.25 + 0.065 * fk + 0.012 * sin(T * 0.5 + fk);
        float dx  = (q.x - px) * dir;
        float tail = exp(min(dx, 0.0) * 16.0) * step(dx, 0.0);      // 尾迹向后
        float core = exp(-abs(q.y - py) * 900.0);
        float glow = exp(-abs(q.y - py) * 130.0);
        float3 fc = (k == 1) ? float3(0.25, 0.95, 1.00) : float3(1.00, 0.55, 0.22);
        col += fc * (core * 1.6 + glow * 0.35) * tail * 0.85;
    }

    // ---- 三层楼群：远（雾蓝紫）→ 中（深紫）→ 近（近黑紫 + 霓虹招牌）
    float4 L;
    L = BuildingLayer(q, uvY, T, 0.058, 0.27, 0.700, 0.075, 0.235, 0.0092, 4.5, 0.30, 0.50, 11.0,
                      float3(0.165, 0.100, 0.260), float3(0.090, 0.072, 0.200),
                      float3(1.00, 0.80, 0.58), float3(0.58, 0.80, 1.00), 0.30, 0.0);
    col = lerp(col, L.rgb, L.a * 0.92);
    col = lerp(col, float3(0.42, 0.17, 0.48), 0.22 * exp(-max(0.72 - uvY, 0.0) * 5.5));

    L = BuildingLayer(q, uvY, T, 0.086, 0.71, 0.752, 0.160, 0.365, 0.0125, 5.0, 0.38, 0.85, 23.0,
                      float3(0.105, 0.060, 0.185), float3(0.055, 0.042, 0.130),
                      float3(1.00, 0.78, 0.50), float3(0.52, 0.80, 1.00), 0.70, 0.0);
    col = lerp(col, L.rgb, L.a * 0.97);
    col = lerp(col, float3(0.30, 0.13, 0.40), 0.16 * exp(-max(0.80 - uvY, 0.0) * 7.0));

    L = BuildingLayer(q, uvY, T, 0.138, 0.19, 0.800, 0.210, 0.500, 0.0165, 5.5, 0.40, 1.25, 37.0,
                      float3(0.060, 0.036, 0.110), float3(0.030, 0.022, 0.070),
                      float3(1.00, 0.76, 0.46), float3(0.48, 0.78, 1.00), 1.30, 1.0);
    col = lerp(col, L.rgb, L.a);

    // 鼠标：附近霓虹雾被点亮（紫粉光晕）
    float mGlow = exp(-length(q - mo) * 2.4) * mAct;
    col += float3(0.62, 0.26, 0.72) * mGlow * 0.18;
    return col;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y);
    float  mAct = gM.z;
    float  dens = clamp(gM.w, 0.05, 3.0);
    float2 mo   = float2((gM.x - 0.5) * asp, gM.y);

    const float flr = 0.795;
    float3 col;

    if (uv.y < flr)
    {
        col = CityScene(q, uv.y, asp, T, mo, mAct);

        // 斜雨丝（远景淡淡几缕）
        float rx = (q.x + uv.y * 0.22) * 70.0;
        float ry = (uv.y - q.x * 0.05) * 9.0 + T * 3.2;
        float2 rg = float2(rx, ry);
        float2 ri = floor(rg), rf = frac(rg);
        float rh = hash21(ri + 4.7);
        float rain = step(0.86, rh) * smoothstep(0.06, 0.0, abs(rf.x - 0.5))
                   * smoothstep(0.35, 0.0, rf.y) * smoothstep(0.05, 0.30, rf.y);
        col += float3(0.60, 0.70, 0.95) * rain * 0.10 * (0.5 + 0.5 * dens);
    }
    else
    {
        // ---- 雨夜湿街：倒映整座城市 + 水波 + 霓虹竖向拖影
        float dy = uv.y - flr;
        float depth = saturate(dy / (1.0 - flr));
        float wob = 0.006 * sin(dy * 150.0 + T * 1.6 + sin(q.x * 24.0 + T * 0.6) * 1.6)
                  + 0.003 * sin(dy * 360.0 - T * 2.1)
                  + 0.006 * (vnoise(float2(q.x * 10.0, dy * 60.0 + T * 0.5)) - 0.5);
        float2 ruv = float2(uv.x + wob * (0.35 + 0.65 * depth), flr - dy * 1.03);
        float2 rq  = float2((ruv.x - 0.5) * asp, ruv.y);
        float3 rc = CityScene(rq, ruv.y, asp, T, mo, mAct);
        col = rc * float3(0.66, 0.60, 0.74);

        // 路面水膜：横向波纹 + 沥青颗粒
        float rip = vnoise(float2(q.x * 7.0, dy * 80.0 + T * 0.35));
        float rip2 = sin(dy * 260.0 + sin(q.x * 28.0 + T * 1.1) * 2.4 + T * 1.8);
        col *= 0.86 + 0.26 * rip + 0.045 * rip2;
        col += float3(0.05, 0.03, 0.08) * (1.0 - depth) * 0.5;

        // 霓虹在积水里的竖向光带（柔和高光）
        float band = vnoise(float2(q.x * 5.0 + T * 0.15, dy * 3.0));
        col += float3(0.50, 0.18, 0.50) * smoothstep(0.55, 0.95, band) * (1.0 - depth * 0.55) * 0.22;
        // 近处渐暗（街沿暗角）
        col *= 1.0 - 0.42 * smoothstep(0.35, 1.0, depth);
        col = lerp(col, float3(0.030, 0.020, 0.060), smoothstep(0.72, 1.0, depth) * 0.45);
    }

    // 暗角 / 细颗粒 / 色调映射（轻微压暗高光让霓虹更通透）
    float vig = length((uv - 0.5) * float2(asp, 1.0)) / (0.5 * length(float2(asp, 1.0)));
    col *= 1.0 - 0.42 * smoothstep(0.45, 1.10, vig);
    col += (hash21(uv * res + frac(T)) - 0.5) * (3.5 / 255.0);
    col = col / (1.0 + 0.16 * col);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 萤火森林
// 月夜森林：深蓝青绿夜空、远处雾中针叶林、三层树干（树皮纹理 + 月光勾边 + 苔藓）与树冠、斜穿林间的月光束、苔藓地面与草叶、三层萤火虫（鼠标吸引）
static const char* kForestBgPS = R"(
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}

float2 hash22(float2 p)
{
    float n = frac(sin(dot(p, float2(127.1, 311.7))) * 43758.5453);
    float m = frac(sin(dot(p, float2(269.5, 183.3))) * 43758.5453);
    return float2(n, m);
}

float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}

float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(5.3, 9.1); a *= 0.5; }
    return v;
}

// ---- 远景针叶林剪影：尖塔形层叠枝叶
void ConiferRow(float2 q, float uvY, float cellW, float off, float groundY, float hMin, float hMax,
                float seed, float3 col, out float alpha, out float3 color)
{
    float u  = (q.x + off) / cellW;
    float bi = floor(u);
    float bf = frac(u);
    float r1 = hash21(float2(bi, seed));
    float r2 = hash21(float2(bi, seed + 4.2));
    float cx = 0.28 + 0.44 * r2;
    float h  = lerp(hMin, hMax, r1 * 0.6 + r2 * 0.4);
    float w  = h * 0.42;
    float dy = (groundY - uvY) / max(h, 1e-3);
    float layers = 5.0 + 2.0 * r2;
    float jag = 0.72 + 0.28 * abs(sin(dy * layers * 6.2831 + r1 * 10.0));
    float halfW = w * (1.0 - dy * 0.92) * jag;
    float inY = step(0.0, dy) * step(dy, 1.0);
    float m = smoothstep(halfW + 0.006, halfW - 0.006, abs(bf - cx)) * inY * step(0.22, r1);
    alpha = saturate(m);
    color = col;
}

// ---- 树干层：一排上细下粗、带树皮纹理与月光勾边的树干
void TrunkRow(float2 q, float uvY, float cellW, float off, float seed,
              float groundY, float wScale, float3 colDark, float3 colRim, float rimGain, float mossAmt,
              out float alpha, out float3 color)
{
    float u  = (q.x + off) / cellW;
    float bi = floor(u);
    float bf = frac(u);
    float r1 = hash21(float2(bi, seed));
    float r2 = hash21(float2(bi, seed + 5.3));
    float r3 = hash21(float2(bi, seed + 9.1));
    if (r1 < 0.16) { alpha = 0.0; color = float3(0.0, 0.0, 0.0); return; }

    float cx  = 0.20 + 0.60 * r2;
    float w   = (0.045 + 0.040 * r3) * wScale;
    float lean = (r3 - 0.5) * 0.26;
    float depth = saturate((groundY - uvY) / max(groundY + 0.06, 0.01));
    float cxi = cx + lean * (uvY - groundY) * 1.5 + 0.018 * sin(uvY * 6.5 + r1 * 9.0);
    float hw  = w * (0.42 + 0.68 * depth * depth + 0.30 * depth);
    hw *= 1.0 + 0.60 * smoothstep(0.07, 0.0, groundY - uvY);
    float rel = (bf - cxi) / max(hw, 1e-4);
    float d   = abs(rel);
    float body = smoothstep(1.22, 0.84, d) * step(uvY, groundY + 0.012);
    if (body < 0.004) { alpha = 0.0; color = float3(0.0, 0.0, 0.0); return; }

    // 树皮：竖向拉长的分形纹理
    float bark = fbm3(float2(rel * 3.2 + bi * 3.1, uvY * 18.0 + r1 * 5.0));
    float bark2 = vnoise(float2(rel * 9.0 + bi * 7.0, uvY * 46.0));
    float3 c = colDark * (0.66 + 0.60 * bark + 0.22 * bark2);

    // 月光勾边：朝月亮（画面左上方）的那一侧
    float sideLit = saturate(-rel);
    float rim = pow(sideLit, 1.7) * smoothstep(0.15, 1.0, d);
    c += colRim * rim * rimGain * (0.50 + 0.50 * bark) * 0.62;

    // 低处苔藓
    float moss = smoothstep(0.52, 0.92, fbm3(float2(q.x * 24.0 + bi, uvY * 28.0)))
               * smoothstep(groundY - 0.24, groundY, uvY);
    c = lerp(c, colDark * float3(0.60, 1.05, 0.72) + float3(0.010, 0.030, 0.016), moss * mossAmt);

    alpha = body;
    color = c;
}

// ---- 树冠：自顶部垂下的叶团（噪声撕出空隙，露出天空）
float CanopyMask(float2 q, float uvY, float T, float seed, float scale, float yBot, float thr)
{
    float2 p = float2(q.x * scale + seed * 3.1, uvY * scale * 1.5 + seed * 1.7);
    float n  = fbm4(p + float2(T * 0.010, T * 0.005));
    float n2 = vnoise(p * 5.5 + float2(T * 0.02, 2.0));
    float n3 = vnoise(p * 17.0 + 4.0);
    float cl = smoothstep(thr, thr + 0.18, n * 0.72 + n2 * 0.24 + n3 * 0.08);
    // 上密下疏：顶部全覆盖，往下被噪声撕成垂枝 + 细碎叶缘
    float edgeN = 0.12 * (n - 0.5) + 0.055 * sin(q.x * 9.0 + seed * 2.0)
                + 0.050 * (vnoise(float2(q.x * 21.0 + seed, 2.0)) - 0.5)
                + 0.030 * sin(q.x * 37.0 + seed * 5.0);
    float v = smoothstep(yBot + 0.05 + edgeN, yBot - 0.09 + edgeN, uvY);
    return saturate(cl * v);
}

// ---- 光柱：从左上斜穿林间的月光束
float3 GodRays(float2 q, float uvY, float T, float widthK, float gain)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    float s = q.x - (uvY - 0.05) * 0.42;
    [unroll] for (int k = 0; k < 4; ++k)
    {
        float fk = (float)k;
        float base = -0.60 + 0.30 * fk + 0.02 * sin(T * 0.045 + fk * 2.1);
        float w = (0.034 + 0.018 * fk) * widthK;
        float x = s - base - 0.06 * (uvY - 0.30);
        float beam = exp(-x * x / (w * w));
        float flick = 0.60 + 0.40 * sin(T * 0.20 + fk * 1.7 + uvY * 3.0);
        float dust = 0.52 + 0.48 * vnoise(float2(q.x * 3.2 + fk * 4.0, uvY * 6.0 - T * 0.04));
        sum += float3(0.62, 0.90, 0.70) * beam * flick * dust * (0.60 - 0.09 * fk);
    }
    sum *= smoothstep(1.05, 0.48, uvY) * smoothstep(-0.08, 0.22, uvY);
    return sum * gain;
}

// ---- 萤火虫层：每格一只，缓慢游动 + 呼吸闪烁 + 被鼠标吸引
float3 FireflyLayer(float2 q, float T, float2 mo, float mAct, float dens,
                    float scale, float seed, float drift, float rad, float gain, float3 cA, float3 cB)
{
    float3 sum = float3(0.0, 0.0, 0.0);
    float2 sp = q * scale + float2(sin(T * 0.06 + seed), cos(T * 0.045 + seed * 2.0)) * 0.30;
    float2 gi = floor(sp);
    float2 gf = frac(sp) - 0.5;
    float h = hash21(gi + seed * 7.3);
    float on = step(0.46, h) * saturate(dens * 0.85 + 0.25);
    if (on > 0.01)
    {
        float2 r = hash22(gi + seed * 3.1 + 1.7);
        float2 c = gi + 0.5 + (r - 0.5) * 0.66;
        float ph = r.x * 6.2831853;
        c += float2(sin(T * (0.20 + 0.16 * r.y) + ph) * 0.20,
                    cos(T * (0.17 + 0.13 * r.x) + ph * 1.7) * 0.16) * drift;
        // 鼠标轻轻把萤火虫引过来
        float2 mc = mo * scale;
        float2 tm = mc - c;
        float md = length(tm);
        c += tm / max(md, 1e-3) * min(md, 0.85) * 0.50 * mAct * exp(-md * 0.32);

        float2 dv = sp - c;
        float d = length(dv);
        if (d < 0.52)
        {
            float pulse = 0.45 + 0.55 * pow(0.5 + 0.5 * sin(T * (0.55 + 0.65 * r.y) + ph * 3.0), 1.6);
            float core = exp(-d * d / (rad * rad));
            float halo = exp(-d / (rad * 3.4)) * smoothstep(0.50, 0.30, d);
            float3 fc = lerp(cA, cB, r.x);
            sum += fc * (core * 1.70 + halo * 0.34) * pulse * gain * on;
            // 中心一点暖白
            sum += float3(1.0, 0.98, 0.80) * core * core * 0.55 * pulse * gain * on;
        }
    }
    return sum;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y);
    float  mAct = gM.z;
    float  dens = clamp(gM.w, 0.05, 3.0);
    float2 mo   = float2((gM.x - 0.5) * asp, gM.y);

    // ---- 夜空：上深蓝 → 地平线青绿，左上角月光透进来
    float3 col = lerp(float3(0.006, 0.020, 0.044), float3(0.020, 0.070, 0.082), smoothstep(0.0, 0.50, uv.y));
    col = lerp(col, float3(0.045, 0.130, 0.120), smoothstep(0.42, 0.80, uv.y));
    float2 moonP = float2(-0.40, 0.145);
    float  md    = length(q - moonP);
    col += float3(0.42, 0.68, 0.62) * exp(-md * 2.6) * 0.34;
    col += float3(0.70, 0.92, 0.85) * exp(-md * 9.0) * 0.26;
    float disc = smoothstep(0.042, 0.036, md);
    col = lerp(col, float3(0.90, 0.97, 0.95), disc * 0.75);

    // 稀疏星点
    {
        float2 sp = float2((q.x + asp * 0.5) * asp, uv.y) * 130.0;
        float2 gi = floor(sp), gf = frac(sp) - 0.5;
        float hh = hash21(gi + 5.1);
        float star = step(0.955, hh) * smoothstep(0.16, 0.02, length(gf - (hash22(gi + 2.0) - 0.5) * 0.5));
        col += float3(0.72, 0.90, 0.92) * star * (0.55 + 0.45 * sin(T * 0.7 + hh * 40.0)) * 0.55;
    }

    // ---- 远景雾中针叶林（两层）
    {
        float a; float3 c;
        ConiferRow(q, uv.y, 0.105, 0.13, 0.760, 0.20, 0.34, 3.1, float3(0.070, 0.150, 0.155), a, c);
        col = lerp(col, c, a * 0.72);
        ConiferRow(q, uv.y, 0.078, 0.57, 0.775, 0.16, 0.30, 9.4, float3(0.050, 0.115, 0.120), a, c);
        col = lerp(col, c, a * 0.86);
    }
    // 林间低雾
    col = lerp(col, float3(0.120, 0.270, 0.250), 0.26 * exp(-abs(uv.y - 0.775) * 18.0));
    col += GodRays(q, uv.y, T, 1.35, 0.40);

    // ---- 远景树干 + 树冠
    {
        float a; float3 c;
        TrunkRow(q, uv.y, 0.150, 0.37, 41.0, 0.785, 0.85,
                 float3(0.030, 0.070, 0.072), float3(0.44, 0.70, 0.62), 0.75, 0.5, a, c);
        col = lerp(col, c, a * 0.92);
        float can = CanopyMask(q, uv.y, T, 2.3, 3.6, 0.365, 0.44);
        col = lerp(col, lerp(float3(0.020, 0.062, 0.058), float3(0.085, 0.20, 0.15), vnoise(q * 18.0)), can * 0.82);
    }
    // 远层萤火（小而淡）
    col += FireflyLayer(q, T, mo, mAct, dens, 10.0, 1.3, 0.7, 0.032, 0.55, float3(1.0, 0.92, 0.42), float3(0.70, 1.0, 0.38));
    // 光柱（在树影之间穿过）
    col += GodRays(q, uv.y, T, 1.0, 0.62);
    col = lerp(col, float3(0.090, 0.220, 0.210), 0.20 * exp(-abs(uv.y - 0.700) * 12.0) * saturate(0.5 + 0.8 * fbm3(float2(q.x * 2.2 + T * 0.015, 1.0))));

    // ---- 中景树干 + 树冠
    {
        float a; float3 c;
        TrunkRow(q, uv.y, 0.215, 0.11, 57.0, 0.800, 1.10,
                 float3(0.018, 0.042, 0.045), float3(0.50, 0.80, 0.68), 1.25, 0.85, a, c);
        col = lerp(col, c, a * 0.97);
        float can = CanopyMask(q, uv.y, T, 4.7, 4.6, 0.320, 0.45);
        float shade = vnoise(q * 24.0) * 0.5 + fbm3(q * 9.0) * 0.5;
        col = lerp(col, lerp(float3(0.012, 0.040, 0.038), float3(0.075, 0.185, 0.135), shade) * (0.72 + 0.56 * vnoise(q * 62.0)), can * 0.90);
    }
    // 中景萤火
    col += FireflyLayer(q, T, mo, mAct, dens, 6.4, 7.9, 1.0, 0.060, 0.95, float3(1.0, 0.92, 0.42), float3(0.68, 1.0, 0.36));

    // ---- 近景大树干 + 顶部浓密树冠（深色剪影，压住画面上沿）
    {
        float a; float3 c;
        TrunkRow(q, uv.y, 0.330, 0.83, 73.0, 0.830, 1.55,
                 float3(0.008, 0.020, 0.024), float3(0.44, 0.72, 0.62), 1.45, 0.70, a, c);
        col = lerp(col, c, a * 0.99);
        float can = CanopyMask(q, uv.y, T, 7.1, 5.4, 0.300, 0.47);
        float shade = vnoise(q * 30.0) * 0.55 + fbm3(q * 11.0) * 0.45;
        col = lerp(col, lerp(float3(0.006, 0.022, 0.022), float3(0.055, 0.145, 0.105), shade) * (0.70 + 0.60 * vnoise(q * 74.0)), can * 0.94);
    }

    // ---- 林地：起伏的苔藓地面 + 草叶 + 受光斑
    {
        float groundY = 0.808 + 0.020 * sin(q.x * 1.9 + 0.7)
                      + 0.018 * (fbm3(float2(q.x * 2.6 + 3.0, 0.7)) - 0.5)
                      + 0.040 * max(fbm3(float2(q.x * 6.5 + 2.0, 1.3)) - 0.42, 0.0);
        float gMask = smoothstep(groundY - 0.004, groundY + 0.004, uv.y);
        float gDepth = saturate((uv.y - groundY) / max(1.0 - groundY, 0.001));
        float3 moss = lerp(float3(0.060, 0.130, 0.082), float3(0.008, 0.026, 0.028), smoothstep(0.0, 0.75, gDepth));
        float litP = smoothstep(0.42, 0.86, fbm3(float2(q.x * 4.6 + 1.5, uv.y * 10.0)));
        moss += float3(0.110, 0.200, 0.095) * litP * (0.30 + 0.70 * smoothstep(0.30, 0.0, gDepth));
        float blade = vnoise(float2(q.x * 110.0, uv.y * 16.0));
        moss *= 0.70 + 0.52 * blade;
        moss += float3(0.02, 0.05, 0.03) * vnoise(q * 40.0);
        col = lerp(col, moss, gMask);

        // 画面最下沿的草叶剪影
        float bladeH = 0.020 + 0.045 * hash21(float2(floor(q.x * 60.0), 3.7));
        float bladeX = frac(q.x * 60.0);
        float grass = smoothstep(0.45, 0.10, abs(bladeX - 0.5))
                    * smoothstep(1.0 - bladeH, 1.0 - bladeH * 0.4, uv.y);
        col = lerp(col, float3(0.006, 0.020, 0.018), saturate(grass) * 0.85);
    }

    // ---- 大颗虚化萤火（前景 bokeh）
    col += FireflyLayer(q, T, mo, mAct, dens, 3.4, 13.7, 1.7, 0.110, 0.34, float3(1.0, 0.88, 0.40), float3(0.62, 1.0, 0.34));
    // 鼠标附近微光（把萤火虫揽过来时的暖光）
    col += float3(1.0, 0.88, 0.42) * exp(-length(q - mo) * 4.0) * mAct * 0.10;

    // ---- 暗角 / 颗粒 / 色调映射
    float vig = length((uv - 0.5) * float2(asp, 1.0)) / (0.5 * length(float2(asp, 1.0)));
    col *= 1.0 - 0.46 * smoothstep(0.42, 1.08, vig);
    col += (hash21(uv * res + frac(T)) - 0.5) * (3.5 / 255.0);
    col = col / (1.0 + 0.10 * col);
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 位图壁纸（等比铺满屏幕，超出部分裁掉）
static const char* kBgImagePS = R"(
cbuffer Ocean : register(b0) { float4 gUV; };   // xy = uv 缩放, zw = uv 偏移
Texture2D    gTex : register(t0);
SamplerState gSmp : register(s0);

struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float4 PSMain(FSOut i) : SV_Target
{
    float2 uv = float2(i.uv.x, 1.0 - i.uv.y) * gUV.xy + gUV.zw;
    return float4(gTex.Sample(gSmp, uv).rgb, 1.0);
}
)";

// ---------------------------------------------------------------- HUD 文本
static const char* kHudVS = R"(
cbuffer Hud : register(b0)
{
    float4 gRect;    // xy = 左上角(px), zw = 尺寸(px)
    float4 gResAlpha;// xy = 屏幕宽高, z = 整体透明度, w = 绕矩形中心旋转角(弧度，0 = 不转)
};

struct VSIn  { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct PSIn  { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

PSIn VSMain(VSIn i)
{
    float2 loc = (i.uv - 0.5) * gRect.zw;
    const float rot = gResAlpha.w;
    if (rot != 0.0)
    {
        const float c = cos(rot), s = sin(rot);
        loc = float2(loc.x * c - loc.y * s, loc.x * s + loc.y * c);
    }
    float2 px = gRect.xy + gRect.zw * 0.5 + loc;
    PSIn o;
    o.pos = float4(px.x / gResAlpha.x * 2.0 - 1.0,
                   1.0 - px.y / gResAlpha.y * 2.0, 0.0, 1.0);
    o.uv = i.uv;
    return o;
}
)";

static const char* kHudPS = R"(
cbuffer Hud : register(b0)
{
    float4 gRect;
    float4 gResAlpha;
};

Texture2D    gTex : register(t0);
SamplerState gSmp : register(s0);

struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float4 PSMain(PSIn i) : SV_Target
{
    float4 c = gTex.Sample(gSmp, i.uv);
    return float4(c.rgb, c.a * gResAlpha.z);
}
)";

// ---------------------------------------------------------------- UI 圆角面板 / 阴影（SDF）
// 一张单位四边形覆盖像素矩形，像素着色器算圆角矩形有符号距离，
// 得到抗锯齿圆角、上下渐变、内描边；也可切换成柔和外阴影。
static const char* kUIVS = R"(
cbuffer Panel : register(b0)
{
    float4 gRect;    // xy = 四边形左上角(px), zw = 四边形尺寸(px)（阴影时含外扩边距）
    float4 gRes;     // xy = 屏幕宽高, z = 全局透明度
    float4 gBox;     // 圆角矩形本体 xy=左上, zw=尺寸(px)
    float4 gFillA;   // 顶部 rgba
    float4 gFillB;   // 底部 rgba
    float4 gParams;  // x=圆角半径 y=描边宽 z=阴影模糊 w=模式(0 面板 / 1 阴影)
    float4 gBorder;  // 描边 rgba
};
struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; };
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
PSIn VSMain(VSIn i)
{
    float2 px = gRect.xy + i.uv * gRect.zw;
    PSIn o;
    o.pos = float4(px.x / gRes.x * 2.0 - 1.0, 1.0 - px.y / gRes.y * 2.0, 0.0, 1.0);
    o.uv = i.uv;
    return o;
}
)";

static const char* kUIPS = R"(
cbuffer Panel : register(b0)
{
    float4 gRect;
    float4 gRes;
    float4 gBox;
    float4 gFillA;
    float4 gFillB;
    float4 gParams;
    float4 gBorder;
};
Texture2D gBack : register(t0);
SamplerState gSmp : register(s0);
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float RoundBoxSDF(float2 px, float4 box, float r)
{
    float2 h = box.zw * 0.5;
    float2 q = abs(px - box.xy - h) - (h - r);
    return length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
}

float4 PSMain(PSIn i) : SV_Target
{
    float2 px = gRect.xy + i.uv * gRect.zw;
    float  d  = RoundBoxSDF(px, gBox, gParams.x);

    if (gParams.w > 1.5) {                       // 真毛玻璃：模糊背景 + 染色渐变 + 细亮边
        float4 tint = lerp(gFillA, gFillB, saturate(i.uv.y));
        float3 bg   = gBack.Sample(gSmp, px / gRes.xy).rgb;
        float3 col  = lerp(bg, tint.rgb, saturate(tint.a));
        float fillCov = 1.0 - smoothstep(-0.75, 0.75, d);
        float bw = gParams.y;
        if (bw > 0.0) {
            float outer = smoothstep(-bw - 0.75, -bw + 0.75, d);
            float inner = smoothstep(-0.75, 0.75, d);
            float ring  = saturate(outer - inner) * gBorder.a;
            col = lerp(col, gBorder.rgb, ring);
        }
        return float4(col, fillCov * gRes.z);
    }

    if (gParams.w > 0.5) {                       // 柔和外阴影
        float a = 1.0 - smoothstep(0.0, max(gParams.z, 0.001), d);
        a *= smoothstep(-0.75, 0.75, d);   // 形状内部不留阴影（否则圆角外的方形三角区会出现暗角残留）
        return float4(0.0, 0.0, 0.0, a * gRes.z);
    }

    float fillCov = 1.0 - smoothstep(-0.75, 0.75, d);
    float4 col = lerp(gFillA, gFillB, saturate(i.uv.y));
    float a = fillCov * col.a;

    float bw = gParams.y;
    if (bw > 0.0) {
        float outer = smoothstep(-bw - 0.75, -bw + 0.75, d);
        float inner = smoothstep(-0.75, 0.75, d);
        float ring  = saturate(outer - inner);
        col.rgb = lerp(col.rgb, gBorder.rgb, ring);
        a = max(a, ring * gBorder.a);
    }
    return float4(col.rgb, a * gRes.z);
}
)";

// ---------------------------------------------------------------- 星球日出（轨道破晓 · 参考真实"日冕日出"视频前 15 秒）
// 纯程序化：漆黑行星剪影 + 一线亮边 → 太阳从弧线后探出成金色钻石环 → 大气点亮暖金云顶与冷蓝边
// 时间轴：32 秒一循环（前 16 秒日出、后 16 秒日落），r 为参考片时间（0~15.5 秒）
//   r 0~7   黎明前：细亮边由灰白转暖金，右端熄灭位置随时间外扩
//   r 7~11  太阳探头 → 钻石环：亮团 + 扇形光幕 + 星芒，弧线外右侧浮起暖色尘埃高云带
//   r 11~16 日面脱离升起：金色日晕、内侧奶油金云顶 + 橙金云层，远侧亮边转为冷蓝白
// 交互：无（纯自动播放，画面不随鼠标偏移）；density 控制星野疏密（F3/F4）
static const char* kSpaceSunriseBgPS = R"(cbuffer Ocean : register(b0) { float4 gP; float4 gM; };
struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

float hash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * 0.1031);
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.x + p3.y) * p3.z);
}
float2 hash22(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * float3(0.1031, 0.1030, 0.0973));
    p3 += dot(p3, p3.yzx + 33.33);
    return frac((p3.xx + p3.yz) * p3.zy);
}
float vnoise(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i);
    float b = hash21(i + float2(1.0, 0.0));
    float c = hash21(i + float2(0.0, 1.0));
    float d = hash21(i + float2(1.0, 1.0));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(17.1, 3.7); a *= 0.5; }
    return v;
}
float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; ++i) { v += a * vnoise(p); p = p * 2.03 + float2(17.1, 3.7); a *= 0.5; }
    return v;
}

// ---------------------------------------------------------------- 深空星野（随相机缓慢漂移）
float3 StarField(float2 p, float T, float dens)
{
    float3 acc = 0.0;
    float dk = clamp(dens, 0.4, 2.4);
    for (int L = 0; L < 4; ++L)
    {
        float fl = (float)L;
        float sc = 32.0 + fl * 24.0;
        float2 g = p * sc + fl * float2(11.7, 5.3);
        float2 id = floor(g);
        float2 f = frac(g) - 0.5;
        float h = hash21(id + fl * 7.31);
        float thr = 0.885 - fl * 0.010 - (dk - 1.0) * 0.030;
        float on = step(thr, h);
        float2 off = (hash22(id + 3.1) - 0.5) * 0.72;
        float2 dv = (f - off) / sc;                      // 与星心的距离（高度归一化坐标）
        float dd = length(dv);
        float rb = hash21(id + 53.0);
        float b = 0.030 + 1.15 * pow(rb, 26.0);
        float rad = 0.00055 + 0.00085 * b;
        float tw = 0.84 + 0.16 * sin(T * (0.55 + h * 2.0) + h * 47.0);
        float core = smoothstep(rad, rad * 0.10, dd);
        float halo = exp(-dd / (rad * 2.6)) * 0.055 * smoothstep(0.22, 0.85, b);
        float2 q2 = dv / max(rad, 1e-4);
        float cross = (exp(-abs(q2.y) * 1.6) * smoothstep(5.0, 0.0, abs(q2.x))
                     + exp(-abs(q2.x) * 1.6) * smoothstep(5.0, 0.0, abs(q2.y))) * step(0.978, rb) * 0.10;
        float temp = hash21(id + 23.0);
        float3 tint = lerp(float3(0.72, 0.83, 1.0), float3(1.0, 0.86, 0.68), temp);
        acc += tint * (core * b + halo * b + cross * b) * tw * on * (0.75 + 0.25 * dk);
    }
    return acc;
}

// ---------------------------------------------------------------- 远处星系（拉长的纺锤形光斑）
float3 Galaxy(float2 p, float2 c, float ang, float len, float bright)
{
    float2 d = p - c;
    float ca = cos(ang), sa = sin(ang);
    float2 e = float2(d.x * ca + d.y * sa, -d.x * sa + d.y * ca);
    float2 ec = e / float2(len * 0.30, len * 0.17);
    float2 ed = e / float2(len * 1.00, len * 0.34);
    float core = exp(-dot(ec, ec));
    float disk = exp(-pow(ed.x, 2.0) - pow(ed.y, 2.0));
    float tex = fbm3(float2(e.x * 85.0, e.y * 150.0) + 5.0);
    float v = core * 0.95 + disk * (0.22 + 0.34 * tex);
    return lerp(float3(0.74, 0.83, 1.0), float3(1.0, 0.95, 0.90), core * 0.6) * v * bright;
}

float4 PSMain(FSOut i) : SV_Target
{
    float2 res = gP.xy;
    float  T   = gP.z;
    float2 uv  = float2(i.uv.x, 1.0 - i.uv.y);
    float  asp = res.x / res.y;
    float2 q   = float2((uv.x - 0.5) * asp, uv.y);
    float  aa  = 1.3 / res.y;                              // 约 1.3px 抗锯齿宽度（高度归一化坐标）
    float  dens = clamp(gM.w, 0.05, 3.0);

    // ---- 时间轴：32 秒一循环（前 16 秒日出、后 16 秒日落），r = 参考片时间 0~15.5 秒
    float u = T - 32.0 * floor(T / 32.0);
    float r = 15.5 * (0.5 - 0.5 * cos(6.28318530718 * u / 32.0));

    // ---- 行星圆：圆心与半径随 r 缓慢漂移（轨道视角变化，不响应鼠标）
    float  Cx = -1.008 + 0.01073 * r;
    float  Cy =  3.161 + 0.01513 * r;
    float  Rd =  2.888 + 0.01053 * r;
    float2 pc = float2(Cx, Cy);
    float2 pd = q - pc;
    float  rd = length(pd);
    float  d  = rd - Rd;                                   // 到边缘的有符号距离（<0 行星内）
    float2 lp = pc + pd / max(rd, 1e-4) * Rd;              // 边缘最近点

    // ---- 太阳：从弧线后方升起，圆心相对当地弧线的高度随 r 变化
    float Sx = -0.256 + 0.0075 * (r - 10.0);
    // 高度：出环前贴着边缘缓慢上浮（r<8 完全藏在地平线下），脱离后越升越快
    float s8 = max(r - 8.0, 0.0);
    float hs = (r < 8.0) ? (-0.030 + 0.018 * smoothstep(6.9, 8.0, r))
                         : (-0.012 + 0.023 * s8 - 0.003875 * s8 * s8 + 0.0004375 * s8 * s8 * s8);
    float footY = Cy - sqrt(max(Rd * Rd - (Sx - Cx) * (Sx - Cx), 0.0));
    float2 S  = float2(Sx, footY - hs);

    // ---- 阶段包络
    float sunA  = smoothstep(7.05, 8.30, r);               // 太阳探头
    float burst = smoothstep(7.20, 9.40, r) * (1.0 - smoothstep(10.4, 12.0, r));   // 钻石环强光
    float dayK  = smoothstep(8.20, 13.4, r);               // 完全升起：冷蓝大气 + 云顶

    // ---- 沿边缘坐标（相对太阳脚下点的横向偏移）
    float dx = lp.x - Sx;

    // ---- 亮边沿边缘的强度：中心最亮，向两侧衰减；右端熄灭的位置随时间向外扩展
    float rimLevel = 0.59 + 0.44 * smoothstep(0.0, 4.0, r);
    float dip0a = 0.06 + 0.94 * smoothstep(-0.62, 0.02, dx);            // 破晓：左端几乎全暗
    float dip0b = 0.28 + 0.72 * smoothstep(-0.62, -0.02, dx);
    float dip0  = lerp(dip0a, dip0b, smoothstep(0.0, 2.5, r));
    float lateL = 0.74 + 0.26 * smoothstep(-0.52, -0.34, dx);           // 升起后：左端也被照亮
    float rimL  = lerp(dip0, lateL, smoothstep(1.2, 8.0, r));
    float fall0   = 1.0 - smoothstep(0.12, 0.74, dx);                   // 破晓：太阳右侧仍黑
    float fallMid = 1.0 - smoothstep(0.25, 0.95, dx);
    float fall8   = 1.0 - smoothstep(0.30, 1.10, dx);                   // 探头：右端亮到约 0.8q
    float lateR   = 1.0 - 0.50 * smoothstep(0.38, 0.64, dx) - 0.36 * smoothstep(0.86, 1.14, dx);
    float rimR_a  = lerp(fall0, fallMid, smoothstep(2.5, 7.5, r));
    float rimR_b  = lerp(fallMid, fall8, smoothstep(6.0, 8.2, r));
    float rimR    = lerp(lerp(rimR_a, rimR_b, smoothstep(5.3, 5.8, r)), lateR, smoothstep(9.0, 12.5, r));
    float rimA    = rimLevel * rimL * rimR;

    // 太阳脚下的受光区（随升起逐渐变宽）
    float sunW = exp(-pow((dx - 0.03) / (0.42 + 0.17 * dayK), 2.0));
    float ringGlow = smoothstep(6.4, 8.8, r) * (1.0 - smoothstep(10.8, 13.2, r));

    float warmZone  = exp(-pow((dx - 0.04) / 0.40, 2.0));
    float earlyWarm = smoothstep(0.6, 4.6, r);
    float warmMix   = max(max(earlyWarm * (1.0 - 0.86 * dayK * (1.0 - warmZone)), dayK * warmZone), 0.22 * (1.0 - dayK));

    float3 cCool = float3(0.88, 0.94, 1.03);
    float3 cWarm = float3(1.00, 0.87, 0.66);
    float3 rimCol = lerp(cCool, cWarm, warmMix);

    // ---- 亮边横截面
    float inM  = smoothstep(aa, -aa, d);                   // 1 = 行星内
    float outM = 1.0 - inM;
    float din  = max(-d, 0.0);
    float dout = max( d, 0.0);

    float coreW = lerp(0.0018, 0.0021, smoothstep(0.0, 8.0, r)) + 0.0019 * ringGlow * exp(-pow((dx - 0.06) / 0.38, 2.0));
    float core  = exp(-pow(d / coreW, 2.0));
    float softW = lerp(0.0045, 0.025, smoothstep(2.0, 12.0, r) * (0.55 + 0.45 * warmZone));
    float skirt = exp(-din / softW) * smoothstep(1.0, 7.0, r);
    float outW  = lerp(0.0028, 0.0046, smoothstep(0.0, 9.0, r));
    float outG  = exp(-dout / outW);

    float3 coreC = rimCol * (rimA * 0.88 * core);

    // ================================================================ 行星内侧（暗面 + 亮边裙光 + 云顶）
    float3 body = float3(0.0, 0.0, 0.0);
    // 暗面被大气折射染上的极淡暖光
    body += float3(0.030, 0.022, 0.015) * (0.55 + 0.45 * exp(-length(q - S) * 1.8)) * smoothstep(5.0, 12.5, r);
    // 亮边内侧：暖色裙边 + 宽幅柔光（集中在受光区，远离太阳一侧逐渐消失）
    body += lerp(float3(0.99, 0.72, 0.44), rimCol, 0.35) * (rimA * (0.20 + 0.44 * smoothstep(3.0, 11.5, r)) * (0.12 + 0.88 * sunW) * skirt * inM);
    // 升起后左侧常年受光的冷白大气内辉
    body += lerp(float3(0.94, 0.96, 1.02), rimCol, 0.3) * (0.15 * dayK * exp(-din / 0.035) * smoothstep(-0.08, -0.42, dx) * inM);
    body += lerp(float3(0.95, 0.66, 0.40), rimCol, 0.50) * (rimA * 0.06 * (0.2 + 0.8 * sunW) * exp(-din / 0.055) * inM);
    // 太阳贴着边缘时的鼓包辉光（钻石环阶段最亮）
    body += float3(1.0, 0.86, 0.66) * (ringGlow * exp(-pow((dx - 0.04) / 0.34, 2.0)) * (0.24 + 0.66 * burst) * (0.60 * exp(-din / 0.015) + 0.40 * exp(-din / 0.050)) * inM);

    // 云顶：贴着内缘的暖金云团（被大气照亮的高云），太阳附近最亮，向右渐弱
    float cloudAmp = smoothstep(9.2, 13.0, r);
    if (cloudAmp > 0.001 && inM > 0.5)
    {
        float along = dx + 0.012 * r;
        float dep = din;
        float2 c1 = float2(along * 16.0, dep * 54.0);
        float2 c2 = float2(along * 34.0 + 5.0, dep * 100.0 + 3.0);
        float f1 = fbm4(c1);
        float f2 = fbm4(c2 + f1 * 1.2);
        float tex = f1 * 0.50 + f2 * 0.50;
        float patch = 0.30 + 0.70 * smoothstep(0.34, 0.60, fbm3(float2(along * 4.0 + 9.0, 3.3)));
        float envX = smoothstep(-0.36, -0.06, dx) * (1.0 - smoothstep(0.34, 0.60, dx));
        float envR = 1.0 - 0.62 * smoothstep(-0.05, 0.50, dx);
        float ck = cloudAmp * envX * envR * patch * (0.60 + 0.40 * cloudAmp) * inM;
        // 贴边的亮云顶（奶油金）+ 下方的橙金云层 + 更深的暖色烟霭
        float depTop  = smoothstep(0.0, 0.004, dep) * exp(-max(dep - 0.006, 0.0) / 0.009);
        float depDeep = smoothstep(0.003, 0.015, dep) * exp(-max(dep - 0.016, 0.0) / 0.020);
        float depWide = smoothstep(0.0, 0.016, dep) * exp(-max(dep - 0.018, 0.0) / 0.026);
        float wisp = 0.68 + 0.32 * fbm3(c2 * 2.3 + 11.0);
        float tuft = smoothstep(0.425, 0.585, tex) * wisp;
        float tuft2 = smoothstep(0.445, 0.600, tex + 0.02);
        float3 cTop  = lerp(float3(1.0, 0.86, 0.66), float3(1.0, 0.96, 0.88), smoothstep(0.50, 0.72, tex));
        float3 cMid  = float3(1.0, 0.70, 0.40);
        float3 cBase = lerp(float3(0.96, 0.56, 0.28), float3(1.0, 0.80, 0.54), f2);
        body += cBase * (0.30 * ck * depWide);
        body += cTop  * (0.90 * ck * depTop * tuft);
        body += cMid  * (0.46 * ck * depDeep * tuft2);
    }

    // ================================================================ 天空（星野 + 星系 + 亮边外侧 + 尘埃带 + 太阳）
    float3 sky = float3(0.0034, 0.0040, 0.0064);
    float2 qs  = q - float2(0.0101, -0.0089) * T;                 // 星野随相机向右上缓慢漂移
    sky += StarField(qs, T, dens);
    sky += Galaxy(qs, float2(-0.822, 0.262), -0.26, 0.050, 0.24);   // 左上角主星系（随星野漂移）
    sky += Galaxy(qs, float2(-0.050, 0.620),  0.42, 0.042, 0.15);
    sky += Galaxy(qs, float2(-1.500, 0.950), -0.55, 0.046, 0.15);
    sky += Galaxy(qs, float2( 0.550, 0.350),  0.20, 0.038, 0.13);

    // 亮边外侧细晕
    float3 rimSky = lerp(float3(0.58, 0.74, 1.02), cWarm, warmMix * 0.45) * (rimA * (0.66 * outG + 0.05 * exp(-dout / 0.030)) * outM);

    // 弧线外右侧的暖色尘埃/高云带（太阳刚探出时最明显，随后淡去）
    float veilK = smoothstep(6.0, 8.8, r) * (1.0 - smoothstep(10.2, 13.2, r)) * outM;
    float vEnv  = 0.45 + 0.75 * exp(-pow((dx - 0.45 - 0.07 * (r - 9.0)) / 0.42, 2.0));
    float vProf = smoothstep(0.0, 0.030, dout) * exp(-pow(max(dout - 0.034, 0.0) / 0.085, 2.0));
    float vTex  = 0.55 + 0.65 * fbm4(float2(dx * 3.0 - 0.05 * r, dout * 10.0) + float2(7.0, 2.0));
    float3 veil = float3(0.98, 0.76, 0.54) * (0.23 * veilK * vEnv * vProf * vTex);

    // 太阳：光晕（跨过亮边）+ 日面 + 星芒光柱 + 钻石环
    float2 dvS = q - S;
    float  rs  = length(dvS);
    float  haloA = sunA * (1.0 + 0.06 * burst);
    float  halo  = (0.60 * exp(-rs / 0.050) + 0.40 * exp(-rs / 0.150) + 0.042 * exp(-rs / 0.240)) * haloA;
    float3 haloCol = lerp(float3(1.0, 0.83, 0.61), float3(1.0, 0.94, 0.82), smoothstep(0.028, 0.0, rs));
    float3 sunGlow = haloCol * halo;

    float disk  = smoothstep(0.040, 0.023, rs) * 0.38;
    float coreS = smoothstep(0.020, 0.007, rs);
    float3 diskCol = lerp(float3(1.0, 0.80, 0.58), float3(1.0, 1.0, 0.97), coreS);
    float3 diskC = diskCol * ((disk + coreS * 0.85) * sunA);

    float2 dn  = dvS / max(rs, 1e-4);
    float ang  = atan2(dn.x, -dn.y);                       // 0 = 正上方
    float wob  = 0.05 * sin(T * 0.43) + 0.03 * sin(T * 1.07 + 1.7);
    // 柔和扇形光幕 + 几根细星芒
    float fan  = pow(max(cos(ang), 0.0), 5.0) * 0.45
               + pow(max(cos(ang - 0.55), 0.0), 14.0) * 0.30 + pow(max(cos(ang + 0.55), 0.0), 14.0) * 0.30
               + pow(max(cos(ang - 1.10), 0.0), 20.0) * 0.16 + pow(max(cos(ang + 1.10), 0.0), 20.0) * 0.16;
    float spike = pow(max(cos(ang - wob), 0.0), 90.0) * (0.34 + 0.16 * dayK)
                + (pow(abs(cos(ang - 0.66 + wob)), 220.0) + pow(abs(cos(ang + 0.66 - wob)), 220.0)) * 0.20 * burst
                + (pow(abs(cos(ang - 1.18)), 300.0) + pow(abs(cos(ang + 1.18)), 300.0)) * 0.12 * burst;
    float rayAmp = (0.07 + 0.07 * dayK) + 0.34 * burst;
    float rays   = (fan * exp(-rs / 0.16) * 0.44 + spike * exp(-rs / 0.085) * 0.50) * rayAmp * sunA;
    float3 rayC  = float3(1.0, 0.90, 0.74) * rays;

    float2 gdv = q - float2(Sx, footY);
    float ring = exp(-pow(gdv.x / 0.110, 2.0) - pow(gdv.y / 0.045, 2.0)) * burst;
    float3 ringC = float3(1.0, 0.90, 0.74) * (ring * 0.34 * sunA);

    // ---- 合成：行星内外沿边缘抗锯齿混合；太阳光晕在行星一侧也透出一部分
    float3 skyAll  = sky + rimSky + veil + coreC + sunGlow + diskC + rayC + ringC;
    float3 bodyAll = body + coreC + sunGlow * 0.42;
    float3 col = lerp(skyAll, bodyAll, inM);

    // ---- 输出：高光柔和收肩 + 轻微暗角 + 胶片颗粒
    col = max(col, 0.0);
    float3 hi = max(col - 0.76, 0.0);
    col = min(col, 0.76) + 0.24 * (1.0 - exp(-hi / 0.24));
    float vig = smoothstep(1.25, 0.35, length(float2((uv.x - 0.5) * 1.05, (uv.y - 0.5) * 1.0)));
    col *= 0.90 + 0.10 * vig;
    col += (hash21(q * 173.0 + T * 13.0) - 0.5) * 0.0045;
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 狼啸月（参考「狼对月狂啸」海报 · 程序化动态壁纸）
// 纯程序化：深蓝夜空 + 满月星野 + 蓝色云雾光柱 + 黑色嶙峋山崖 + 狼剪影
// 时间轴：28 秒一循环 —— 狼沿山脊奔跑登顶 → 仰头对月狂啸（轮廓取自参考图）→ 收势淡出无缝重来
// 交互：密度 F3/F4 控制星野疏密；画面纯自动播放，不随鼠标偏移
static const char* kWolfHowlBgPS = R"(// ---------------------------------------------------------------- 狼啸月（参考「狼对月狂啸」海报 · 程序化动态壁纸）
// 纯程序化：深蓝夜空 + 满月星野 + 青蓝云雾光幕 + 嶙峋黑崖 + 狼剪影（无任何文字）
// 时间轴：28 秒循环 —— 狼沿山脊奔跑登顶 → 仰头对月狂啸（轮廓取自参考图）→ 溶入夜色无缝重来
// 已按参考图校准：天空/云雾亮度、月亮半径与光晕、山脊台阶与崖壁、狼的尺寸与站位（bbox 对齐）
// 交互：F3/F4 密度控制星野疏密；画面纯自动播放，不随鼠标偏移
cbuffer Ocean : register(b0) { float4 gP; float4 gM; };
struct FSOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };

// ============================================================ 基础工具
float hash21(float2 p)
{
    p = frac(p * float2(123.34, 456.21));
    p += dot(p, p + 45.32);
    return frac(p.x * p.y);
}
float noise2(float2 p)
{
    float2 i = floor(p), f = frac(p);
    f = f * f * (3.0 - 2.0 * f);
    float a = hash21(i), b = hash21(i + float2(1, 0));
    float c = hash21(i + float2(0, 1)), d = hash21(i + float2(1, 1));
    return lerp(lerp(a, b, f.x), lerp(c, d, f.x), f.y);
}
float fbm3(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 3; i++) { v += a * noise2(p); p = p * 2.03 + float2(17.1, 9.7); a *= 0.5; }
    return v;
}
float fbm4(float2 p)
{
    float v = 0.0, a = 0.5;
    for (int i = 0; i < 4; i++) { v += a * noise2(p); p = p * 2.02 + float2(11.3, 5.9); a *= 0.5; }
    return v;
}
float smin(float a, float b, float k)
{
    float h = saturate(0.5 + 0.5 * (b - a) / k);
    return lerp(b, a, h) - k * h * (1.0 - h);
}
float sdSeg(float2 p, float2 a, float2 b, float ra, float rb)
{
    float2 pa = p - a, ba = b - a;
    float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-6));
    return length(pa - ba * h) - lerp(ra, rb, h);
}
float sdTri(float2 p, float2 a, float2 b, float2 c)
{
    float2 e0 = b - a, e1 = c - b, e2 = a - c;
    float2 v0 = p - a, v1 = p - b, v2 = p - c;
    float2 pq0 = v0 - e0 * saturate(dot(v0, e0) / max(dot(e0, e0), 1e-6));
    float2 pq1 = v1 - e1 * saturate(dot(v1, e1) / max(dot(e1, e1), 1e-6));
    float2 pq2 = v2 - e2 * saturate(dot(v2, e2) / max(dot(e2, e2), 1e-6));
    float s = sign(e0.x * e2.y - e0.y * e2.x);
    float2 d = min(min(float2(dot(pq0, pq0), s * (v0.x * e0.y - v0.y * e0.x)),
                       float2(dot(pq1, pq1), s * (v1.x * e1.y - v1.y * e1.x))),
                       float2(dot(pq2, pq2), s * (v2.x * e2.y - v2.y * e2.x)));
    return -sqrt(d.x) * sign(d.y);
}

// ============================================================ 山崖轮廓（参考图 1920×1080 逐点复刻，已去文字）
// 参考图坐标：x 0..1920（左→右）、y 0..1080（上→下，向下为正）；岩体 = { y > ridgeRef(x) 且 x < cliffRef(y) }
static const float2 kRidgePts[55] = {
    float2(0.0, 1076.0), float2(27.0, 1076.0), float2(38.0, 1074.0), float2(82.0, 1075.0), float2(92.0, 1073.0),
    float2(105.0, 1073.0), float2(119.0, 1069.0), float2(139.0, 1070.0), float2(157.0, 1066.0), float2(187.0, 1065.0),
    float2(196.0, 1061.8), float2(210.0, 1059.6), float2(220.0, 1052.2), float2(230.0, 1053.2), float2(241.0, 1050.4),
    float2(258.0, 1043.6), float2(292.0, 1035.8), float2(301.0, 1029.8), float2(313.0, 1030.0), float2(319.0, 1028.6),
    float2(326.0, 1023.8), float2(337.0, 1012.0), float2(347.0, 1005.2), float2(352.0, 1005.8), float2(363.0, 1003.6),
    float2(378.0, 998.0), float2(388.0, 999.4), float2(395.0, 1004.4), float2(397.0, 1004.4), float2(416.0, 990.0),
    float2(435.0, 983.6), float2(443.0, 985.0), float2(454.0, 993.2), float2(461.0, 994.8), float2(475.0, 985.0),
    float2(483.0, 984.6), float2(490.0, 980.8), float2(500.0, 971.8), float2(513.0, 954.4), float2(517.0, 953.2),
    float2(524.0, 955.8), float2(529.0, 954.0), float2(540.0, 941.4), float2(565.0, 927.0), float2(578.0, 922.2),
    float2(589.0, 923.0), float2(601.0, 926.6), float2(616.0, 921.2), float2(644.0, 906.4), float2(652.0, 906.5),
    float2(672.0, 904.8), float2(700.0, 903.2), float2(740.0, 901.8), float2(770.0, 900.8), float2(776.0, 903.0),
};
static const float2 kCliffPts[17] = {
    float2(776.0, 902.5), float2(775.7, 908.0), float2(776.3, 914.0), float2(781.0, 926.0), float2(781.0, 940.0),
    float2(779.0, 946.0), float2(782.0, 967.0), float2(778.0, 975.0), float2(764.7, 992.0), float2(761.0, 1004.0),
    float2(761.0, 1011.0), float2(757.0, 1022.0), float2(758.0, 1036.0), float2(756.0, 1054.0), float2(751.3, 1065.0),
    float2(743.7, 1075.0), float2(743.0, 1080.0),
};

// 山脊线 y = ridgeRef(x)：控制点取自参考图剪影顶缘（左下角缓升 → 崖顶平台）
float ridgeRef(float x)
{
    float y = kRidgePts[0].y;
    for (int i = 0; i < 54; i++)
    {
        float2 a = kRidgePts[i], b = kRidgePts[i + 1];
        if (x >= a.x && x <= b.x)
        {
            float t = (x - a.x) / max(b.x - a.x, 1e-4);
            y = lerp(a.y, b.y, t);
        }
    }
    if (x > kRidgePts[54].x) y = kRidgePts[54].y + (x - kRidgePts[54].x) * 0.04;
    return y;
}
// 崖壁右缘 x = cliffRef(y)：崖角 → 外凸 → 内收 → 崖脚左收
float cliffRef(float y)
{
    float x = kCliffPts[0].x;
    for (int i = 0; i < 16; i++)
    {
        float2 a = kCliffPts[i], b = kCliffPts[i + 1];
        if (y >= a.y && y <= b.y)
        {
            float t = (y - a.y) / max(b.y - a.y, 1e-4);
            x = lerp(a.x, b.x, t);
        }
    }
    if (y > kCliffPts[16].y) x = kCliffPts[16].x + (y - kCliffPts[16].y) * 0.10;
    return x;
}

// ============================================================ 狼剪影 SDF（奔跑骨骼）
float wolfSkelSDF(float2 p, float runAmt, float howl, float ph, float T)
{
    const float U = 0.00197;
    p /= U;

    float bob = runAmt * 2.4 * sin(ph * 2.0);
    p.y -= bob;

    float2 hip   = float2(-19.0, 33.0);
    float2 shldr = float2( 17.0, 37.0);
    float2 chest = float2( 18.0, 29.0);
    float2 neck0 = float2( 20.0, 40.0);

    // 躯干：厚实胸部 + 流畅背线 + 臀部
    float d = sdSeg(p, hip, shldr, 7.6, 8.2);
    d = smin(d, sdSeg(p, float2(-10.0, 39.0), float2(5.0, 41.0), 6.4, 6.8), 3.2);
    d = smin(d, length(p - hip) - 8.0, 3.0);
    d = smin(d, length(p - chest) - 8.2, 3.0);

    // 颈 / 头
    float a = lerp(0.55, 1.28, howl) - 0.16 * runAmt;
    float2 head = neck0 + 13.5 * float2(cos(a), sin(a));
    d = smin(d, sdSeg(p, neck0, head, 6.0, 4.6), 2.6);

    // 上颌与下颌（张开成 V 形）
    float aUp  = a + lerp(-0.10, -0.08, howl);
    float aLow = a - 0.68 * howl;
    float2 muzzle = head + 12.5 * float2(cos(aUp), sin(aUp));
    float2 jaw    = head + 11.0 * float2(cos(aLow), sin(aLow));
    float upper = smin(length(p - head) - 5.0, sdSeg(p, head, muzzle, 3.6, 1.2), 1.6);
    float lower = sdSeg(p, head - 1.0 * float2(cos(a), sin(a)), jaw, 2.4, 1.0) + (1.0 - howl) * 9.0;
    d = smin(d, min(upper, lower), 1.8);

    // 后掠尖耳
    float2 eBase = head + 2.5 * float2(cos(a + 1.35), sin(a + 1.35));
    float2 eTip1 = eBase + 8.5 * float2(cos(a + 0.62), sin(a + 0.62));
    float2 eTip2 = eBase + 6.8 * float2(cos(a + 1.25), sin(a + 1.25));
    d = smin(d, sdTri(p, eBase + float2(-2.0, -1.5), eTip1, eBase + float2(3.4, 1.0)), 0.8);
    d = smin(d, sdTri(p, eBase + float2(-4.2, -2.5), eTip2, eBase + float2(0.5, 0.0)), 0.8);

    // 四肢：站姿（后腿带弯折）<-> 奔跑步态
    float2 rf = float2(17.0, 35.0), rb = float2(-19.0, 33.0);
    for (int i = 0; i < 4; i++)
    {
        bool isFront = (i < 2);
        float2 root = isFront ? rf + float2(i == 0 ? 0.0 : -4.5, 0.0)
                              : rb + float2(i == 2 ? 0.0 : -4.0, 0.0);
        float phase = (i == 0 || i == 3) ? 0.0 : 3.14159;
        float sw = sin(ph + phase);
        float lift = max(0.0, cos(ph + phase));

        float2 stK, stH, stF;
        if (isFront) {
            stK = root + float2(1.0, -16.0);
            stH = root + float2(2.0, -26.0);
            stF = root + float2(2.5, -35.0);
        } else {
            stK = root + float2(3.0, -14.0);
            stH = root + float2(-2.0, -24.0);
            stF = root + float2(1.0, -33.0);
        }
        float2 rnK = root + float2(10.0 * sw, -15.0);
        float2 rnH = root + float2(14.0 * sw, -25.0);
        float2 rnF = root + float2(19.0 * sw, -33.0 + 9.0 * lift);
        float2 K = lerp(stK, rnK, runAmt);
        float2 H2 = lerp(stH, rnH, runAmt);
        float2 F = lerp(stF, rnF, runAmt);
        float dl = sdSeg(p, root, K, 4.5, 3.4);
        dl = smin(dl, sdSeg(p, K, H2, 3.3, 2.4), 1.8);
        dl = smin(dl, sdSeg(p, H2, F, 2.4, 1.8), 1.6);
        dl = smin(dl, sdSeg(p, F, F + float2(3.5, 0.0), 1.8, 1.2), 1.2);
        d = smin(d, dl, 2.2);
    }

    // 蓬松大尾巴
    float wag = 4.0 * sin(ph) * runAmt + 0.7 * sin(T * 1.7) * howl;
    float2 t0 = hip + float2(-6.0, 2.0);
    float2 t1 = lerp(t0 + float2(-12.0, -5.0), t0 + float2(-15.0, 5.0 + wag), runAmt);
    float2 t2 = lerp(t1 + float2(-12.0, -10.0), t1 + float2(-12.0, 2.0 + wag), runAmt);
    float2 t3 = lerp(t2 + float2(-9.0, -5.0), t2 + float2(-7.0, 0.0 + wag), runAmt);
    d = smin(d, sdSeg(p, t0, t1, 4.5, 3.6), 2.2);
    d = smin(d, sdSeg(p, t1, t2, 3.6, 2.1), 1.8);
    d = smin(d, sdSeg(p, t2, t3, 2.1, 0.5), 1.2);

    return d * U;
}

// 参考图 1:1 逐点提取的狂啸姿态狼轮廓（118 点）：原点 = 参考图像素 (736, 901.94) 脚底基线，单位 U = 2.099 参考像素，高 60U
static const float2 kWolfPoly[118] = {
    float2(-35.25,   4.26), float2(-32.40,   6.64), float2(-29.06,   8.07), float2(-28.11,   9.50),
    float2(-26.20,   9.98), float2(-22.87,  13.31), float2(-22.87,  14.26), float2(-20.49,  16.17),
    float2(-20.01,  18.08), float2(-18.58,  19.03), float2(-17.63,  22.84), float2(-15.72,  25.22),
    float2(-14.77,  28.08), float2( -8.58,  33.80), float2( -6.67,  34.75), float2( -3.81,  34.75),
    float2( -3.33,  35.70), float2(  0.95,  37.13), float2( 11.91,  36.18), float2( 16.67,  38.56),
    float2( 19.53,  42.37), float2( 19.53,  43.33), float2( 17.63,  43.80), float2( 15.72,  47.14),
    float2( 18.10,  47.61), float2( 17.63,  49.52), float2( 20.96,  49.52), float2( 23.34,  53.33),
    float2( 25.73,  53.33), float2( 29.06,  56.67), float2( 29.06,  58.57), float2( 30.01,  60.00),
    float2( 31.92,  59.52), float2( 32.87,  57.62), float2( 32.87,  53.81), float2( 31.44,  51.90),
    float2( 30.97,  48.57), float2( 36.68,  51.42), float2( 36.68,  50.00), float2( 35.25,  49.04),
    float2( 32.87,  43.80), float2( 32.87,  40.94), float2( 31.44,  39.04), float2( 31.44,  36.18),
    float2( 29.54,  33.80), float2( 29.54,  26.65), float2( 28.59,  22.84), float2( 24.77,  18.55),
    float2( 22.39,  10.93), float2( 19.53,   8.55), float2( 18.58,   4.74), float2( 17.63,   3.78),
    float2( 17.15,  -0.03), float2( 14.77,   0.45), float2( 14.29,   2.83), float2( 16.20,   5.21),
    float2( 16.67,   8.55), float2( 18.10,   9.50), float2( 18.10,  12.36), float2( 14.77,   8.55),
    float2( 14.77,   6.64), float2( 12.86,   3.78), float2( 12.39,  -0.03), float2(  1.43,  -0.03),
    float2(  2.38,   0.92), float2(  9.53,   0.92), float2(  9.53,   2.35), float2( 11.43,   4.74),
    float2( 11.43,   7.59), float2( 13.82,  10.93), float2( 14.29,  16.17), float2( 15.25,  17.12),
    float2( 13.82,  17.60), float2( 12.39,  16.65), float2(  6.67,  17.12), float2(  4.29,  15.69),
    float2(  2.86,  15.69), float2(  1.43,  11.88), float2(  0.48,  11.88), float2(  0.00,  10.93),
    float2( -4.29,   8.55), float2( -4.29,   1.88), float2( -2.86,   0.45), float2( -0.95,   0.45),
    float2( -0.48,  -0.51), float2( -5.24,  -0.51), float2( -7.15,   1.40), float2( -7.62,   4.26),
    float2( -8.58,   4.74), float2( -7.62,   7.12), float2( -7.62,   9.98), float2( -8.58,  11.88),
    float2( -6.19,  14.26), float2( -5.24,  14.26), float2( -5.24,  15.22), float2( -6.19,  15.22),
    float2( -9.05,  14.26), float2(-14.29,   8.07), float2(-16.20,   2.83), float2(-16.20,   0.45),
    float2(-15.25,  -0.98), float2(-20.49,  -0.98), float2(-18.58,   1.40), float2(-18.58,   3.78),
    float2(-17.15,   6.64), float2(-17.63,   9.50), float2(-16.20,  11.41), float2(-15.72,  16.65),
    float2(-13.34,  20.46), float2(-14.29,  20.46), float2(-14.29,  19.50), float2(-15.25,  19.03),
    float2(-16.67,  16.17), float2(-17.15,  12.83), float2(-19.06,   9.98), float2(-19.06,   8.55),
    float2(-20.96,   6.64), float2(-28.11,   3.78),
};

float sdWolfPoly(float2 p)
{
    // 包围盒外快速返回，避免每像素遍历全部轮廓边
    if (p.x < -40.0 || p.x > 40.0 || p.y < -4.0 || p.y > 63.0)
    {
        float2 qq = max(max(float2(-40.0 - p.x, p.x - 40.0), float2(-4.0 - p.y, p.y - 63.0)), 0.0);
        return 50.0 + length(qq);
    }
    float d = 1e9;
    float s = 1.0;
    for (int i = 0; i < 118; i++)
    {
        float2 a = kWolfPoly[i];
        float2 b = kWolfPoly[(i + 1) % 118];
        float2 e = b - a, w = p - a;
        float2 bq = w - e * saturate(dot(w, e) / max(dot(e, e), 1e-6));
        d = min(d, dot(bq, bq));
        bool c1 = p.y >= a.y;
        bool c2 = p.y < b.y;
        bool c3 = e.x * w.y > e.y * w.x;
        if ((c1 && c2 && c3) || (!c1 && !c2 && !c3)) s = -s;
    }
    return s * sqrt(d);
}

// ============================================================ 主片元
float4 PSMain(FSOut i) : SV_Target
{
    float W = gP.x, H = gP.y, T = gP.z;
    float dens = gM.w;
    float2 frag = i.uv * float2(W, H);
    float2 q = (frag - 0.5 * float2(W, H)) / H;

    // 相机极缓慢呼吸漂移
    q += float2(0.003 * sin(T * 0.10), 0.002 * cos(T * 0.12));

    // 参考图坐标（1920×1080）：按屏宽 1:1 适配、底部对齐 → 狼/山比例与构图与参考图一致
    float asp = W / H;
    float2 rp = float2(1920.0 * (q.x / asp + 0.5), 1080.0 - 1920.0 * (q.y + 0.5) / asp);

    float2 Moon = float2(0.549, 0.348);
    float rM = length(q - Moon);

    // ---------- 夜空：浓郁深蓝（顶部不再是近黑），左侧略暗 ----------
    float3 skyLow  = float3(0.030, 0.190, 0.395);
    float3 skyMid  = float3(0.020, 0.152, 0.338);
    float3 skyTop  = float3(0.014, 0.120, 0.282);
    float3 col = lerp(skyLow, skyMid, smoothstep(-0.24, 0.06, q.y));
    col = lerp(col, skyTop, smoothstep(0.06, 0.46, q.y));
    col *= lerp(0.80, 1.0, smoothstep(-0.88, -0.18, q.x));
    // 夜空大尺度云雾状明暗（很轻）
    float skyMott = fbm4(float2(q.x * 1.5 + 2.0, q.y * 1.5) + 4.0) - 0.5;
    col += float3(0.004, 0.010, 0.016) * skyMott;
    // 银河薄带 + 高空月照薄云，让夜空更有层次
    float bandCoord = (q.y + 0.42 * q.x - 0.14) / 0.22;
    float band = exp(-bandCoord * bandCoord);
    float bandDust = fbm4(float2(q.x * 3.1 + q.y * 1.4, q.y * 4.2 - q.x * 1.2) + 9.0);
    col += float3(0.030, 0.055, 0.105) * band * smoothstep(0.34, 0.78, bandDust) * 0.30;
    float2 cp = float2(q.x * 1.35 + T * 0.003, q.y * 2.8 - T * 0.001);
    float cir = fbm4(cp + 5.0) * 0.68 + fbm3(cp * 2.3 + 2.0) * 0.32;
    float cirMask = smoothstep(0.50, 0.78, cir) * smoothstep(-0.18, 0.22, q.y);
    float moonSide = exp(-length((q - Moon) * float2(0.75, 1.25)) / 0.62);
    col += float3(0.050, 0.105, 0.165) * (cirMask * (0.22 + 0.55 * moonSide));
    // 月晕的大范围冷光散射
    col += float3(0.020, 0.032, 0.046) * exp(-rM / 0.55);

    // ---------- 星野：细密星点 + 少量亮星，微闪烁 ----------
    float starFade = smoothstep(-0.34, 0.04, q.y);
    float3 stars = 0.0;
    for (int L = 0; L < 3; L++)
    {
        float sc = (L == 0) ? 46.0 : (L == 1) ? 74.0 : 112.0;
        float2 g = q * sc + float2(L * 17.3 + 5.0, L * 9.1 + 3.0);
        float2 id = floor(g), f = frac(g) - 0.5;
        float rnd = hash21(id + L * 37.0);
        float thr = 0.930 - 0.011 * L - 0.040 * (dens - 1.0);
        if (rnd > thr)
        {
            float2 off = (float2(hash21(id + 5.1), hash21(id + 9.7)) - 0.5) * 0.62;
            float ddq = length(f - off) / sc;                 // 到星点的实际 q 距离
            float hb = pow(hash21(id + 21.3), 2.4);
            float radQ = (0.00052 + 0.00072 * hb) * ((L == 0) ? 1.0 : (L == 1) ? 0.92 : 0.82);
            float tw = 0.74 + 0.26 * sin(T * (0.45 + hash21(id + 31.0) * 2.2) + rnd * 61.0);
            float core = smoothstep(radQ, radQ * 0.30, ddq);
            float glow = exp(-ddq / max(radQ * 2.2, 1e-4)) * 0.20;
            float amp = (0.20 + 0.58 * hb) * ((L == 0) ? 1.0 : (L == 1) ? 0.72 : 0.48) * tw;
            float tint = hash21(id + 43.0);
            float3 starCol = lerp(float3(0.72, 0.84, 1.0), float3(1.0, 0.93, 0.82), smoothstep(0.55, 0.95, tint));
            stars += starCol * ((core + glow) * amp);
        }
    }
    col += stars * starFade;

    // ---------- 满月：白盘 + 月海纹理 + 冷色大光晕 ----------
    float moonR = 0.0445;
    float aaM = max(fwidth(rM), 1e-5);
    float moonDisk = smoothstep(moonR + aaM, moonR - aaM, rM);
    float dM = max(rM - moonR, 0.0);
    float halo = 0.34 * exp(-dM / 0.014) + 0.10 * exp(-dM / 0.052) + 0.020 * exp(-dM / 0.16);
    col += float3(0.78, 0.88, 1.0) * (halo * (1.0 - moonDisk));
    float2 mq = (q - Moon) / moonR;
    float mr = length(mq);
    float maria = fbm4(mq * 1.8 + float2(3.4, 1.7)) * 0.62 + fbm3(mq * 4.1 - float2(2.2, 4.6)) * 0.38;
    float mariaMask = smoothstep(0.46, 0.64, maria);
    float crater = smoothstep(0.62, 0.80, fbm3(mq * 7.5 + 9.0));
    float3 moonCol = lerp(float3(1.0, 0.985, 0.94), float3(0.80, 0.86, 0.92), mariaMask * 0.42);
    moonCol *= 1.0 - 0.10 * pow(saturate(mr), 3.0);
    moonCol += float3(0.10, 0.10, 0.08) * (crater * (1.0 - mariaMask) * 0.25);
    col = lerp(col, moonCol, moonDisk);

    // ---------- 中下部青蓝云雾：大团云絮 + 近底部亮青辉光 + 上冲光幕 ----------
    float mt = T * 0.022;
    float n1 = fbm4(float2(q.x * 2.3 + mt * 1.1, q.y * 1.9 - mt * 0.45));
    float n2 = fbm4(float2(q.x * 5.1 - mt * 1.4, q.y * 4.4 + mt * 0.70) + 5.3);
    float puff = smoothstep(0.33, 0.74, n1 * 0.64 + n2 * 0.36);
    float wisp = fbm4(float2(q.x * 8.0 + mt * 0.8, q.y * 1.15 - mt * 0.30) + 11.0);
    // 纵向包络：越往下越亮
    float vEnv = smoothstep(0.16, -0.40, q.y);
    // 横向包络：亮核在狼身右侧（q.x≈-0.04），左侧散得更宽、右侧收得更快
    float side = smoothstep(-0.02, 0.20, q.x);
    float sig = lerp(0.50, 0.62, side);              // 左右云幕都铺宽（参考图左下、右下都有亮云带）
    float floorH = lerp(0.42, 0.15, side);
    float hEnv = floorH + 0.76 * exp(-pow((q.x + 0.04) / sig, 2.0));
    // 主光幕：从底部亮核向上冲出的柔和竖幕（并入纹理调制，不额外抬高整体亮度）
    float beam = exp(-pow((q.x - 0.11 - 0.03 * sin(T * 0.055)) / 0.22, 2.0))
               * smoothstep(-0.34, -0.16, q.y) * (1.0 - smoothstep(-0.02, 0.16, q.y));
    float rayX = q.x + 0.045 * sin(q.y * 5.2 + 0.7) + 0.02 * sin(q.y * 11.0);
    float rayPat = fbm4(float2(rayX * 5.6 + mt * 0.4, q.y * 0.85 - mt * 0.25) + 21.0);
    float rays = smoothstep(0.34, 0.80, rayPat);
    float puffMod = lerp(0.46, 1.42, puff) * lerp(0.78, 1.22, wisp);
    float mistAmt = vEnv * hEnv * (puffMod * 0.88 + beam * 0.24 + rays * 0.15)
                  + smoothstep(-0.30, -0.48, q.y) * 0.16;
    // 极轻的弥漫光雾（让远处天空也有一点氤氲）
    float haze = smoothstep(0.10, -0.42, q.y) * (0.35 + 0.35 * fbm3(float2(q.x * 2.1, q.y * 1.6) + 8.0));

    col += float3(0.008, 0.455, 0.515) * (mistAmt * 0.95);
    col += float3(0.020, 0.190, 0.200) * (haze * 0.22);
    // 亮部青白高光（云团受月光最亮处）
    col += float3(0.035, 0.260, 0.260) * (pow(saturate(mistAmt * 0.80), 3.0) * 0.14);

    // ---------- 狼剪影：始终立于崖顶对月狂啸（已取消奔跑登顶动画，直接狂啸） ----------
    // 脚底基线：参考图 (736, 901.94)（崖顶平台），局部单位 U = 2.099 参考像素，高 60U
    float2 rp0 = float2(736.0, ridgeRef(736.0));
    float U = 2.099 * asp / 1920.0;                                   // 1U 对应的 q 长度（按屏宽缩放）
    float2 lp = float2(rp.x - rp0.x, rp0.y - rp.y) * (asp / 1920.0);  // q 单位，y 向上
    float2 pU = lp / U;

    // 呼吸起伏 + 啸叫时头颈微仰
    float breath = sin(T * 2.05);
    pU.y -= 0.42 * breath * smoothstep(1.0, 12.0, pU.y);
    pU.x -= 0.14 * sin(T * 2.05 + 0.6) * smoothstep(34.0, 50.0, pU.x) * smoothstep(40.0, 56.0, pU.y);
    float wdBase = sdWolfPoly(pU) * U;

    // 背部、颈胸与尾巴边缘加入细碎毛发起伏
    float tuftMask = smoothstep(10.0, 22.0, pU.y) * (1.0 - smoothstep(54.0, 59.0, pU.y));
    float tuft = (fbm3(pU * 0.62 + float2(4.1, 2.3)) - 0.5) * 1.15
               + (fbm3(pU * 1.55 + float2(1.7, 8.2)) - 0.5) * 0.55;
    float wd = wdBase + tuft * U * 0.20 * tuftMask;

    float wpx = max(1.0 / H, 1e-5);
    float wolfMask = smoothstep(wpx * 0.80, -wpx * 0.72, wd);

    // 轮廓法线：用冷色月光勾出背脊和上缘，内部保留深蓝层次
    float epsU = 1.15;
    float2 wg = float2(
        sdWolfPoly(pU + float2(epsU, 0.0)) - sdWolfPoly(pU - float2(epsU, 0.0)),
        sdWolfPoly(pU + float2(0.0, epsU)) - sdWolfPoly(pU - float2(0.0, epsU)));
    float2 wN = normalize(wg + float2(1e-5, 1e-5));
    float2 wolfCenter = rp0 + float2(4.0, -38.0) * 2.099;             // 参考图坐标
    float2 MoonRP = float2(1920.0 * (Moon.x / asp + 0.5), 1080.0 - 1920.0 * (Moon.y + 0.5) / asp);
    float2 toMoon = normalize(MoonRP - wolfCenter);
    float ndl = saturate(dot(wN, toMoon));
    float inDepth = max(-wd, 0.0);
    float edgeSoft = smoothstep(0.0, 0.010, inDepth);
    float rimLine = pow(1.0 - edgeSoft, 3.0);
    float rimCore = exp(-pow((inDepth - 0.0022) / 0.0022, 2.0)) * (0.20 + 0.80 * ndl);
    // 参考图狼身是均匀的深藏青剪影（实测 ≈ rgb(1,6,36)），只保留很轻的边缘月光
    float3 wolfBody = lerp(float3(0.003, 0.020, 0.125), float3(0.006, 0.030, 0.152),
                           smoothstep(6.0, 46.0, pU.y) * 0.52 + smoothstep(-12.0, 28.0, pU.x) * 0.28);
    wolfBody += float3(0.020, 0.060, 0.105) * (rimLine * (0.15 + 0.85 * ndl) * 0.16 + rimCore * 0.10);
    col = lerp(col, wolfBody, wolfMask);
    col += float3(0.24, 0.46, 0.76) * ((rimLine * pow(ndl, 1.7) * 0.05 + rimCore * ndl * 0.03) * wolfMask);
    // 轮廓外极轻的背光，让狼融入夜空
    float haloW = smoothstep(0.006, 0.0, abs(wd)) * (1.0 - wolfMask) * (0.28 + 0.72 * ndl);
    col += float3(0.045, 0.11, 0.19) * haloW * 0.10;

    // 狂啸嘴边多层哈气，随夜风向右上飘散
    {
        float2 m0rp = rp0 + float2(34.5, -50.5) * 2.099;              // 嘴尖（参考图坐标）
        float2 m0 = float2((m0rp.x / 1920.0 - 0.5) * asp, (1080.0 - m0rp.y) * asp / 1920.0 - 0.5);
        float2 wind = float2(0.060, 0.042);
        float puffSum = 0.0;
        for (int k = 0; k < 3; k++)
        {
            float ph2 = frac(T * 0.18 + k * 0.3333);
            float spread = 0.55 + 0.45 * k;
            float2 bp = q - m0 - wind * ph2 * spread - float2(0.006, 0.004) * k;
            float2 bpS = bp * float2(1.0, 0.62);
            float n = fbm3(bp * 44.0 + float2(k * 7.3, ph2 * 3.0));
            float rad = 0.008 + 0.032 * ph2 * (0.85 + 0.18 * k);
            float env = exp(-pow(length(bpS + float2(n - 0.5, n - 0.5) * 0.010) / rad, 2.0));
            float fade = sin(clamp(ph2 * 1.08, 0.0, 1.0) * 3.14159);
            puffSum += env * fade * (1.0 - k * 0.22);
        }
        col += float3(0.36, 0.56, 0.70) * (puffSum * 0.10);
    }

    // ---------- 山崖剪影（压在狼脚之下绘制，暗蓝岩体 + 岩面层次 + 顶部月光） ----------
    float ryRef = ridgeRef(rp.x);                                    // 山脊线（参考图 y）
    float cxRef = cliffRef(rp.y);                                    // 崖壁右缘（参考图 x）
    float ry = (1080.0 - ryRef) * asp / 1920.0 - 0.5;                // 同一轮廓换算到 q 坐标（y 向上）
    float cx = (cxRef / 1920.0 - 0.5) * asp;
    float aaR = max(fwidth(ry) * 0.85, 1e-4);
    float aaC = max(fwidth(cx) * 0.85, 1e-4);
    float rock = smoothstep(ry + aaR, ry - aaR, q.y) * smoothstep(cx + aaC, cx - aaC, q.x);
    float slope = (ridgeRef(rp.x - 2.0) - ridgeRef(rp.x + 2.0)) / 4.0;   // 沿 +x 上坡为正
    float litFace = saturate(0.46 + 0.20 * slope);
    float strata = fbm4(float2(q.x * 7.0, q.y * 22.0));
    float ridgeTex = 1.0 - abs(fbm4(float2(q.x * 5.5 + 2.0, q.y * 15.0)) - 0.5) * 2.0;
    float facets = fbm4(float2(q.x * 15.0 + q.y * 8.0, q.y * 17.0 - q.x * 5.0));
    float cracks = smoothstep(0.46, 0.52, abs(fbm4(float2(q.x * 21.0, q.y * 9.0)) - 0.5));
    float grain  = fbm4(float2(q.x * 40.0, q.y * 40.0));
    float3 rockCol = float3(0.002, 0.016, 0.058)
                   + float3(0.004, 0.020, 0.046) * strata
                   + float3(0.006, 0.028, 0.052) * facets * (0.35 + 0.65 * litFace)
                   + float3(0.005, 0.026, 0.048) * (ridgeTex * ridgeTex) * 0.50
                   - float3(0.001, 0.008, 0.014) * (cracks * 0.45)
                   + float3(0.002, 0.006, 0.012) * grain;
    float topEdge  = exp(-max(ry - q.y, 0.0) / 0.011) * (1.0 - smoothstep(cx - 0.03, cx, q.x));
    float wallEdge = exp(-max(q.x - cx, 0.0) / 0.009) * smoothstep(ry + 0.02, ry - 0.01, q.y);
    rockCol += float3(0.026, 0.105, 0.185) * (topEdge * (0.14 + 0.20 * litFace) + wallEdge * 0.18);
    float glowX = (776.0 / 1920.0 - 0.5) * asp;                      // 崖壁中轴（随屏宽）
    float glow = exp(-pow((q.x - glowX) / 0.30, 2.0)) * smoothstep(ry - 0.02, ry - 0.22, q.y);
    rockCol += float3(0.003, 0.022, 0.038) * glow;
    col = lerp(col, rockCol, rock);
    // 崖底前景流雾，拉开远近层次
    float frontFog = smoothstep(-0.27, -0.47, q.y) * smoothstep(0.34, 0.80, fbm4(float2(q.x * 2.6 + T * 0.025, q.y * 3.2 - T * 0.012) + 4.0));
    col += float3(0.018, 0.180, 0.215) * (frontFog * 0.24);
    // 四周暗角：参考图四角比中心更暗，聚焦中部云光
    float2 vq = q / float2(0.5 * asp, 0.5);
    float vig = smoothstep(0.72, 1.38, length(vq * float2(0.94, 1.0)));
    col *= 1.0 - 0.32 * vig;

    // 轻微颗粒，抑制色带
    col += (hash21(frag + T * 7.0) - 0.5) * 0.0030;
    return float4(saturate(col), 1.0);
}
)";

// ---------------------------------------------------------------- 背景模糊（毛玻璃卡片用）
// 两遍可分离高斯：全分辨率画面拷贝 → 半分辨率 A（水平 + 缩小）→ 半分辨率 B（垂直）
static const char* kBlurPS = R"(
cbuffer Blur : register(b0)
{
    float4 gDir;    // xy = 方向（1,0 水平 / 0,1 垂直），z = 扩散倍数
    float4 gTexel;  // xy = 源图 1/宽, 1/高
};
Texture2D src : register(t0);
SamplerState smp : register(s0);
struct PSIn { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
float4 PSMain(PSIn i) : SV_Target
{
    float2 step = gDir.xy * gTexel.xy * gDir.z;
    float3 c = src.Sample(smp, i.uv).rgb * 0.2270270;
    c += (src.Sample(smp, i.uv + step * 1.0).rgb + src.Sample(smp, i.uv - step * 1.0).rgb) * 0.1945946;
    c += (src.Sample(smp, i.uv + step * 2.0).rgb + src.Sample(smp, i.uv - step * 2.0).rgb) * 0.1216216;
    c += (src.Sample(smp, i.uv + step * 3.0).rgb + src.Sample(smp, i.uv - step * 3.0).rgb) * 0.0540540;
    c += (src.Sample(smp, i.uv + step * 4.0).rgb + src.Sample(smp, i.uv - step * 4.0).rgb) * 0.0162160;
    return float4(c, 1.0);
}
)";
