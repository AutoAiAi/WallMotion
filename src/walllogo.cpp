// walllogo.cpp —— 壁纸 Logo 渲染：文字（GDI 贴图 + 黑色投影）与图片（WIC 解码，保留透明通道）
// 布局：以屏幕高度为基准的 Logo 单元（默认 6.5% 屏高，随「大小」百分比缩放）
//       图片与文字水平并排、垂直居中；只设其中一项就只画那一项；过长时整体等比缩小避免出屏
//       九宫格位置：按屏幕边缘留 4% 屏高边距
#include "walllogo.h"
#include "renderer.h"
#include <windows.h>
#include <d3d11.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace walllogo {
namespace {

struct Cache {
    ID3D11Device* dev = nullptr;

    std::wstring textKey;
    TextLayer    txt;        // 白色文字
    TextLayer    shadow;     // 同尺寸黑色文字（做投影）
    bool         textBuilt = false;

    std::wstring imgPath;
    ID3D11ShaderResourceView* imgSrv = nullptr;
    int  imgW = 0, imgH = 0;
    bool imgTried = false;
};
Cache s_c;

void ReleaseText()
{
    s_c.txt.Release();
    s_c.shadow.Release();
    s_c.textBuilt = false;
    s_c.textKey.clear();
}

void ReleaseImage()
{
    if (s_c.imgSrv) { s_c.imgSrv->Release(); s_c.imgSrv = nullptr; }
    s_c.imgPath.clear();
    s_c.imgW = s_c.imgH = 0;
    s_c.imgTried = false;
}

void CheckDevice(Renderer& r)
{
    ID3D11Device* d = r.Device();
    if (s_c.dev != d) {
        ReleaseText();
        ReleaseImage();
        s_c.dev = d;
    }
}

std::wstring TrimText(const std::wstring& in)
{
    std::wstring s;
    s.reserve(in.size());
    for (wchar_t c : in) s.push_back((c == L'\r' || c == L'\n' || c == L'\t') ? L' ' : c);
    size_t a = 0, b = s.size();
    while (a < b && s[a] == L' ') ++a;
    while (b > a && s[b - 1] == L' ') --b;
    return s.substr(a, b - a);
}

bool EnsureImage(Renderer& r, const std::wstring& path)
{
    if (path.empty()) return false;
    if (s_c.imgPath == path && s_c.imgTried) return s_c.imgSrv != nullptr;
    ReleaseImage();
    s_c.imgPath = path;
    s_c.imgTried = true;
    int w = 0, h = 0;
    // Logo 显示高度一般不超过 300px（4K 屏大号），解码上限给到 1024 保留细节
    s_c.imgSrv = r.LoadFileTextureLimited(path.c_str(), 1024, 1024, &w, &h);
    if (!s_c.imgSrv || w <= 0 || h <= 0) {
        if (s_c.imgSrv) { s_c.imgSrv->Release(); s_c.imgSrv = nullptr; }
        s_c.imgW = s_c.imgH = 0;
        return false;
    }
    s_c.imgW = w;
    s_c.imgH = h;
    return true;
}

void EnsureText(Renderer& r, const std::wstring& text, int fontPx)
{
    wchar_t suffix[32] = {};
    swprintf_s(suffix, L"|%d", fontPx);
    const std::wstring key = text + suffix;
    if (s_c.textBuilt && s_c.textKey == key) return;

    ReleaseText();
    s_c.textKey = key;
    s_c.textBuilt = true;
    if (!r.Device()) return;
    // 主文字：白色 + 粗体，宽度上限给足（单行不换行）
    s_c.txt.Build(r.Device(), text.c_str(), fontPx, 8192, 0, 1.0f, 1.0f, 1.0f, true, false);
    // 投影：同字号黑色，绘制时垫在文字左上方
    s_c.shadow.Build(r.Device(), text.c_str(), fontPx, 8192, 0, 0.0f, 0.0f, 0.0f, true, false);
}

struct Layout {
    bool  hasImg = false, hasText = false;
    float imgX = 0, imgY = 0, imgW = 0, imgH = 0;
    float txtX = 0, txtY = 0, txtW = 0, txtH = 0;
    float shDx = 0, shDy = 0;
};

Layout ComputeLayout(Renderer& r, int W, int H, const Config& cfg)
{
    Layout L;
    CheckDevice(r);
    if (W <= 0 || H <= 0 || !r.Ready()) return L;

    int sizePct = cfg.logoSize;
    if (sizePct < 50) sizePct = 50;
    if (sizePct > 200) sizePct = 200;
    const float unit   = std::max(14.0f, (float)H * 0.065f * ((float)sizePct / 100.0f));
    const float margin = std::max(8.0f,  (float)H * 0.040f);

    // ---- 图片
    float iw = 0, ih = 0;
    const std::wstring imgPath = Utf8ToWide(cfg.logoImage);
    if (!imgPath.empty() && EnsureImage(r, imgPath)) {
        const float maxIW = unit * 3.0f;
        const float sc = std::min(unit / (float)s_c.imgH, maxIW / (float)s_c.imgW);
        iw = (float)s_c.imgW * sc;
        ih = (float)s_c.imgH * sc;
        L.hasImg = true;
    }

    // ---- 文字
    float tw = 0, th = 0;
    const std::wstring text = TrimText(Utf8ToWide(cfg.logoText));
    if (!text.empty()) {
        int fontPx = (int)lroundf(unit * 0.78f);
        if (fontPx < 10) fontPx = 10;
        EnsureText(r, text, fontPx);
        if (s_c.txt.srv && s_c.txt.w > 0 && s_c.txt.h > 0) {
            tw = (float)s_c.txt.w;
            th = (float)s_c.txt.h;
            L.hasText = true;
        }
    }
    if (!L.hasImg && !L.hasText) return L;

    // ---- 拼接（图片在左、文字在右，垂直居中）
    float gap = (L.hasImg && L.hasText) ? unit * 0.30f : 0.0f;
    float totalW = iw + gap + tw;
    float totalH = std::max(ih, th);
    const float availW = std::max(1.0f, (float)W - 2.0f * margin);
    const float availH = std::max(1.0f, (float)H - 2.0f * margin);
    float k = 1.0f;
    if (totalW > availW) k = std::min(k, availW / totalW);
    if (totalH > availH) k = std::min(k, availH / totalH);
    iw *= k; ih *= k; tw *= k; th *= k; gap *= k;
    totalW = iw + gap + tw;
    totalH = std::max(ih, th);

    // 手动摆放（设置页预览区拖动）：logoX/logoY 是 Logo 整体中心的归一化屏幕坐标
    float bx = 0, by = 0;
    if (cfg.logoX >= 0.0f && cfg.logoY >= 0.0f) {
        bx = cfg.logoX * (float)W - totalW * 0.5f;
        by = cfg.logoY * (float)H - totalH * 0.5f;
        const float maxX = std::max(0.0f, (float)W - totalW);
        const float maxY = std::max(0.0f, (float)H - totalH);
        bx = std::max(0.0f, std::min(bx, maxX));
        by = std::max(0.0f, std::min(by, maxY));
    } else {
        int pos = cfg.logoPos;
        if (pos < 0) pos = 0;
        if (pos > 8) pos = 8;
        const int col = pos % 3, row = pos / 3;
        bx = (col == 0) ? margin : (col == 1 ? ((float)W - totalW) * 0.5f : (float)W - margin - totalW);
        by = (row == 0) ? margin : (row == 1 ? ((float)H - totalH) * 0.5f : (float)H - margin - totalH);
    }

    if (L.hasImg) {
        L.imgX = bx;
        L.imgY = by + (totalH - ih) * 0.5f;
        L.imgW = iw;
        L.imgH = ih;
    }
    if (L.hasText) {
        L.txtX = bx + (L.hasImg ? iw + gap : 0.0f);
        L.txtY = by + (totalH - th) * 0.5f;
        L.txtW = tw;
        L.txtH = th;
    }
    L.shDx = std::max(1.0f, unit * 0.030f);
    L.shDy = std::max(1.0f, unit * 0.042f);
    return L;
}

void DrawLayout(Renderer& r, const Layout& L, float ox, float oy, float k)
{
    if (L.hasImg && s_c.imgSrv)
        r.DrawTexture(s_c.imgSrv, ox + L.imgX * k, oy + L.imgY * k, L.imgW * k, L.imgH * k, 0.96f);
    if (L.hasText && s_c.txt.srv) {
        if (s_c.shadow.srv) {
            // 两层错开的黑色投影：小字在亮色壁纸上也能看清
            r.DrawTexture(s_c.shadow.srv, ox + (L.txtX + L.shDx * 0.7f) * k, oy + (L.txtY + L.shDy * 0.7f) * k,
                          L.txtW * k, L.txtH * k, 0.32f);
            r.DrawTexture(s_c.shadow.srv, ox + (L.txtX + L.shDx * 1.6f) * k, oy + (L.txtY + L.shDy * 1.6f) * k,
                          L.txtW * k, L.txtH * k, 0.20f);
        }
        r.DrawTexture(s_c.txt.srv, ox + L.txtX * k, oy + L.txtY * k, L.txtW * k, L.txtH * k, 0.95f);
    }
}

} // namespace

bool HasLogo(const Config& cfg)
{
    if (!cfg.logoImage.empty()) return true;
    return !TrimText(Utf8ToWide(cfg.logoText)).empty();
}

void Draw(Renderer& r, int W, int H, const Config& cfg)
{
    if (!r.Ready() || !HasLogo(cfg)) return;
    const Layout L = ComputeLayout(r, W, H, cfg);
    DrawLayout(r, L, 0.0f, 0.0f, 1.0f);
}

void DrawPreview(Renderer& r, float x, float y, float w, float h, int W, int H, const Config& cfg)
{
    if (!r.Ready() || !HasLogo(cfg) || W <= 0 || H <= 0 || w <= 0 || h <= 0) return;
    const Layout L = ComputeLayout(r, W, H, cfg);
    const float k = std::min(w / (float)W, h / (float)H);
    const float ox = x + (w - (float)W * k) * 0.5f;
    const float oy = y + (h - (float)H * k) * 0.5f;
    r.SetClip(x, y, w, h);
    DrawLayout(r, L, ox, oy, k);
    r.ClearClip();
}

bool Bounds(Renderer& r, int W, int H, const Config& cfg, float& x, float& y, float& w, float& h)
{
    if (!r.Ready() || !HasLogo(cfg)) return false;
    const Layout L = ComputeLayout(r, W, H, cfg);
    if (!L.hasImg && !L.hasText) return false;
    float l = 1e9f, t = 1e9f, rr = -1e9f, bb = -1e9f;
    if (L.hasImg) {
        l = std::min(l, L.imgX); t = std::min(t, L.imgY);
        rr = std::max(rr, L.imgX + L.imgW); bb = std::max(bb, L.imgY + L.imgH);
    }
    if (L.hasText) {
        l = std::min(l, L.txtX); t = std::min(t, L.txtY);
        rr = std::max(rr, L.txtX + L.txtW); bb = std::max(bb, L.txtY + L.txtH);
    }
    x = l; y = t; w = rr - l; h = bb - t;
    return true;
}

bool LoadImage(Renderer& r, const std::wstring& path, int* outW, int* outH)
{
    CheckDevice(r);
    if (!EnsureImage(r, path)) return false;
    if (outW) *outW = s_c.imgW;
    if (outH) *outH = s_c.imgH;
    return true;
}

ID3D11ShaderResourceView* CachedImage(Renderer& r, const std::wstring& path, int* outW, int* outH)
{
    CheckDevice(r);
    if (!EnsureImage(r, path)) return nullptr;
    if (outW) *outW = s_c.imgW;
    if (outH) *outH = s_c.imgH;
    return s_c.imgSrv;
}

void Clear()
{
    ReleaseText();
    ReleaseImage();
}

} // namespace walllogo