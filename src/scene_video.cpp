#include "scene_video.h"
#include "renderer.h"

void VideoScene::Update(const SceneInput& in)
{
    if (!m_player.IsOpen()) return;
    m_player.Advance((double)in.dt);        // 暂停时 in.dt = 0 → 画面定格
}

void VideoScene::Render(Renderer& r, const SceneInput& in)
{
    (void)in;
    if (!m_player.HasFrame()) {
        r.ClearBack();
        return;
    }
    const int w = m_player.FrameWidth(), h = m_player.FrameHeight();
    if (m_player.Serial() != m_lastSerial) {
        if (r.UploadVideoFrame(m_player.FrameData(), w, h)) m_lastSerial = m_player.Serial();
    }
    r.DrawVideoCover(w, h);
}
