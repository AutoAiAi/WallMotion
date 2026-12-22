// video.h —— 本地视频解码（Media Foundation Source Reader → BGRA 帧）
// 解码在后台线程进行并预读到小队列，主线程每帧只做 O(1) 的缓冲交换（零拷贝），
// 避免解码/颜色转换/整帧拷贝阻塞渲染与桌面输入。
#pragma once
#include <windows.h>
#include <string>
#include <vector>

struct IMFSample;
struct IMFSourceReader;

class VideoPlayer {
public:
    VideoPlayer();
    ~VideoPlayer();
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    bool Open(const std::wstring& path);   // 打开并解出首帧
    void Close();
    bool IsOpen() const { return m_openFlag != 0; }

    // 推进播放时钟并取出应显示的帧；暂停时 dt 传 0（仍会取出已到期的新帧）
    void Advance(double dtSec);

    bool HasFrame() const { return m_hasFrame && !m_frame.empty(); }
    const BYTE* FrameData() const { return m_frame.empty() ? nullptr : m_frame.data(); }
    int  FrameWidth()  const { return m_w; }
    int  FrameHeight() const { return m_h; }
    unsigned Serial() const { return m_serial; }

    double Duration() const { return m_duration; }      // 秒，0 = 未知
    double SourceFps() const { return m_srcFps; }      // 源视频帧率（如 60fps 视频壁纸按此渲染）
    double Position() const { return m_clock; }
    const std::wstring& File()  const { return m_path; }
    const std::wstring& Error() const { return m_error; }

private:
    struct DecodedFrame {
        std::vector<BYTE> data;
        double ts = 0.0;
    };

    static DWORD WINAPI ThreadEntry(LPVOID p);
    void Worker();
    bool WorkerOpen(IMFSourceReader** outReader);
    bool ConvertSample(IMFSample* sample, std::vector<BYTE>& dst);
    void Fail(const wchar_t* what, long hr);

    std::wstring m_path;
    std::wstring m_error;

    // ---- 跨线程共享（m_cs 保护）
    CRITICAL_SECTION     m_cs;
    CONDITION_VARIABLE   m_cv;
    HANDLE m_thread = nullptr;
    HANDLE m_readyEv = nullptr;
    bool   m_stop = false;
    bool   m_opened = false;
    double m_clock = 0.0;                       // 播放时钟（秒）
    std::vector<DecodedFrame> m_queue;          // 后台解好的帧（按时间戳升序）
    std::vector<std::vector<BYTE>> m_pool;      // 主线程用完归还的空缓冲，后台复用

    // ---- 仅主线程访问
    volatile LONG m_openFlag = 0;
    std::vector<BYTE> m_frame;
    bool   m_hasFrame = false;
    unsigned m_serial = 0;

    // ---- 仅解码线程访问（WorkerOpen 在 ready 事件前写好，之后只读）
    int    m_w = 0, m_h = 0;
    LONG   m_stride = 0;
    double m_duration = 0.0;
    double m_srcFps = 30.0;
};