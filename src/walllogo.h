// walllogo.h —— 壁纸 Logo（文字 / 图片）：设置后直接画在壁纸上（图标与界面之下）
#pragma once
#include <string>
#include <d3d11.h>
#include "config.h"

class Renderer;

namespace walllogo {

// 当前配置是否设置了 Logo（文字或图片任一非空）
bool HasLogo(const Config& cfg);

// 画到当前后缓冲：壁纸之上、桌面图标之下（W/H 为屏幕像素）
void Draw(Renderer& r, int W, int H, const Config& cfg);

// 效果预览：把整屏壁纸按比例缩进 (x,y,w,h) 的矩形里，用同一套布局画 Logo（所见即所得）
void DrawPreview(Renderer& r, float x, float y, float w, float h, int W, int H, const Config& cfg);

// 当前 Logo（图片 + 文字整体）在屏幕坐标系里的包围盒：设置页预览区据此做拖动命中与高亮
bool Bounds(Renderer& r, int W, int H, const Config& cfg, float& x, float& y, float& w, float& h);

// 读取并缓存图片（壁纸本体与选择器缩略图共用）；成功返回 true 并给出解码后的像素尺寸
bool LoadImage(Renderer& r, const std::wstring& path, int* outW = nullptr, int* outH = nullptr);
// 取已缓存的图片纹理（内部按需加载；失败返回 nullptr），供设置页缩略图直接绘制
ID3D11ShaderResourceView* CachedImage(Renderer& r, const std::wstring& path,
                                      int* outW = nullptr, int* outH = nullptr);

// 释放全部缓存
void Clear();

} // namespace walllogo