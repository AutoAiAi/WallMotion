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

void VideoPlayer::Fail(const wchar_t* what, long hr)
{
    wchar_t buf[160] = {};
    swprintf_s(buf, L"%ls失败（0x%08lX）", what, (unsigned long)hr);
    m_error = buf;
}

void VideoPlayer::Close()
{
    if (m_pending) { m_pending->Release(); m_pending = nullptr; }
    if (m_reader)  { m_reader->Release();  m_reader = nullptr; }
    m_w = m_h = 0;
    m_stride = 0;
    m_frame.clear();
    m_frame.shrink_to_fit();
    m_hasFrame = false;
    m_baseSet = false;
    m_baseTs = 0;
    m_pendingTs = 0.0;
    m_clock = 0.0;
    m_duration = 0.0;
    m_error.clear();
    m_path.clear();
}

bool VideoPlayer::Open(const std::wstring& path)
{
    Close();
    m_path = path;
    if (path.empty()) { m_error = L"没有选择视频文件"; return false; }
    if (!EnsureMF()) { m_error = L"系统 Media Foundation 初始化失败"; return false; }

    IMFAttributes* attr = nullptr;
    HRESULT hr = MFCreateAttributes(&attr, 2);
    if (SUCCEEDED(hr) && attr) {
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE);
        attr->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, FALSE);
    }
    hr = MFCreateSourceReaderFromURL(path.c_str(), attr, &m_reader);
    if (attr) attr->Release();
    if (FAILED(hr) || !m_reader) { Fail(L"打开视频", (long)hr); Close(); m_path = path; return false; }

    // 只要视频流，不选音频流（壁纸静音播放，省一份解码）
    m_reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    hr = m_reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    if (FAILED(hr)) { Fail(L"查找视频流", (long)hr); Close(); m_path = path; return false; }

    // 原生分辨率
    UINT32 nw = 0, nh = 0;
    {
        IMFMediaType* native = nullptr;
        if (SUCCEEDED(m_reader->GetNativeMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, &native)) && native) {
            MFGetAttributeSize(native, MF_MT_FRAME_SIZE, &nw, &nh);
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
        r = m_reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, mt);
        mt->Release();
        return r;
    };

    hr = E_FAIL;
    if (ow && oh) hr = setOutType(ow, oh);
    if (FAILED(hr)) hr = setOutType(0, 0);
    if (FAILED(hr)) { Fail(L"设置视频输出格式", (long)hr); Close(); m_path = path; return false; }

    IMFMediaType* cur = nullptr;
    hr = m_reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &cur);
    if (FAILED(hr) || !cur) { Fail(L"读取视频格式", (long)hr); Close(); m_path = path; return false; }
    UINT32 cw = 0, ch = 0;
    MFGetAttributeSize(cur, MF_MT_FRAME_SIZE, &cw, &ch);
    UINT32 st = 0;
    if (SUCCEEDED(cur->GetUINT32(MF_MT_DEFAULT_STRIDE, &st))) m_stride = (LONG)(int)st;
    cur->Release();
    if (!cw || !ch) { m_error = L"视频尺寸无效"; Close(); m_path = path; return false; }
    m_w = (int)cw;
    m_h = (int)ch;

    // 时长（拿不到也不影响播放，靠文件尾自动循环）
    PROPVARIANT var;
    PropVariantInit(&var);
    if (SUCCEEDED(m_reader->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &var)) &&
        var.vt == VT_UI8) {
        m_duration = (double)var.uhVal.QuadPart / 1e7;
    }
    PropVariantClear(&var);

    // 解出首帧，保证切过去立刻有画面
    m_clock = 0.0;
    Pump(0.0, 1);
    if (!m_hasFrame) {
        if (m_error.empty()) m_error = L"没有解码出视频画面";
        Close();
        m_path = path;
        return false;
    }
    return true;
}

bool VideoPlayer::ConvertSample(IMFSample* sample)
{
    if (!sample || m_w <= 0 || m_h <= 0) return false;
    IMFMediaBuffer* buf = nullptr;
    HRESULT hr = sample->ConvertToContiguousBuffer(&buf);
    if (FAILED(hr) || !buf) return false;

    const size_t dstPitch = (size_t)m_w * 4;
    std::vector<BYTE> tmp;
    tmp.resize(dstPitch * (size_t)m_h);

    bool done = false;
    IMF2DBuffer* b2d = nullptr;
    if (SUCCEEDED(buf->QueryInterface(IID_PPV_ARGS(&b2d))) && b2d) {
        BYTE* scan0 = nullptr;
        LONG pitch = 0;
        if (SUCCEEDED(b2d->Lock2D(&scan0, &pitch)) && scan0) {
            const LONG p = (pitch != 0) ? pitch : (LONG)dstPitch;
            for (int y = 0; y < m_h; ++y) {
                const BYTE* src = (p >= 0) ? (scan0 + (size_t)y * (size_t)p)
                                           : (scan0 + (size_t)(m_h - 1 - y) * (size_t)(-p));
                memcpy(tmp.data() + (size_t)y * dstPitch, src, dstPitch);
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
            LONG pitch = (m_stride != 0) ? m_stride : (LONG)dstPitch;
            const size_t need = dstPitch * (size_t)m_h;
            if ((size_t)len >= need || pitch < 0) {
                for (int y = 0; y < m_h; ++y) {
                    const BYTE* src = (pitch >= 0) ? (p + (size_t)y * (size_t)pitch)
                                                   : (p + (size_t)(m_h - 1 - y) * (size_t)(-pitch));
                    memcpy(tmp.data() + (size_t)y * dstPitch, src, dstPitch);
                }
                done = true;
            }
            buf->Unlock();
        }
    }
    buf->Release();
    if (!done) return false;

    m_frame.swap(tmp);
    m_hasFrame = true;
    ++m_serial;
    return true;
}

void VideoPlayer::SeekToStart()
{
    if (!m_reader) return;
    PROPVARIANT pos;
    PropVariantInit(&pos);
    pos.vt = VT_I8;
    pos.hVal.QuadPart = 0;
    m_reader->SetCurrentPosition(GUID_NULL, pos);
    PropVariantClear(&pos);
    if (m_pending) { m_pending->Release(); m_pending = nullptr; }
    m_baseSet = false;
    m_baseTs = 0;
    m_pendingTs = 0.0;
    // 回到开头后时间戳从头开始计，播放时钟也必须归零（不能 fmod，否则 EOS 略早于时长时会跑飞）
    m_clock = 0.0;
}

void VideoPlayer::Pump(double clock, int maxDecodes)
{
    if (!m_reader) return;
    int decodes = 0;
    for (int guard = 0; guard < 64; ++guard) {
        // 取下一帧样本（先预读，再按时间戳决定是否显示）
        if (!m_pending) {
            DWORD flags = 0;
            LONGLONG ts = 0;
            IMFSample* smp = nullptr;
            HRESULT hr = m_reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0,
                                              nullptr, &flags, &ts, &smp);
            if (FAILED(hr)) {
                if (smp) smp->Release();
                Fail(L"解码视频", (long)hr);
                return;
            }
            if (flags & MF_SOURCE_READERF_ENDOFSTREAM) {
                if (smp) smp->Release();
                SeekToStart();
                return;
            }
            if (!smp) continue;
            if (!m_baseSet) { m_baseSet = true; m_baseTs = ts; }
            long long rel = ts - m_baseTs;
            if (rel < 0) rel = 0;
            m_pending = smp;
            m_pendingTs = (double)rel / 1e7;
        }

        // 还没到显示时间 → 继续显示上一帧
        if (m_hasFrame && m_pendingTs > clock + 0.001) return;
        // 首帧：无论时间戳都立刻显示
        if (!ConvertSample(m_pending)) {
            m_pending->Release();
            m_pending = nullptr;
            m_error = L"视频帧转换失败";
            return;
        }
        m_pending->Release();
        m_pending = nullptr;
        ++decodes;
        if (decodes >= maxDecodes) return;
        if (!m_hasFrame) return;
    }
}

void VideoPlayer::Advance(double dtSec)
{
    if (!m_reader) return;
    if (dtSec < 0.0) dtSec = 0.0;
    if (dtSec > 0.25) dtSec = 0.25;
    if (dtSec == 0.0) return;          // 暂停 / 首帧已在 Open 中解出

    m_clock += dtSec;
    // 单次最多解 4 帧，避免卡顿；丢帧靠时钟追上
    Pump(m_clock, 4);
}
