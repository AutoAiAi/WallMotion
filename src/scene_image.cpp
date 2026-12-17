#include "scene_image.h"
#include "renderer.h"

bool PictureScene::Open(Renderer& r, const std::wstring& path)
{
    if (path.empty()) return false;
    if (!r.LoadBackdrop(path.c_str())) return false;
    m_open = true;
    m_path = path;
    return true;
}

void PictureScene::Render(Renderer& r, const SceneInput& in)
{
    (void)in;
    if (!m_open) {
        r.ClearBack();
        return;
    }
    r.DrawBackdrop();        // Renderer 内部按 cover 方式裁切铺满
}
