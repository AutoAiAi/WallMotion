// recorder.cpp —— 3A 屏幕录像（已集成进主程序：主 exe 带 --recorder 运行；也可单独编译成小工具）
// 用法：
//   主程序.exe --recorder [--dir <保存目录>]
//   单独编译时：3AWallMotion-ScreenRecorder-x64.exe [--dir <保存目录>]
//   --selftest <秒数> <输出文件>   无界面自测：录全屏指定秒数后退出（退出码 0 成功 / 1 失败）
// 功能：全屏 / 框选区域 → GDI 抓屏 → Media Foundation(H.264) 编码为 MP4；
//       可选麦克风 + 系统声音（WASAPI 采集，AAC 混流进同一个 MP4）；
//       支持暂停/继续、停止；录制时隐藏窗口，托盘图标 / 全局热键（F7 暂停、F8 停止、Ctrl+Shift+F9 停止）
#define _WIN32_WINNT 0x0601
#include <windows.h>
#include <windowsx.h>
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <string>
#include <vector>
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cmath>
using std::min;
using std::max;

static HINSTANCE g_inst = nullptr;
static HWND g_hwnd = nullptr;
static HWND g_btnFull = nullptr, g_btnRegion = nullptr, g_btnPause = nullptr, g_btnStop = nullptr, g_btnOpen = nullptr;
static HWND g_chkMic = nullptr, g_chkSys = nullptr, g_status = nullptr;
static HFONT g_font = nullptr;

static std::wstring g_outDir;
static std::wstring g_lastFile;
static volatile LONG g_stopFlag = 0;
static volatile LONG g_recording = 0;
static volatile LONG g_paused = 0;
static HANDLE g_recThread = nullptr;
static volatile LONG g_recErrorFlag = 0;
static volatile LONG g_recFrames = 0;
static wchar_t g_recError[512] = {};
static std::wstring g_recWarn;      // 音频等非致命提示

// 时间轴（暂停时冻结）：录制线程读，UI 线程写，用临界区保护
static CRITICAL_SECTION g_timeCs;
static bool g_timeCsInit = false;
static LONGLONG g_qpf = 0;
static LONGLONG g_pauseAccum100ns = 0;
static LARGE_INTEGER g_pauseStartQPC = {};

static bool g_trayAdded = false;
static NOTIFYICONDATAW g_nid = {};
static const UINT WM_TRAY = WM_APP + 1;
static const int kHotkeyStop = 1, kHotkeyPause = 2;

static const int IDC_BTN_FULL = 1001, IDC_BTN_REGION = 1002, IDC_BTN_OPEN = 1003;
static const int IDC_STATUS = 1005, IDC_BTN_PAUSE = 1004, IDC_BTN_STOP = 1006;
static const int IDC_CHK_MIC = 1007, IDC_CHK_SYS = 1008;
static const int IDM_TRAY_STOP = 2001, IDM_TRAY_OPEN = 2002, IDM_TRAY_EXIT = 2003, IDM_TRAY_PAUSE = 2004;

static bool g_optMic = true, g_optSys = true;   // 复选框状态：使用麦克风 / 使用抓取的声音

// WASAPI 接口 GUID（手写，避免 MinGW 下 __uuidof 兼容问题）
static const CLSID kClsidMMDeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const IID   kIIDIMMDeviceEnumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const IID   kIIDIAudioClient         = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const IID   kIIDIAudioCaptureClient  = { 0xc8adbd64, 0xe71e, 0x48a0, { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 } };
static const GUID  kSubFloat                = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID  kSubPcm                  = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

static int g_vx = 0, g_vy = 0, g_vw = 0, g_vh = 0;

static void SetStatus(const std::wstring& s) {
    if (g_status) SetWindowTextW(g_status, s.c_str());
}

static void CreateDirRecursive(const std::wstring& dir) {
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if ((dir[i] == L'\\' || dir[i] == L'/') && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
}

static std::wstring DefaultOutDir() {
    wchar_t v[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_MYVIDEO, nullptr, 0, v) == S_OK && v[0])
        return std::wstring(v) + L"\\WallMotion录屏";
    wchar_t up[MAX_PATH] = {};
    GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH);
    return std::wstring(up) + L"\\Videos\\WallMotion录屏";
}

static void UpdateVirtualScreen() {
    g_vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g_vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g_vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g_vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
}

// ---------------------------------------------------------------- WASAPI 音频采集（麦克风 / 系统声音）
struct AudioSource {
    IAudioClient* client = nullptr;
    IAudioCaptureClient* cap = nullptr;
    int sRate = 44100, sCh = 2;
    bool sFloat = true;
    std::vector<float> pend;    // 源采样率的立体声 float 帧（L,R 交替）
    double phase = 0.0;         // 重采样相位（以帧为单位）

    bool open(bool loopback) {
        IMMDeviceEnumerator* en = nullptr;
        if (FAILED(CoCreateInstance(kClsidMMDeviceEnumerator, nullptr, CLSCTX_ALL, kIIDIMMDeviceEnumerator, (void**)&en)) || !en) return false;
        IMMDevice* dev = nullptr;
        HRESULT hr = en->GetDefaultAudioEndpoint(loopback ? eRender : eCapture, eConsole, &dev);
        en->Release();
        if (FAILED(hr) || !dev) return false;
        hr = dev->Activate(kIIDIAudioClient, CLSCTX_ALL, nullptr, (void**)&client);
        dev->Release();
        if (FAILED(hr) || !client) { close(); return false; }
        WAVEFORMATEX* wf = nullptr;
        if (FAILED(client->GetMixFormat(&wf)) || !wf) { close(); return false; }
        sRate = (int)wf->nSamplesPerSec;
        sCh = (int)wf->nChannels;
        if (sRate <= 0 || sCh <= 0) { CoTaskMemFree(wf); close(); return false; }
        sFloat = false;
        if (wf->wFormatTag == WAVE_FORMAT_IEEE_FLOAT) sFloat = true;
        else if (wf->wFormatTag == WAVE_FORMAT_EXTENSIBLE) {
            const WAVEFORMATEXTENSIBLE* ext = (const WAVEFORMATEXTENSIBLE*)wf;
            if (memcmp(&ext->SubFormat, &kSubFloat, sizeof(GUID)) == 0) sFloat = true;
            else if (memcmp(&ext->SubFormat, &kSubPcm, sizeof(GUID)) == 0) sFloat = false;
            else { CoTaskMemFree(wf); close(); return false; }
        }
        DWORD flags = loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0;
        hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, 1000000, 0, wf, nullptr);
        CoTaskMemFree(wf);
        if (FAILED(hr)) { close(); return false; }
        hr = client->GetService(kIIDIAudioCaptureClient, (void**)&cap);
        if (FAILED(hr) || !cap) { close(); return false; }
        hr = client->Start();
        if (FAILED(hr)) { close(); return false; }
        return true;
    }

    void close() {
        if (client) client->Stop();
        if (cap) { cap->Release(); cap = nullptr; }
        if (client) { client->Release(); client = nullptr; }
        pend.clear();
        phase = 0.0;
    }

    // 取走当前可读的所有采集包 → 转成立体声 float 存入 pend
    void pump() {
        if (!cap) return;
        for (;;) {
            UINT32 next = 0;
            if (FAILED(cap->GetNextPacketSize(&next)) || next == 0) break;
            BYTE* data = nullptr;
            UINT32 nFrames = 0;
            DWORD flags = 0;
            if (FAILED(cap->GetBuffer(&data, &nFrames, &flags, nullptr, nullptr))) break;
            if (nFrames > 0 && data) {
                const bool silent = (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0;
                const size_t old = pend.size();
                pend.resize(old + (size_t)nFrames * 2);
                float* dst = pend.data() + old;
                if (silent) {
                    memset(dst, 0, (size_t)nFrames * 2 * sizeof(float));
                } else {
                    for (UINT32 i = 0; i < nFrames; ++i) {
                        float l = 0.0f, r = 0.0f;
                        if (sFloat) {
                            const float* p = (const float*)data + (size_t)i * sCh;
                            l = p[0];
                            r = p[sCh > 1 ? 1 : 0];
                        } else {
                            const short* p = (const short*)data + (size_t)i * sCh;
                            l = p[0] / 32768.0f;
                            r = p[sCh > 1 ? 1 : 0] / 32768.0f;
                        }
                        dst[i * 2] = l;
                        dst[i * 2 + 1] = r;
                    }
                }
            }
            cap->ReleaseBuffer(nFrames);
        }
    }

    void flush() {
        pend.clear();
        phase = 0.0;
    }

    // 产出 n 帧 44100Hz 立体声 16bit（不足补静音）
    void produce(short* out, int n) {
        const size_t framesTotal = pend.size() / 2;
        if (framesTotal == 0) {
            memset(out, 0, (size_t)n * 2 * sizeof(short));
            phase = 0.0;
            return;
        }
        const double step = (double)sRate / 44100.0;
        for (int i = 0; i < n; ++i) {
            const size_t i0 = (size_t)phase;
            if (i0 + 1 >= framesTotal) {
                out[i * 2] = 0;
                out[i * 2 + 1] = 0;
                phase += step;
                continue;
            }
            const double frac = phase - (double)i0;
            const float l = (float)(pend[i0 * 2] * (1.0 - frac) + pend[(i0 + 1) * 2] * frac);
            const float r = (float)(pend[i0 * 2 + 1] * (1.0 - frac) + pend[(i0 + 1) * 2 + 1] * frac);
            const float lc = max(-1.0f, min(1.0f, l));
            const float rc = max(-1.0f, min(1.0f, r));
            out[i * 2] = (short)lrintf(lc * 32767.0f);
            out[i * 2 + 1] = (short)lrintf(rc * 32767.0f);
            phase += step;
        }
        size_t drop = (size_t)phase;
        if (drop >= framesTotal) {
            pend.clear();
            phase = 0.0;
        } else if (drop > 0) {
            pend.erase(pend.begin(), pend.begin() + (std::ptrdiff_t)drop * 2);
            phase -= (double)drop;
        }
    }
};

// ---------------------------------------------------------------- 录制线程（GDI 抓屏 + 可选音频 + SinkWriter MP4）
struct RecJob {
    RECT rc;
    std::wstring outPath;
    bool useMic = false;
    bool useSys = false;
};

static bool MakeAudioType(bool outType, IMFMediaType** pp) {
    IMFMediaType* mt = nullptr;
    if (FAILED(MFCreateMediaType(&mt)) || !mt) return false;
    mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
    if (outType) {
        mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mt->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 16000);   // 128 kbps
    } else {
        mt->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        mt->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        mt->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        mt->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 44100 * 4);
    }
    mt->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, 44100);
    mt->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
    *pp = mt;
    return true;
}

static DWORD WINAPI RecThread(LPVOID param) {
    RecJob* job = (RecJob*)param;
    RECT rc = job->rc;
    std::wstring outPath = job->outPath;
    bool useMic = job->useMic;
    bool useSys = job->useSys;
    delete job;

    auto fail = [&](const wchar_t* msg) {
        wcscpy(g_recError, msg);
        InterlockedExchange(&g_recErrorFlag, 1);
    };

    int W = rc.right - rc.left, H = rc.bottom - rc.top;
    W &= ~1; H &= ~1;   // H.264 要求偶数尺寸
    if (W < 16 || H < 16) {
        fail(L"录制区域太小");
        InterlockedExchange(&g_recording, 0);
        return 0;
    }
    rc.right = rc.left + W;
    rc.bottom = rc.top + H;

    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool mfOk = SUCCEEDED(MFStartup(MF_VERSION));

    IMFSinkWriter* writer = nullptr;
    DWORD streamIdx = 0, audioIdx = 0;
    bool audioActive = false;
    HDC sdc = nullptr, mdc = nullptr;
    HBITMAP dib = nullptr;
    HGDIOBJ oldBmp = nullptr;
    void* bits = nullptr;
    int frames = 0;
    AudioSource micSrc, sysSrc;
    bool micOn = false, sysOn = false;

    if (mfOk) {
        auto makeVideoType = [&](const GUID& sub, UINT32 bitrate) -> IMFMediaType* {
            IMFMediaType* mt = nullptr;
            if (FAILED(MFCreateMediaType(&mt)) || !mt) return nullptr;
            mt->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
            mt->SetGUID(MF_MT_SUBTYPE, sub);
            MFSetAttributeSize(mt, MF_MT_FRAME_SIZE, (UINT32)W, (UINT32)H);
            MFSetAttributeRatio(mt, MF_MT_FRAME_RATE, 30, 1);
            MFSetAttributeRatio(mt, MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
            mt->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
            if (bitrate) mt->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
            return mt;
        };

        IMFAttributes* attrs = nullptr;
        MFCreateAttributes(&attrs, 2);
        if (attrs) {
            attrs->SetUINT32(MF_SINK_WRITER_DISABLE_THROTTLING, TRUE);
            attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE);
        }
        HRESULT hr = MFCreateSinkWriterFromURL(outPath.c_str(), nullptr, attrs, &writer);
        if (attrs) attrs->Release();

        double px = (double)W * (double)H * 30.0;
        UINT32 bitrate = (UINT32)(px * 0.12);
        if (bitrate < 1500000u) bitrate = 1500000u;
        if (bitrate > 20000000u) bitrate = 20000000u;

        IMFMediaType* outType = (SUCCEEDED(hr) && writer) ? makeVideoType(MFVideoFormat_H264, bitrate) : nullptr;
        if (outType) {
            hr = writer->AddStream(outType, &streamIdx);
            outType->Release();
        } else hr = E_FAIL;

        IMFMediaType* inType = SUCCEEDED(hr) ? makeVideoType(MFVideoFormat_RGB32, 0) : nullptr;
        if (inType) {
            hr = writer->SetInputMediaType(streamIdx, inType, nullptr);
            inType->Release();
        } else hr = E_FAIL;

        // 音频流（可选）：先尝试打开采集源，打不开就只录画面
        if (SUCCEEDED(hr) && (useMic || useSys)) {
            if (useMic) { micOn = micSrc.open(false); useMic = micOn; }
            if (useSys) { sysOn = sysSrc.open(true); useSys = sysOn; }
            if (micOn || sysOn) {
                IMFMediaType* aOut = nullptr;
                IMFMediaType* aIn = nullptr;
                if (MakeAudioType(true, &aOut)) {
                    const HRESULT h1 = writer->AddStream(aOut, &audioIdx);
                    aOut->Release();
                    if (SUCCEEDED(h1) && MakeAudioType(false, &aIn)) {
                        const HRESULT h2 = writer->SetInputMediaType(audioIdx, aIn, nullptr);
                        aIn->Release();
                        if (SUCCEEDED(h2)) audioActive = true;
                    }
                }
                if (!audioActive) {
                    if (micOn) { micSrc.close(); micOn = false; }
                    if (sysOn) { sysSrc.close(); sysOn = false; }
                }
                if (micOn && !sysOn) g_recWarn = L"仅麦克风声音";
                else if (!micOn && sysOn) g_recWarn = L"仅系统声音";
                else if (!micOn && !sysOn) g_recWarn = L"音频设备不可用，仅录制画面";
            } else {
                g_recWarn = L"音频设备不可用，仅录制画面";
            }
        }

        if (SUCCEEDED(hr)) hr = writer->BeginWriting();
        if (FAILED(hr)) fail(L"无法启动视频编码器（Media Foundation H.264）");
    } else {
        fail(L"媒体组件初始化失败");
    }

    if (!g_recErrorFlag) {
        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = W;
        bmi.bmiHeader.biHeight = -H;          // 自顶向下
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        sdc = GetDC(nullptr);
        mdc = sdc ? CreateCompatibleDC(sdc) : nullptr;
        dib = (sdc && mdc) ? CreateDIBSection(sdc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0) : nullptr;
        if (!sdc || !mdc || !dib || !bits) {
            fail(L"无法创建抓屏缓冲区");
        } else {
            oldBmp = SelectObject(mdc, dib);
        }
    }

    if (!g_recErrorFlag && writer && bits) {
        LARGE_INTEGER freq, t0;
        QueryPerformanceFrequency(&freq);
        QueryPerformanceCounter(&t0);
        const LONGLONG kDur = 10000000LL / 30;   // 每帧 333333 (100ns)
        const DWORD bufBytes = (DWORD)W * (DWORD)H * 4;
        LONGLONG audioProduced = 0;

        auto activeElapsed = [&]() -> LONGLONG {
            LARGE_INTEGER now;
            QueryPerformanceCounter(&now);
            LONGLONG elapsed = 0;
            EnterCriticalSection(&g_timeCs);
            const LONGLONG raw = (now.QuadPart - t0.QuadPart) * 10000000LL / freq.QuadPart;
            elapsed = raw - g_pauseAccum100ns;
            if (g_paused) {
                const LONGLONG pStart = (g_pauseStartQPC.QuadPart > t0.QuadPart) ? g_pauseStartQPC.QuadPart : t0.QuadPart;
                elapsed -= (now.QuadPart - pStart) * 10000000LL / freq.QuadPart;
            }
            LeaveCriticalSection(&g_timeCs);
            return elapsed > 0 ? elapsed : 0;
        };

        while (!g_stopFlag) {
            if (g_paused) {
                // 暂停：清空采集缓冲，时间轴冻结
                if (micOn) { micSrc.pump(); micSrc.flush(); }
                if (sysOn) { sysSrc.pump(); sysSrc.flush(); }
                Sleep(10);
                continue;
            }
            const LONGLONG act = activeElapsed();
            bool did = false;

            // 视频帧（30fps，按活跃时间排时间戳）
            const LONGLONG vTarget = (LONGLONG)frames * kDur;
            if (act >= vTarget) {
                BitBlt(mdc, 0, 0, W, H, sdc, rc.left, rc.top, SRCCOPY | CAPTUREBLT);

                IMFMediaBuffer* buf = nullptr;
                if (FAILED(MFCreateMemoryBuffer(bufBytes, &buf)) || !buf) { fail(L"内存不足，录制中断"); break; }
                BYTE* dst = nullptr;
                if (FAILED(buf->Lock(&dst, nullptr, nullptr)) || !dst) { buf->Release(); fail(L"缓冲区锁定失败"); break; }
                memcpy(dst, bits, bufBytes);
                buf->Unlock();
                buf->SetCurrentLength(bufBytes);

                IMFSample* sample = nullptr;
                if (FAILED(MFCreateSample(&sample)) || !sample) { buf->Release(); fail(L"内存不足，录制中断"); break; }
                sample->AddBuffer(buf);
                buf->Release();
                sample->SetSampleTime(vTarget);
                sample->SetSampleDuration(kDur);

                HRESULT wr = writer->WriteSample(streamIdx, sample);
                sample->Release();
                if (FAILED(wr)) {
                    wchar_t eb[160];
                    swprintf(eb, 160, L"写入视频帧失败 (0x%08X)", (unsigned)wr);
                    fail(eb);
                    break;
                }
                ++frames;
                InterlockedExchange(&g_recFrames, frames);
                did = true;
            }

            // 音频（44100Hz 立体声 16bit，按活跃时间补齐/写入）
            if (audioActive && (micOn || sysOn)) {
                if (micOn) micSrc.pump();
                if (sysOn) sysSrc.pump();
                const LONGLONG want = act * 44100LL / 10000000LL;
                short mbuf[1024 * 2];
                short sbuf[1024 * 2];
                short tbuf[1024 * 2];
                while (audioProduced < want) {
                    int chunk = (int)min<LONGLONG>(1024, want - audioProduced);
                    memset(mbuf, 0, (size_t)chunk * 2 * sizeof(short));
                    if (micOn) {
                        micSrc.produce(sbuf, chunk);
                        for (int i = 0; i < chunk * 2; ++i) {
                            int v = (int)mbuf[i] + (int)sbuf[i];
                            mbuf[i] = (short)max(-32768, min(32767, v));
                        }
                    }
                    if (sysOn) {
                        sysSrc.produce(tbuf, chunk);
                        for (int i = 0; i < chunk * 2; ++i) {
                            int v = (int)mbuf[i] + (int)tbuf[i];
                            mbuf[i] = (short)max(-32768, min(32767, v));
                        }
                    }
                    const DWORD abytes = (DWORD)chunk * 4;
                    IMFMediaBuffer* abuf = nullptr;
                    if (FAILED(MFCreateMemoryBuffer(abytes, &abuf)) || !abuf) break;
                    BYTE* adst = nullptr;
                    if (FAILED(abuf->Lock(&adst, nullptr, nullptr)) || !adst) { abuf->Release(); break; }
                    memcpy(adst, mbuf, abytes);
                    abuf->Unlock();
                    abuf->SetCurrentLength(abytes);
                    IMFSample* as = nullptr;
                    if (FAILED(MFCreateSample(&as)) || !as) { abuf->Release(); break; }
                    as->AddBuffer(abuf);
                    abuf->Release();
                    const LONGLONG atime = audioProduced * 10000000LL / 44100;
                    const LONGLONG adur = (LONGLONG)chunk * 10000000LL / 44100;
                    as->SetSampleTime(atime);
                    as->SetSampleDuration(adur);
                    const HRESULT awr = writer->WriteSample(audioIdx, as);
                    as->Release();
                    if (FAILED(awr)) { audioActive = false; break; }
                    audioProduced += chunk;
                    did = true;
                }
            }

            if (!did) Sleep(3);
        }
    }

    if (micSrc.client) micSrc.close();
    if (sysSrc.client) sysSrc.close();
    if (writer) {
        if (!g_recErrorFlag) {
            if (FAILED(writer->Finalize()) && !g_recErrorFlag) fail(L"封装 MP4 失败");
        }
        writer->Release();
        writer = nullptr;
    }
    if (mdc) {
        if (oldBmp) SelectObject(mdc, oldBmp);
        DeleteDC(mdc);
    }
    if (dib) DeleteObject((HGDIOBJ)dib);
    if (sdc) ReleaseDC(nullptr, sdc);
    if (mfOk) MFShutdown();
    CoUninitialize();

    if (!g_recErrorFlag && frames <= 0) fail(L"没有录到画面");
    if (g_recErrorFlag) DeleteFileW(outPath.c_str());

    InterlockedExchange(&g_recording, 0);
    return 0;
}

// ---------------------------------------------------------------- 托盘图标（录制中显示）
static void AddTrayIcon() {
    if (g_trayAdded) return;
    g_nid = {};
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = (HICON)LoadIconW(g_inst, MAKEINTRESOURCEW(1));
    if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(g_nid.szTip, L"3A 屏幕录像 · 录制中（F7 暂停 / F8 停止 / Ctrl+Shift+F9 停止）", 128);
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
}

static void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
}

// ---------------------------------------------------------------- 录制控制
static void StopRecordingAndWait();
static void UpdateButtons();

static void TogglePause() {
    if (!g_recording) return;
    EnterCriticalSection(&g_timeCs);
    if (!g_paused) {
        QueryPerformanceCounter(&g_pauseStartQPC);
        InterlockedExchange(&g_paused, 1);
    } else {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        if (g_qpf > 0 && now.QuadPart > g_pauseStartQPC.QuadPart)
            g_pauseAccum100ns += (now.QuadPart - g_pauseStartQPC.QuadPart) * 10000000LL / g_qpf;
        InterlockedExchange(&g_paused, 0);
    }
    LeaveCriticalSection(&g_timeCs);
}

static bool StartRecording(RECT rc, const std::wstring& explicitPath, bool useMic, bool useSys) {
    if (g_recording) return false;
    UpdateVirtualScreen();

    std::wstring path = explicitPath;
    if (path.empty()) {
        CreateDirRecursive(g_outDir);
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t name[96];
        swprintf(name, 96, L"ScreenRecord_%04d%02d%02d_%02d%02d%02d.mp4",
                 st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        path = g_outDir + L"\\" + name;
    } else {
        const size_t sl = path.find_last_of(L"\\/");
        if (sl != std::wstring::npos) CreateDirRecursive(path.substr(0, sl));
    }

    g_recError[0] = 0;
    g_recWarn.clear();
    InterlockedExchange(&g_recErrorFlag, 0);
    InterlockedExchange(&g_recFrames, 0);
    InterlockedExchange(&g_stopFlag, 0);
    InterlockedExchange(&g_paused, 0);
    if (g_timeCsInit) {
        EnterCriticalSection(&g_timeCs);
        g_pauseAccum100ns = 0;
        LeaveCriticalSection(&g_timeCs);
    }
    InterlockedExchange(&g_recording, 1);
    g_lastFile = path;

    RecJob* job = new RecJob{ rc, path, useMic, useSys };
    g_recThread = CreateThread(nullptr, 0, RecThread, job, 0, nullptr);
    if (!g_recThread) {
        delete job;
        InterlockedExchange(&g_recording, 0);
        SetStatus(L"启动录制失败");
        return false;
    }
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_HIDE);
        AddTrayIcon();
        RegisterHotKey(g_hwnd, kHotkeyPause, 0, VK_F7);
        RegisterHotKey(g_hwnd, kHotkeyStop, 0, VK_F8);
        UpdateButtons();
    }
    return true;
}

static void StopRecordingAndWait() {
    if (!g_recording && !g_recThread) return;
    if (g_paused) TogglePause();   // 暂停中停止：恢复时间轴让线程正常收尾
    InterlockedExchange(&g_stopFlag, 1);
    if (g_recThread) {
        WaitForSingleObject(g_recThread, 8000);
        CloseHandle(g_recThread);
        g_recThread = nullptr;
    }
    InterlockedExchange(&g_recording, 0);
    if (g_hwnd) {
        UnregisterHotKey(g_hwnd, kHotkeyPause);
        UnregisterHotKey(g_hwnd, kHotkeyStop);
    }
    RemoveTrayIcon();
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_SHOW);
        SetForegroundWindow(g_hwnd);
        UpdateButtons();
        if (g_recErrorFlag) {
            SetStatus(std::wstring(L"录制失败：") + g_recError);
        } else {
            const size_t sl = g_lastFile.find_last_of(L"\\/");
            const std::wstring name = (sl == std::wstring::npos) ? g_lastFile : g_lastFile.substr(sl + 1);
            std::wstring line = L"已保存：" + name + L"\n" + g_lastFile;
            if (!g_recWarn.empty()) line += L"（" + g_recWarn + L"）";
            SetStatus(line);
        }
    }
    if (g_recErrorFlag) {
        MessageBoxW(g_hwnd, g_recError, L"3A 屏幕录像", MB_OK | MB_ICONWARNING);
    }
}

static void RecordFullScreen() {
    if (g_recording) return;
    UpdateVirtualScreen();
    RECT rc = { g_vx, g_vy, g_vx + g_vw, g_vy + g_vh };
    StartRecording(rc, L"", g_optMic, g_optSys);
}

// ---------------------------------------------------------------- 区域框选覆盖层
static HWND g_selHwnd = nullptr;
static POINT g_selP0 = {}, g_selP1 = {};
static bool g_selDrag = false;
static bool g_selMic = true, g_selSys = true;

static LRESULT CALLBACK RegionProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT crc;
        GetClientRect(h, &crc);
        HBRUSH br = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &crc, br);
        DeleteObject(br);
        if (g_selDrag) {
            RECT r = { min(g_selP0.x, g_selP1.x), min(g_selP0.y, g_selP1.y),
                       max(g_selP0.x, g_selP1.x), max(g_selP0.y, g_selP1.y) };
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(48, 224, 120));
            HGDIOBJ op = SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, r.left, r.top, r.right, r.bottom);
            SelectObject(dc, ob);
            SelectObject(dc, op);
            DeleteObject(pen);
        }
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        HFONT f = CreateFontW(-18, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        HGDIOBJ of = f ? SelectObject(dc, f) : nullptr;
        RECT tr = { 0, 16, crc.right, 52 };
        DrawTextW(dc, L"拖动鼠标框选录制区域  ·  Esc 或右键取消", -1, &tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        if (of) SelectObject(dc, of);
        if (f) DeleteObject(f);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_SETCURSOR:
        SetCursor(LoadCursorW(nullptr, IDC_CROSS));
        return TRUE;
    case WM_LBUTTONDOWN:
        SetFocus(h);
        g_selDrag = true;
        g_selP0.x = g_selP1.x = GET_X_LPARAM(lp);
        g_selP0.y = g_selP1.y = GET_Y_LPARAM(lp);
        SetCapture(h);
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_MOUSEMOVE:
        if (g_selDrag) {
            g_selP1.x = GET_X_LPARAM(lp);
            g_selP1.y = GET_Y_LPARAM(lp);
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_LBUTTONUP: {
        if (!g_selDrag) return 0;
        g_selDrag = false;
        ReleaseCapture();
        RECT r = { min(g_selP0.x, g_selP1.x), min(g_selP0.y, g_selP1.y),
                   max(g_selP0.x, g_selP1.x), max(g_selP0.y, g_selP1.y) };
        const int w = r.right - r.left, hh = r.bottom - r.top;
        DestroyWindow(h);
        if (w >= 40 && hh >= 40) {
            RECT sr = { g_vx + r.left, g_vy + r.top, g_vx + r.right, g_vy + r.bottom };
            StartRecording(sr, L"", g_selMic, g_selSys);
        }
        return 0;
    }
    case WM_RBUTTONUP:
    case WM_CLOSE:
        g_selDrag = false;
        DestroyWindow(h);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) {
            g_selDrag = false;
            DestroyWindow(h);
            return 0;
        }
        break;
    case WM_DESTROY:
        g_selHwnd = nullptr;
        ShowWindow(g_hwnd, SW_SHOW);
        if (!g_recording) SetForegroundWindow(g_hwnd);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static void PickRegionAndRecord() {
    if (g_recording || g_selHwnd) return;
    UpdateVirtualScreen();
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = RegionProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
    wc.lpszClassName = L"WmRecRegionSel";
    RegisterClassExW(&wc);

    g_selMic = g_optMic;
    g_selSys = g_optSys;
    if (g_hwnd) ShowWindow(g_hwnd, SW_HIDE);
    HWND h = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"WmRecRegionSel", L"", WS_POPUP,
                             g_vx, g_vy, g_vw, g_vh, nullptr, nullptr, g_inst, nullptr);
    if (!h) {
        if (g_hwnd) ShowWindow(g_hwnd, SW_SHOW);
        return;
    }
    SetLayeredWindowAttributes(h, 0, 110, LWA_ALPHA);
    g_selHwnd = h;
    g_selDrag = false;
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(h);
    SetCursor(LoadCursorW(nullptr, IDC_CROSS));
}

static void UpdateButtons() {
    const bool rec = g_recording != 0;
    if (g_btnFull) EnableWindow(g_btnFull, !rec);
    if (g_btnRegion) EnableWindow(g_btnRegion, !rec);
    if (g_btnPause) {
        EnableWindow(g_btnPause, rec);
        SetWindowTextW(g_btnPause, g_paused ? L"▶\n继续(F7)" : L"⏸\n暂停(F7)");
    }
    if (g_btnStop) EnableWindow(g_btnStop, rec);
    if (g_chkMic) EnableWindow(g_chkMic, !rec);
    if (g_chkSys) EnableWindow(g_chkSys, !rec);
}

// ---------------------------------------------------------------- 主窗口
static void ShowTrayMenu() {
    HMENU m = CreatePopupMenu();
    if (g_recording) {
        AppendMenuW(m, MF_STRING, IDM_TRAY_PAUSE, g_paused ? L"继续录制（F7）" : L"暂停录制（F7）");
        AppendMenuW(m, MF_STRING, IDM_TRAY_STOP, L"停止录制（F8 / Ctrl+Shift+F9）");
    } else {
        AppendMenuW(m, MF_STRING | MF_GRAYED, IDM_TRAY_PAUSE, L"暂停录制（F7）");
        AppendMenuW(m, MF_STRING | MF_GRAYED, IDM_TRAY_STOP, L"停止录制（F8 / Ctrl+Shift+F9）");
    }
    AppendMenuW(m, MF_STRING, IDM_TRAY_OPEN, L"打开保存文件夹");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, IDM_TRAY_EXIT, L"退出");
    POINT pt;
    GetCursorPos(&pt);
    SetForegroundWindow(g_hwnd);
    TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_hwnd, nullptr);
    PostMessageW(g_hwnd, WM_NULL, 0, 0);
    DestroyMenu(m);
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_font = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                             OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
        // 参考「屏幕录像」工具布局：一排大按钮（录制全屏/区域/暂停/停止），底部输出文件夹 + 音频选项
        g_btnFull = CreateWindowExW(0, L"BUTTON", L"●\n录制全屏(F6)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_MULTILINE,
                                    14, 12, 104, 50, h, (HMENU)(INT_PTR)IDC_BTN_FULL, g_inst, nullptr);
        g_btnRegion = CreateWindowExW(0, L"BUTTON", L"⬚\n录制区域(F9)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_MULTILINE,
                                      124, 12, 100, 50, h, (HMENU)(INT_PTR)IDC_BTN_REGION, g_inst, nullptr);
        g_btnPause = CreateWindowExW(0, L"BUTTON", L"⏸\n暂停(F7)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_MULTILINE,
                                     230, 12, 88, 50, h, (HMENU)(INT_PTR)IDC_BTN_PAUSE, g_inst, nullptr);
        g_btnStop = CreateWindowExW(0, L"BUTTON", L"■\n停止(F8)", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON | BS_MULTILINE,
                                    324, 12, 88, 50, h, (HMENU)(INT_PTR)IDC_BTN_STOP, g_inst, nullptr);
        g_status = CreateWindowExW(0, L"STATIC", L"", WS_CHILD | WS_VISIBLE | SS_LEFT | SS_NOPREFIX,
                                   16, 70, 448, 44, h, (HMENU)(INT_PTR)IDC_STATUS, g_inst, nullptr);
        g_btnOpen = CreateWindowExW(0, L"BUTTON", L"📁 输出文件夹", WS_CHILD | WS_VISIBLE | BS_PUSHBUTTON,
                                    14, 126, 112, 30, h, (HMENU)(INT_PTR)IDC_BTN_OPEN, g_inst, nullptr);
        g_chkMic = CreateWindowExW(0, L"BUTTON", L"使用麦克风", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   236, 130, 92, 24, h, (HMENU)(INT_PTR)IDC_CHK_MIC, g_inst, nullptr);
        g_chkSys = CreateWindowExW(0, L"BUTTON", L"使用抓取的声音", WS_CHILD | WS_VISIBLE | BS_AUTOCHECKBOX,
                                   330, 130, 122, 24, h, (HMENU)(INT_PTR)IDC_CHK_SYS, g_inst, nullptr);
        HWND kids[] = { g_btnFull, g_btnRegion, g_btnPause, g_btnStop, g_btnOpen, g_chkMic, g_chkSys, g_status };
        for (HWND k : kids) if (k && g_font) SendMessageW(k, WM_SETFONT, (WPARAM)g_font, TRUE);
        SendMessageW(g_chkMic, BM_SETCHECK, g_optMic ? BST_CHECKED : BST_UNCHECKED, 0);
        SendMessageW(g_chkSys, BM_SETCHECK, g_optSys ? BST_CHECKED : BST_UNCHECKED, 0);
        SetStatus(L"保存到：" + g_outDir + L"\nF6 录制全屏 · F9 框选区域 · F7 暂停 · F8 停止");
        UpdateButtons();
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id == IDC_BTN_FULL) RecordFullScreen();
        else if (id == IDC_BTN_REGION) PickRegionAndRecord();
        else if (id == IDC_BTN_PAUSE) { TogglePause(); UpdateButtons(); }
        else if (id == IDC_BTN_STOP) StopRecordingAndWait();
        else if (id == IDC_CHK_MIC) g_optMic = SendMessageW(g_chkMic, BM_GETCHECK, 0, 0) == BST_CHECKED;
        else if (id == IDC_CHK_SYS) g_optSys = SendMessageW(g_chkSys, BM_GETCHECK, 0, 0) == BST_CHECKED;
        else if (id == IDC_BTN_OPEN) {
            CreateDirRecursive(g_outDir);
            ShellExecuteW(h, L"open", g_outDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == IDM_TRAY_STOP) StopRecordingAndWait();
        else if (id == IDM_TRAY_PAUSE) { TogglePause(); UpdateButtons(); }
        else if (id == IDM_TRAY_OPEN) {
            CreateDirRecursive(g_outDir);
            ShellExecuteW(h, L"open", g_outDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        } else if (id == IDM_TRAY_EXIT) {
            if (g_recording || g_recThread) StopRecordingAndWait();
            DestroyWindow(h);
        }
        return 0;
    }
    case WM_HOTKEY:
        if (wp == kHotkeyStop) {
            StopRecordingAndWait();
        } else if (wp == kHotkeyPause) {
            TogglePause();
            UpdateButtons();
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_F6) RecordFullScreen();
        else if (wp == VK_F7) { TogglePause(); UpdateButtons(); }
        else if (wp == VK_F8) StopRecordingAndWait();
        else if (wp == VK_F9) PickRegionAndRecord();
        return 0;
    case WM_TRAY:
        if (lp == WM_LBUTTONDBLCLK) {
            if (!g_recording) { ShowWindow(h, SW_SHOW); SetForegroundWindow(h); }
        } else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowTrayMenu();
        }
        return 0;
    case WM_CLOSE:
        if (g_recording || g_recThread) StopRecordingAndWait();
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ---------------------------------------------------------------- 入口
#ifdef WM_RECORDER_AS_MODULE
// 集成进主程序时由 main.cpp 的 wWinMain 在识别到 --recorder 后直接调用
int WINAPI WmRecorderMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
#else
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
#endif
    g_inst = inst;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    std::wstring selftestOut;
    int selftestSec = 0;
    g_outDir = DefaultOutDir();

    for (int i = 1; argv && i < argc; ++i) {
        if (!wcscmp(argv[i], L"--dir") && i + 1 < argc) {
            g_outDir = argv[++i];
        } else if (!wcscmp(argv[i], L"--selftest") && i + 1 < argc) {
            selftestSec = _wtoi(argv[i + 1]);
            if (i + 2 < argc) selftestOut = argv[i + 2];
            i += 2;
        }
    }
    if (argv) LocalFree(argv);

    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    g_qpf = (fq.QuadPart > 0) ? fq.QuadPart : 1;
    InitializeCriticalSection(&g_timeCs);
    g_timeCsInit = true;

    // 自测模式：隐藏窗口，直接录全屏 N 秒（仅画面）后退出
    if (selftestSec > 0 && !selftestOut.empty()) {
        UpdateVirtualScreen();
        RECT rc = { g_vx, g_vy, g_vx + g_vw, g_vy + g_vh };
        g_hwnd = nullptr;
        if (!StartRecording(rc, selftestOut, false, false)) return 1;
        Sleep((DWORD)selftestSec * 1000);
        InterlockedExchange(&g_stopFlag, 1);
        if (g_recThread) {
            WaitForSingleObject(g_recThread, 15000);
            CloseHandle(g_recThread);
            g_recThread = nullptr;
        }
        if (g_recErrorFlag) {
            FILE* f = nullptr;
            _wfopen_s(&f, L"recorder_selftest_err.txt", L"wb");
            if (f) { fwrite(g_recError, sizeof(wchar_t), wcslen(g_recError), f); fclose(f); }
            return 1;
        }
        return 0;
    }

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.hIcon = (HICON)LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.lpszClassName = L"WmScreenRecorder";
    RegisterClassExW(&wc);

    const int cw = 482, ch = 208;
    const int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    g_hwnd = CreateWindowExW(WS_EX_TOOLWINDOW, L"WmScreenRecorder", L"3A 屏幕录像",
                             WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
                             (sx - cw) / 2, (sy - ch) / 2 - 60, cw, ch,
                             nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}