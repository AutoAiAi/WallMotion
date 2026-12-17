#include "textlayer.h"

#include <windows.h>
#include <vector>

void TextLayer::Release()
{
    if (srv) { srv->Release(); srv = nullptr; }
    if (tex) { tex->Release(); tex = nullptr; }
    w = h = 0;
}

bool TextLayer::Build(ID3D11Device* dev, const wchar_t* text, int fontPx, int maxWidth,
                      int charSpacing, float tr, float tg, float tb,
                      bool bold, bool center)
{
    Release();
    if (!dev || !text || !*text) return false;

    HDC screen = GetDC(nullptr);
    HDC dc     = CreateCompatibleDC(screen);

    LOGFONTW lf = {};
    lf.lfHeight  = -fontPx;
    lf.lfWeight  = bold ? FW_SEMIBOLD : FW_NORMAL;
    lf.lfCharSet = DEFAULT_CHARSET;
    lf.lfQuality = ANTIALIASED_QUALITY;
    lstrcpynW(lf.lfFaceName, L"Microsoft YaHei UI", LF_FACESIZE);
    HFONT font = CreateFontIndirectW(&lf);
    HGDIOBJ oldFont = SelectObject(dc, font);

    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(255, 255, 255));
    SetTextCharacterExtra(dc, charSpacing);

    UINT fmt = DT_NOPREFIX | DT_WORDBREAK | (center ? DT_CENTER : DT_LEFT);

    // 先量一次高度
    RECT rc = { 0, 0, maxWidth, 0 };
    DrawTextW(dc, text, -1, &rc, fmt | DT_CALCRECT);
    int width  = rc.right - rc.left;
    int height = rc.bottom - rc.top;
    if (width <= 0 || height <= 0) {
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return false;
    }
    width  += 4;
    height += 4;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth       = width;
    bmi.bmiHeader.biHeight      = -height;      // top-down
    bmi.bmiHeader.biPlanes      = 1;
    bmi.bmiHeader.biBitCount    = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(dc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        SelectObject(dc, oldFont);
        DeleteObject(font);
        DeleteDC(dc);
        ReleaseDC(nullptr, screen);
        return false;
    }
    HGDIOBJ oldBmp = SelectObject(dc, bmp);

    memset(bits, 0, (size_t)width * height * 4);
    RECT draw = { 2, 2, width - 2, height - 2 };
    DrawTextW(dc, text, -1, &draw, fmt);

    // GDI 不写 alpha：用亮度当覆盖率，RGB 统一替换成指定颜色
    const BYTE cr = (BYTE)(tr * 255.0f + 0.5f);
    const BYTE cg = (BYTE)(tg * 255.0f + 0.5f);
    const BYTE cb = (BYTE)(tb * 255.0f + 0.5f);
    BYTE* p = (BYTE*)bits;
    const size_t n = (size_t)width * height;
    for (size_t i = 0; i < n; ++i, p += 4) {
        BYTE a = p[0] > p[1] ? p[0] : p[1];
        if (p[2] > a) a = p[2];
        p[0] = cb;
        p[1] = cg;
        p[2] = cr;
        p[3] = a;
    }

    SelectObject(dc, oldBmp);

    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)width;
    td.Height           = (UINT)height;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;

    D3D11_SUBRESOURCE_DATA init = {};
    init.pSysMem     = bits;
    init.SysMemPitch = (UINT)width * 4;

    HRESULT hrTex = dev->CreateTexture2D(&td, &init, &tex);

    // DIB 用完再释放
    DeleteObject(bmp);
    SelectObject(dc, oldFont);
    DeleteObject(font);
    DeleteDC(dc);
    ReleaseDC(nullptr, screen);

    if (FAILED(hrTex)) {
        tex = nullptr;
        w = h = 0;
        return false;
    }
    D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
    sd.Format              = td.Format;
    sd.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MipLevels = 1;
    if (FAILED(dev->CreateShaderResourceView(tex, &sd, &srv))) {
        tex->Release(); tex = nullptr;
        w = h = 0;
        return false;
    }
    w = width;
    h = height;
    return true;
}