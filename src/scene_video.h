// scene_video.h —— 视频壁纸（需要「视频动态壁纸」插件已安装）
#pragma once
#include "scene.h"
#include "video.h"

class VideoScene : public Scene {
public:
    const wchar_t* Name() const override { return L"视频壁纸"; }
    const wchar_t* Hint() const override { return L"本地视频循环播放 · 等比铺满屏幕"; }

    void Resize(Renderer& r, int w, int h) override { (void)r; (void)w; (void)h; }
    void Update(const SceneInput& in) override;
    void Render(Renderer& r, const SceneInput& in) override;

    bool Open(const std::wstring& path) { return m_player.Open(path); }
    void Close() { m_player.Close(); }
    bool IsOpen() const { return m_player.IsOpen(); }
    const std::wstring& File()  const { return m_player.File(); }
    const std::wstring& Error() const { return m_player.Error(); }
    int  VideoWidth()  const { return m_player.FrameWidth(); }
    int  VideoHeight() const { return m_player.FrameHeight(); }
    double SourceFps() const { return m_player.SourceFps(); }

private:
    VideoPlayer m_player;
    unsigned m_lastSerial = 0;   // 上次上传到显卡的帧序号：没新帧就不重复上传
};
