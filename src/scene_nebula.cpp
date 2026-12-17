#include "scene_nebula.h"
#include "renderer.h"

void NebulaScene::Render(Renderer& r, const SceneInput& in)
{
    float mx = in.width  > 0 ? in.mx / (float)in.width  : 0.5f;
    float my = in.height > 0 ? in.my / (float)in.height : 0.5f;
    r.BeginProceduralBg(1, in.time, mx, my, in.inside ? 1.0f : 0.0f, m_density);
}
