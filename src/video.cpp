#include "video.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

static bool EnsureMF()
{
    static bool tried = false;
    static bool ok = false;
    if (!tried) {
        tried = true;
        ok = SUCCEEDED(MFStartup(MF_VERSION));
    }
    return ok;
}

VideoPlayer::VideoPlayer()
{
    InitializeCriticalSectionAndSpinCount(&m_cs, 400);
    InitializeConditionVariable(&m_cv);
}

VideoPlayer::~VideoPlayer()
{
    Close();
    DeleteCriticalSection(&m_cs);
}

void VideoPlayer::Fail(const wchar_t* what, long hr)
{
    wchar_t buf[160] = {};
    swprintf_s(buf, L"%ls失败（0x%08lX）", what, (unsigned long)hr);
    EnterCriticalSection(&m_cs);
    m_error = buf;
    LeaveCriticalSection(&m_cs);
}

DWORD WINAPI VideoPlayer::ThreadEntry(LPVOID p)
{
    static_cast<VideoPlayer*>(p)->Worker();
    return 0;
}

void VideoPlayer::Close()
{
    InterlockedExchange(&m_openFlag, 0);
    EnterCriticalSection(&m_cs);
    m_stop = true;
    WakeAllConditionVariable(&m_cv);
    LeaveCriticalSection(&m_cs);

    if (m_thread) {
        const DWORD wr = WaitForSingleObject(m_thread, 8000);
        if (wr == WAIT_TIMEOUT) TerminateThread(m_thread, 0);   // 极端情况兜底，避免关视频时卡死界面
        CloseHandle(m_thread);
        m_thread = nullptr;
    }
    if (m_readyEv) { CloseHandle(m_readyEv); m_readyEv = nullptr; }

    EnterCriticalSection(&m_cs);
    m_queue.clear();
    m_pool.clear();
    m_stop = false;
    m_opened = false;
    m_clock = 0.0;
    LeaveCriticalSection(&m_cs);

    m_frame.clear();
    m_frame.shrink_to_fit();
    m_hasFrame = false;
    m_w = m_h = 0;
    m_stride = 0;
    m_duration = 0.0;
    m_srcFps = 30.0;
    m_error.clear();
    m_path.clear();
}

bool VideoPlayer::Open(const std::wstring& path)
{
    Close();
    m_path = path;
    if (path.empty()) { m_error = L"没有选择视频文件"; return false; }
    if (!EnsureMF()) { m_error = L"系统 Media Foundation 初始化失败"; return false; }

    EnterCriticalSection(&m_cs);
    m_stop = false;
    m_opened = false;
    m_clock = 0.0;
    LeaveCriticalSection(&m_cs);
    m_error.clear();

    m_readyEv = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!m_readyEv) { m_error = L"内存不足"; Close(); m_path = path; return false; }
    m_thread = CreateThread(nullptr, 0, ThreadEntry, this, 0, nullptr);
    if (!m_thread) { m_error = L"创建解码线程失败"; Close(); m_path = path; return false; }

    // 解码线程打开文件并解出首帧后发信号（或出错时也发信号）
    const DWORD wr = WaitForSingleObject(m_readyEv, 15000);
    if (wr == WAIT_TIMEOUT) {
        Close();
        m_error = L"打开视频超时";
        m_path = path;
        return false;
    }

    bool ok = false;
    std::wstring err;
    EnterCriticalSection(&m_cs);
    ok = m_opened;
    err = m_error;
    LeaveCriticalSection(&m_cs);
    if (!ok) {
        if (err.empty()) err = L"没有解码出视频画面";
        Close();
        m_error = err;
        m_path = path;
        return false;
    }

    InterlockedExchange(&m_openFlag, 1);
    Advance(0.0);                  // 立即取出首帧（ts = 0）
    if (!HasFrame()) {
        Close();
        m_error = L"没有解码出视频画面";
        m_path = path;
        return false;
    }
    return true;
}

// 解码线程打开 Media Foundation Source Reader（原 Open 的前半段，全部在后台线程执行）
bool VideoPlayer::WorkerOpen(IMFSourceReader** outReader)
{
    IMFSourceReader* reader = nullptr;
    IMFAttributes* attr = nullptr;
    HRESULT hr = MFCreateAttributes(&attr, 2);
    if (SUCCEEDED(hr) && attr) {
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, FALSE);
    }
    hr = MFCreateSourceReaderFromURL(m_path.c_str(), attr, &reader);
    if (attr) attr->Release();
    if (FAILED(hr) || !reader) { Fail(L"打开视频", (long)hr); return false; }

    // 只要视频流，不选音频流（壁纸静音播放，省一份解码）
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (FAILED(hr)) { Fail(L"查找视频流", (long)hr); reader->Release(); return false; }

    // 原生分辨率与源帧率
    UINT32 nw = 0, nh = 0;
    double srcFps = 0.0;
    {
        IMFMediaType* native = nullptr;
        if (SUCCEEDED(reader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native)) && native) {
            MFGetAttributeSize(native, MF_MT_FRAME_SIZE, &nw, &nh);
            UINT32 fn = 0, fd = 0;
            if (SUCCEEDED(MFGetAttributeRatio(native, MF_MT_FRAME_RATE, &fn, &fd)) && fn > 0 && fd > 0)
                srcFps = (double)fn / (double)fd;
            native->Release();
        }
    }

    // 输出 BGRA（RGB32）。超过 1080p 的源缩小到 1080p 内，省 CPU / 显存
    UINT32 ow = 0, oh = 0;
    if (nw > 0 && nh > 0 && (nw > 1920 || nh > 1080)) {
        const double s = std::min(1920.0 / nw, 1080.0 / nh);
        ow = (UINT32)((int)(nw * s) & ~1);
        oh = (UINT32)((int)(nh * s) & ~1);
        if (ow < 2) ow = 2;
        if (oh < 2) oh = 2;
    }

    auto setOutType = [&](UINT32 w, UINT32 h) -> HRESULT {
        IMFMediaType* mt = nullptr;
        HRESULT r = MFCreateMediaType(&mt);
        if (FAILED(r)) return r;
        mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
        mt->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
        if (w && h) mt->SetUINT64(MF_MT_FRAME_SIZE, ((UINT64)w << 32) | h);
        r = reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
        mt->Release();
        return r;
    };

    hr = E_FAIL;
    if (ow && oh) hr = setOutType(ow, oh);
    if (FAILED(hr)) hr = setOutType(0, 0);
    if (FAILED(hr)) { Fail(L"设置视频输出格式", (long)hr); reader->Release(); return false; }

    IMFMediaType* cur = nullptr;
    hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    if (FAILED(hr) || !cur) { Fail(L"读取视频格式", (long)hr); reader->Release(); return false; }
    UINT32 cw = 0, ch = 0;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &cw, &ch);
    UINT32 st = 0;
    LONG stride = 0;
    if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) stride = (LONG)(int)st;
    if (srcFps < 1.0) {
        UINT32 fn = 0, fd = 0;
        if (SUCCEEDED(MFGetAttributeRatio(cur, MF_MT_FRAME_RATE, &fn, &fd)) && fn > 0 && fd > 0)
            srcFps = (double)fn / (double)fd;
    }
    cur->Release();
    if (!cw || !ch) { Fail(L"视频尺寸无效", E_FAIL); reader->Release(); return false; }
    m_w = (int)cw;
    m_h = (int)ch;
    m_stride = stride;
    if (srcFps >= 5.0 && srcFps <= 240.0) m_srcFps = srcFps;

    // 时长（拿不到也不影响播放，靠文件尾自动循环）
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(reader->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var)) &&
        var.vt == VT_UI8) {
        m_duration = (double)var.uhVal.QuadPart / 1e7;
    }
    PropVariantClear(&var);

    *outReader = reader;
    return true;
}

// 把一帧样本转成紧密排列的 BGRA：优先 IMF2DBuffer 直接锁内存（跳过 ConvertToContiguousBuffer 的整帧拷贝），
// 行距等于宽*4 时只做一次 memcpy。
bool VideoPlayer::ConvertSample(IMFSample* sample, std::vector<BYTE>& dst)
{
    if (!sample || m_w <= 0 || m_h <= 0) return false;
    const size_t dstPitch = (size_t)m_w * 4;
    const size_t need = dstPitch * (size_t)m_h;
    if (dst.size() != need) dst.resize(need);

    IMFMediaBuffer* buf = nullptr;
    if (FAILED(sample->GetBufferByIndex(0, &buf)) || !buf) return false;

    bool done = false;
    IMF2DBuffer* b2d = nullptr;
    if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&b2d))) && b2d) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(b2d->Lock2D(&scan0, &pitch)) && scan0) {
            const LONG p = (pitch != 0) ? pitch : (LONG)dstPitch;
            if (p == (LONG)dstPitch) {
                memcpy(dst.data(), scan0, need);
            } else {
                for (int y = 0; y < m_h; ++y) {
                    const BYTE* src = (p > 0) ? (scan0 + (size_t)y * (size_t)p)
                                              : (scan0 + (size_t)(m_h - 1 - y) * (size_t)(-p));
                    memcpy(dst.data() + (size_t)y * dstPitch, src, dstPitch);
                }
            }
            b2d->Unlock2D();
            done = true;
        }
        b2d->Release();
    }
    if (!done) {
        BYTE* p = nullptr;
        DWORD len = 0;
        if (SUCCEEDED(buf->Lock(&p, nullptr, &len)) && p) {
            size_t srcPitch = dstPitch;
            if (m_stride > 0 && (size_t)m_stride * (size_t)m_h <= (size_t)len) srcPitch = (size_t)m_stride;
            if ((size_t)len >= srcPitch * (size_t)m_h) {
                if (srcPitch == dstPitch) {
                    memcpy(dst.data(), p, need);
                } else {
                    for (int y = 0; y < m_h; ++y)
                        memcpy(dst.data() + (size_t)y * dstPitch, p + (size_t)y * srcPitch, dstPitch);
                }
                done = true;
            }
            buf->Unlock();
        }
    }
    buf->Release();
    return done;
}

// 解码线程主循环：持续预读（最多领先 3 帧）→ 入队；主线程按播放时钟取帧。
void VideoPlayer::Worker()
{
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMFSourceReader* reader = nullptr;
    if (!WorkerOpen(&reader)) {
        EnterCriticalSection(&m_cs);
        m_opened = false;
        LeaveCriticalSection(&m_cs);
        if (m_readyEv) SetEvent(m_readyEv);
        CoUninitialize();
        return;
    }

    bool baseSet = false;
    LONGLONG baseTs = 0;
    double lastTs = 0.0;
    double frameDur = 1.0 / 30.0;
    bool firstFrame = true;
    bool signaled = false;
    auto signalReady = [&]() { if (!signaled) { signaled = true; if (m_readyEv) SetEvent(m_readyEv); } };

    for (;;) {
        // 队列满（已领先 3 帧）就等主线程取走；同时是暂停 / 停止时的低 CPU 等待点
        EnterCriticalSection(&m_cs);
        while (!m_stop && m_queue.size() >= 3) SleepConditionVariableCS(&m_cv, &m_cs, 100);
        const bool stopNow = m_stop;
        LeaveCriticalSection(&m_cs);
        if (stopNow) break;

        IMFSample* smp = nullptr;
        DWORD flags = 0;
        LONGLONG ts = 0;
        HRESULT hr = reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &smp);
        if (FAILED(hr)) {
            if (smp) smp->Release();
            Fail(L"解码视频", (long)hr);
            signalReady();
            break;
        }
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
            if (smp) smp->Release();
            if (firstFrame) { signalReady(); break; }      // 空流：没解出任何画面
            // 等最后一帧显示够一帧时长再回开头（暂停时时钟不走 → 定格在最后一帧）
            for (;;) {
                EnterCriticalSection(&m_cs);
                const bool st = m_stop;
                const bool due = (m_clock >= lastTs + frameDur + 0.004);
                if (!st && !due) SleepConditionVariableCS(&m_cv, &m_cs, 50);
                LeaveCriticalSection(&m_cs);
                if (st || due) break;
            }
            if (m_stop) break;
            PROPVARIANT pos;
            PropVariantInit(&pos);
            pos.vt = VT_I8;
            pos.hVal.QuadPart = 0;
            reader->SetCurrentPosition(GUID_NULL, pos);
            PropVariantClear(&pos);

            std::vector<std::vector<BYTE>> trash;
            EnterCriticalSection(&m_cs);
            for (auto& f : m_queue) trash.push_back(std::move(f.data));
            m_queue.clear();
            m_clock = 0.0;
            LeaveCriticalSection(&m_cs);
            trash.clear();

            baseSet = false;
            firstFrame = true;
            lastTs = 0.0;
            frameDur = 1.0 / 30.0;
            continue;
        }
        if (!smp) continue;                                 // 流事件 / 暂无样本

        if (!baseSet) { baseSet = true; baseTs = ts; }
        long long rel = ts - baseTs;
        if (rel < 0) rel = 0;
        const double tsSec = (double)rel / 1e7;

        std::vector<BYTE> buf;
        EnterCriticalSection(&m_cs);
        if (!m_pool.empty()) { buf.swap(m_pool.back()); m_pool.pop_back(); }
        LeaveCriticalSection(&m_cs);

        const bool ok = ConvertSample(smp, buf);
        smp->Release();
        if (!ok) {
            Fail(L"视频帧转换失败", E_FAIL);
            signalReady();
            break;
        }
        if (!firstFrame) {
            const double d = tsSec - lastTs;
            if (d > 0.001 && d < 1.0) frameDur = d;
        }
        lastTs = tsSec;
        const double stamp = firstFrame ? 0.0 : tsSec;
        firstFrame = false;

        EnterCriticalSection(&m_cs);
        DecodedFrame f;
        f.ts = stamp;
        f.data.swap(buf);
        m_queue.push_back(std::move(f));
        if (!signaled) {
            m_opened = true;
            signaled = true;
            if (m_readyEv) SetEvent(m_readyEv);
        }
        LeaveCriticalSection(&m_cs);
    }

    if (reader) reader->Release();
    signalReady();
    CoUninitialize();
}

void VideoPlayer::Advance(double dtSec)
{
    if (!m_openFlag) return;
    if (dtSec < 0.0) dtSec = 0.0;
    if (dtSec > 0.25) dtSec = 0.25;

    EnterCriticalSection(&m_cs);
    if (dtSec > 0.0) m_clock += dtSec;
    const double clk = m_clock;

    // 取队列里所有已到期的帧中最新的那一帧（O(1) 交换缓冲，零拷贝）
    int pick = -1;
    for (size_t i = 0; i < m_queue.size(); ++i) {
        if (m_queue[i].ts <= clk + 0.004) pick = (int)i;
        else break;
    }
    if (pick >= 0) {
        for (int i = 0; i < pick; ++i) m_pool.push_back(std::move(m_queue[i].data));
        std::vector<BYTE> chosen = std::move(m_queue[pick].data);
        m_queue.erase(m_queue.begin(), m_queue.begin() + pick + 1);
        if (!m_frame.empty()) m_pool.push_back(std::move(m_frame));
        m_frame.swap(chosen);
        m_hasFrame = true;
        ++m_serial;
    }
    if (pick >= 0 || dtSec > 0.0) WakeAllConditionVariable(&m_cv);
    LeaveCriticalSection(&m_cs);
}