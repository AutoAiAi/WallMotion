// textlayer.h —— 用 GDI 把文字画进 DIB，再上传成 D3D 贴图（避免额外依赖 D2D/DWrite）
#pragma once
#include <d3d11.h>
#include <string>

struct TextLayer {
    ID3D11Texture2D*          tex = nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    int w = 0, h = 0;

    void Release();
    // maxWidth: 自动换行的最大宽度（像素）；charSpacing: 字距；tint: 文字颜色
    bool Build(ID3D11Device* dev, const wchar_t* text, int fontPx, int maxWidth,
               int charSpacing, float tr, float tg, float tb,
               bool bold, bool center);
};