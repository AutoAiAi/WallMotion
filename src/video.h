// video.h —— 本地视频解码（Media Foundation Source Reader → BGRA 帧）
#pragma once
#include <windows.h>
#include <string>
#include <vector>

class VideoPlayer {
public:
    VideoPlayer() {}
    ~VideoPlayer() { Close(); }
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    bool Open(const std::wstring& path);   // 打开并解出首帧
    void Close();
    bool IsOpen() const { return m_reader != nullptr; }

    // 推进播放时钟并解码应显示的帧；暂停时 dt 传 0
    void Advance(double dtSec);

    bool HasFrame() const { return m_hasFrame && !m_frame.empty(); }
    const BYTE* FrameData() const { return m_frame.empty() ? nullptr : m_frame.data(); }
    int  FrameWidth()  const { return m_w; }
    int  FrameHeight() const { return m_h; }
    unsigned Serial() const { return m_serial; }

    double Duration() const { return m_duration; }      // 秒，0 = 未知
    double Position() const { return m_clock; }
    const std::wstring& File()  const { return m_path; }
    const std::wstring& Error() const { return m_error; }

private:
    void Pump(double clock, int maxDecodes);
    bool ConvertSample(struct IMFSample* sample);
    void SeekToStart();
    void Fail(const wchar_t* what, long hr);

    struct IMFSample*     m_pending = nullptr;
    struct IMFSourceReader* m_reader = nullptr;
    std::wstring m_path;
    std::wstring m_error;

    int   m_w = 0, m_h = 0;
    LONG  m_stride = 0;
    std::vector<BYTE> m_frame;
    bool  m_hasFrame = false;
    unsigned m_serial = 0;

    bool  m_baseSet = false;
    long long m_baseTs = 0;
    double m_pendingTs = 0.0;
    double m_clock = 0.0;
    double m_duration = 0.0;
};
