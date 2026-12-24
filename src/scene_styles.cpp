// scene_styles.cpp —— 四款风格壁纸的场景实现（背景全部在着色器里程序化绘制）
#include "scene_styles.h"
#include "renderer.h"

namespace {

inline void MouseUV(const SceneInput& in, float& mx, float& my)
{
    mx = in.width  > 0 ? in.mx / (float)in.width  : 0.5f;
    my = in.height > 0 ? in.my / (float)in.height : 0.5f;
}

} // namespace

void AuroraScene::Render(Renderer& r, const SceneInput& in)
{
    float mx, my;
    MouseUV(in, mx, my);
    r.BeginProceduralBg(2, in.time, mx, my, in.inside ? 1.0f : 0.0f, m_density);
}

void SakuraScene::Render(Renderer& r, const SceneInput& in)
{
    float mx, my;
    MouseUV(in, mx, my);
    r.BeginProceduralBg(3, in.time, mx, my, in.inside ? 1.0f : 0.0f, m_density);
}

void CyberScene::Render(Renderer& r, const SceneInput& in)
{
    float mx, my;
    MouseUV(in, mx, my);
    r.BeginProceduralBg(4, in.time, mx, my, in.inside ? 1.0f : 0.0f, m_density);
}

void ForestScene::Render(Renderer& r, const SceneInput& in)
{
    float mx, my;
    MouseUV(in, mx, my);
    r.BeginProceduralBg(5, in.time, mx, my, in.inside ? 1.0f : 0.0f, m_density);
}

void SpaceSunriseScene::Render(Renderer& r, const SceneInput& in)
{
    // 星球日出不跟鼠标：固定传屏幕中心、非激活态，画面纯自动播放
    r.BeginProceduralBg(6, in.time, 0.5f, 0.5f, 0.0f, m_density);
}

void WolfHowlScene::Render(Renderer& r, const SceneInput& in)
{
    // 狼啸月纯自动播放，不随鼠标偏移
    r.BeginProceduralBg(7, in.time, 0.5f, 0.5f, 0.0f, m_density);
}
