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
#include "components.h"
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <gdiplus.h>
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

static std::wstring g_outDir;
static std::wstring g_statusText;   // 状态卡片文案（可含 \n 两行）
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

// 录像专用图标（红色摄像机）：集成进主程序时为资源 ID 2，独立版为 ID 1
#ifdef WM_RECORDER_AS_MODULE
#define REC_ICON_ID 2
#else
#define REC_ICON_ID 1
#endif

static const int IDC_BTN_FULL = 1001, IDC_BTN_REGION = 1002, IDC_BTN_OPEN = 1003;
static const int IDC_STATUS = 1005, IDC_BTN_PAUSE = 1004, IDC_BTN_STOP = 1006;
static const int IDC_CHK_MIC = 1007, IDC_CHK_SYS = 1008, IDC_CHK_KEYS = 1009;
static const int IDM_TRAY_STOP = 2001, IDM_TRAY_OPEN = 2002, IDM_TRAY_EXIT = 2003, IDM_TRAY_PAUSE = 2004;

static bool g_optMic = true, g_optSys = true, g_optKeys = true;   // 复选框状态：使用麦克风 / 使用抓取的声音 / 显示按键

// WASAPI 接口 GUID（手写，避免 MinGW 下 __uuidof 兼容问题）
static const CLSID kClsidMMDeviceEnumerator = { 0xbcde0395, 0xe52f, 0x467c, { 0x8e, 0x3d, 0xc4, 0x57, 0x92, 0x91, 0x69, 0x2e } };
static const IID   kIIDIMMDeviceEnumerator = { 0xa95664d2, 0x9614, 0x4f35, { 0xa7, 0x46, 0xde, 0x8d, 0xb6, 0x36, 0x17, 0xe6 } };
static const IID   kIIDIAudioClient         = { 0x1cb9ad4c, 0xdbfa, 0x4c32, { 0xb1, 0x78, 0xc2, 0xf5, 0x68, 0xa7, 0x03, 0xb2 } };
static const IID   kIIDIAudioCaptureClient  = { 0xc8adbd64, 0xe71e, 0x48a0, { 0xa4, 0xde, 0x18, 0x5c, 0x39, 0x5c, 0xd3, 0x17 } };
static const GUID  kSubFloat                = { 0x00000003, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };
static const GUID  kSubPcm                  = { 0x00000001, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } };

static int g_vx = 0, g_vy = 0, g_vw = 0, g_vh = 0;

static void SetStatus(const std::wstring& s) {
    g_statusText = s;
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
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
        bmi.bmiHeader.biHeight = H;           // 自底向上：Media Foundation RGB32 默认正步长按 bottom-up 解释，配合抓屏方向才不会上下翻转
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
    g_nid.hIcon = (HICON)LoadIconW(g_inst, MAKEINTRESOURCEW(REC_ICON_ID));
    if (!g_nid.hIcon) g_nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    lstrcpynW(g_nid.szTip, L"3A 屏幕录像 · 录制中（F7 暂停 / F8 停止 / Ctrl+Shift+F9 停止）", 128);
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_nid) != FALSE;
}

static void RemoveTrayIcon() {
    if (!g_trayAdded) return;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    g_trayAdded = false;
}

// ---------------------------------------------------------------- 按键显示（录制时在屏幕上显示按下的快捷键，会被录进视频）
static HHOOK g_kbHook = nullptr;
static HWND g_keyHwnd = nullptr;
static bool g_kmCtrl = false, g_kmAlt = false, g_kmShift = false, g_kmWin = false;
static DWORD g_keyHideAt = 0;
static const UINT_PTR kKeyTimer = 1;
static const wchar_t* kKeyClass = L"WmKeyOverlay";

static std::wstring KeyNameOf(DWORD vk) {
    if (vk >= 'A' && vk <= 'Z') return std::wstring(1, (wchar_t)vk);
    if (vk >= '0' && vk <= '9') return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring((int)(vk - VK_F1 + 1));
    if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9) return std::wstring(1, (wchar_t)(L'0' + (vk - VK_NUMPAD0)));
    switch (vk) {
    case VK_SPACE: return L"空格";
    case VK_RETURN: return L"Enter";
    case VK_ESCAPE: return L"Esc";
    case VK_TAB: return L"Tab";
    case VK_BACK: return L"Backspace";
    case VK_DELETE: return L"Delete";
    case VK_INSERT: return L"Insert";
    case VK_HOME: return L"Home";
    case VK_END: return L"End";
    case VK_PRIOR: return L"PgUp";
    case VK_NEXT: return L"PgDn";
    case VK_LEFT: return L"←";
    case VK_UP: return L"↑";
    case VK_RIGHT: return L"→";
    case VK_DOWN: return L"↓";
    case VK_CAPITAL: return L"CapsLock";
    case VK_SNAPSHOT: return L"PrintScreen";
    case VK_OEM_MINUS: return L"-";
    case VK_OEM_PLUS: return L"=";
    case VK_OEM_4: return L"[";
    case VK_OEM_6: return L"]";
    case VK_OEM_5: return L"\\";
    case VK_OEM_1: return L";";
    case VK_OEM_7: return L"'";
    case VK_OEM_COMMA: return L",";
    case VK_OEM_PERIOD: return L".";
    case VK_OEM_2: return L"/";
    case VK_OEM_3: return L"`";
    case VK_MULTIPLY: return L"*";
    case VK_ADD: return L"+";
    case VK_SUBTRACT: return L"-";
    case VK_DIVIDE: return L"/";
    case VK_DECIMAL: return L".";
    }
    return L"";
}

static bool IsModKey(DWORD vk, bool down) {
    switch (vk) {
    case VK_LCONTROL: case VK_RCONTROL: case VK_CONTROL: g_kmCtrl = down; return true;
    case VK_LMENU: case VK_RMENU: case VK_MENU: g_kmAlt = down; return true;
    case VK_LSHIFT: case VK_RSHIFT: case VK_SHIFT: g_kmShift = down; return true;
    case VK_LWIN: case VK_RWIN: g_kmWin = down; return true;
    }
    return false;
}

static std::wstring BuildKeyCombo(const std::wstring& key) {
    std::wstring s;
    auto add = [&](const std::wstring& part) { if (!s.empty()) s += L" + "; s += part; };
    if (g_kmCtrl) add(L"Ctrl");
    if (g_kmAlt) add(L"Alt");
    if (g_kmShift) add(L"Shift");
    if (g_kmWin) add(L"Win");
    if (!key.empty()) add(key);
    return s;
}

static void DrawKeyOverlay(const std::wstring& text) {
    if (!g_keyHwnd || text.empty()) return;
    HDC sdc = GetDC(nullptr);
    HFONT fnt = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                            0, 0, CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
    HGDIOBJ oldf = SelectObject(sdc, fnt);
    SIZE ts = { 0, 0 };
    GetTextExtentPoint32W(sdc, text.c_str(), (int)text.size(), &ts);
    SelectObject(sdc, oldf);
    int w = ts.cx + 46, h = 48;
    if (w < 104) w = 104;
    HDC mdc = CreateCompatibleDC(sdc);
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (bmp && bits && mdc) {
        HGDIOBJ oldb = SelectObject(mdc, bmp);
        {
            Gdiplus::Bitmap gb(w, h, w * 4, PixelFormat32bppPARGB, (BYTE*)bits);
            Gdiplus::Graphics g(&gb);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            g.Clear(Gdiplus::Color(0, 0, 0, 0));
            Gdiplus::GraphicsPath p;
            const float r = 14.0f, d = r * 2.0f;
            p.AddArc(0.0f, 0.0f, d, d, 180.0f, 90.0f);
            p.AddArc((float)w - d, 0.0f, d, d, 270.0f, 90.0f);
            p.AddArc((float)w - d, (float)h - d, d, d, 0.0f, 90.0f);
            p.AddArc(0.0f, (float)h - d, d, d, 90.0f, 90.0f);
            p.CloseFigure();
            Gdiplus::SolidBrush b(Gdiplus::Color(224, 20, 22, 28));
            g.FillPath(&b, &p);
            Gdiplus::Pen edge(Gdiplus::Color(70, 255, 255, 255), 1.2f);
            g.DrawPath(&edge, &p);
            Gdiplus::Font ff(L"Microsoft YaHei UI", 18.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
            Gdiplus::SolidBrush tb(Gdiplus::Color(255, 255, 255, 255));
            Gdiplus::StringFormat sf;
            sf.SetAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
            sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
            Gdiplus::RectF tr(0, 0, (float)w, (float)h);
            g.DrawString(text.c_str(), (int)text.size(), &ff, tr, &sf, &tb);
        }
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        POINT ptDst = { (sw - w) / 2, sh - h - 92 };   // 主屏底部居中（任务栏上方）
        POINT ptSrc = { 0, 0 };
        SIZE sz = { w, h };
        BLENDFUNCTION bf = {};
        bf.BlendOp = AC_SRC_OVER;
        bf.SourceConstantAlpha = 255;
        bf.AlphaFormat = AC_SRC_ALPHA;
        UpdateLayeredWindow(g_keyHwnd, sdc, &ptDst, &sz, mdc, &ptSrc, 0, &bf, ULW_ALPHA);
        SetWindowPos(g_keyHwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SelectObject(mdc, oldb);
    }
    if (bmp) DeleteObject(bmp);
    if (mdc) DeleteDC(mdc);
    if (fnt) DeleteObject(fnt);
    ReleaseDC(nullptr, sdc);
}

static LRESULT CALLBACK KeyOverlayProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_TIMER && wp == kKeyTimer) {
        if ((LONG)(GetTickCount() - g_keyHideAt) >= 0) {
            KillTimer(h, kKeyTimer);
            ShowWindow(h, SW_HIDE);
        }
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

static LRESULT CALLBACK KbProc(int nCode, WPARAM wp, LPARAM lp) {
    if (nCode == HC_ACTION) {
        const KBDLLHOOKSTRUCT* ks = (const KBDLLHOOKSTRUCT*)lp;
        if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
            const bool mod = IsModKey(ks->vkCode, true);
            std::wstring txt = mod ? BuildKeyCombo(L"") : BuildKeyCombo(KeyNameOf(ks->vkCode));
            if (!txt.empty() && g_keyHwnd) {
                DrawKeyOverlay(txt);
                g_keyHideAt = GetTickCount() + 1100;
                SetTimer(g_keyHwnd, kKeyTimer, 100, nullptr);
            }
        } else if (wp == WM_KEYUP || wp == WM_SYSKEYUP) {
            IsModKey(ks->vkCode, false);
        }
    }
    return CallNextHookEx(nullptr, nCode, wp, lp);
}

static void StartKeyOverlay() {
    g_kmCtrl = g_kmAlt = g_kmShift = g_kmWin = false;
    if (!g_keyHwnd) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = KeyOverlayProc;
        wc.hInstance = g_inst;
        wc.lpszClassName = kKeyClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        g_keyHwnd = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TOPMOST,
                                    kKeyClass, L"", WS_POPUP, 0, 0, 10, 10, nullptr, nullptr, g_inst, nullptr);
    }
    if (!g_kbHook) g_kbHook = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, GetModuleHandleW(nullptr), 0);
}

static void StopKeyOverlay() {
    if (g_kbHook) { UnhookWindowsHookEx(g_kbHook); g_kbHook = nullptr; }
    if (g_keyHwnd) {
        KillTimer(g_keyHwnd, kKeyTimer);
        ShowWindow(g_keyHwnd, SW_HIDE);
    }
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
    SetStatus(g_paused ? L"已暂停（F7 继续 · F8 停止）" : L"正在录制…（单击托盘图标或任务栏中的窗口可恢复显示）");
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
        SetStatus(L"正在录制…（单击托盘图标或任务栏中的窗口可恢复显示）");
        ShowWindow(g_hwnd, SW_MINIMIZE);   // 录制时最小化（不再完全隐藏），点托盘图标 / 任务栏按钮即可恢复显示
        AddTrayIcon();
        RegisterHotKey(g_hwnd, kHotkeyPause, 0, VK_F7);
        RegisterHotKey(g_hwnd, kHotkeyStop, 0, VK_F8);
        if (g_optKeys) StartKeyOverlay();   // 勾选「显示按键」时，录制期间在屏幕上显示按下的快捷键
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
    StopKeyOverlay();
    RemoveTrayIcon();
    if (g_hwnd) {
        ShowWindow(g_hwnd, SW_RESTORE);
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
        MessageBoxW(g_hwnd, g_recError, L"3A屏幕录像", MB_OK | MB_ICONWARNING);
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
        ShowWindow(g_hwnd, SW_RESTORE);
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

struct UiRect { int x, y, w, h; };

static const int kClientW = 470, kClientH = 254;
static int g_hoverId = 0, g_pressId = 0;
static bool g_mouseTracking = false;
static bool g_gdiplusOk = false;
static ULONG_PTR g_gdiplusToken = 0;

static UiRect BtnRect(int id) {
    switch (id) {
    case IDC_BTN_FULL:   return { 21, 16, 101, 74 };
    case IDC_BTN_REGION: return { 130, 16, 101, 74 };
    case IDC_BTN_PAUSE:  return { 239, 16, 101, 74 };
    case IDC_BTN_STOP:   return { 348, 16, 101, 74 };
    case IDC_BTN_OPEN:   return { 18, 172, 120, 30 };
    case IDC_CHK_KEYS:   return { 144, 170, 84, 32 };
    case IDC_CHK_MIC:    return { 232, 170, 96, 32 };
    case IDC_CHK_SYS:    return { 332, 170, 122, 32 };
    }
    return { 0, 0, 0, 0 };
}

static bool UiEnabled(int id) {
    const bool rec = g_recording != 0;
    switch (id) {
    case IDC_BTN_FULL:
    case IDC_BTN_REGION:
    case IDC_CHK_MIC:
    case IDC_CHK_SYS:
    case IDC_CHK_KEYS: return !rec;
    case IDC_BTN_PAUSE:
    case IDC_BTN_STOP: return rec;
    case IDC_BTN_OPEN: return true;
    }
    return false;
}

static bool PtInRectUi(const UiRect& r, POINT pt) {
    return pt.x >= r.x && pt.x < r.x + r.w && pt.y >= r.y && pt.y < r.y + r.h;
}

static int HitTestUi(POINT pt) {
    const int ids[] = { IDC_BTN_FULL, IDC_BTN_REGION, IDC_BTN_PAUSE, IDC_BTN_STOP, IDC_BTN_OPEN, IDC_CHK_KEYS, IDC_CHK_MIC, IDC_CHK_SYS };
    for (int id : ids) {
        if (PtInRectUi(BtnRect(id), pt)) return id;
    }
    return 0;
}

static void UpdateButtons() {
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void OpenOutFolder(HWND h) {
    CreateDirRecursive(g_outDir);
    ShellExecuteW(h, L"open", g_outDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---------------------------------------------------------------- 自绘界面（GDI+，圆角卡片 + 矢量图标）
static void AddRoundPath(Gdiplus::GraphicsPath& p, float x, float y, float w, float h, float r) {
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
}
static void FillRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, Gdiplus::Color c) {
    Gdiplus::GraphicsPath p;
    AddRoundPath(p, x, y, w, h, r);
    Gdiplus::SolidBrush b(c);
    g.FillPath(&b, &p);
}
static void StrokeRound(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, Gdiplus::Color c, float width) {
    Gdiplus::GraphicsPath p;
    AddRoundPath(p, x, y, w, h, r);
    Gdiplus::Pen pen(c, width);
    g.DrawPath(&pen, &p);
}

static void PaintUi(HDC hdc, int W, int H) {
    Gdiplus::Graphics g(hdc);
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    g.Clear(Gdiplus::Color(246, 248, 251));

    const Gdiplus::Color cText(32, 38, 48);
    const Gdiplus::Color cSub(122, 132, 148);
    const Gdiplus::Color cAccent(43, 127, 255);
    const Gdiplus::Color cBorder(226, 232, 241);
    const Gdiplus::Color cCard(255, 255, 255);
    const Gdiplus::Color cDisBg(243, 245, 249);
    const Gdiplus::Color cDisBorder(231, 235, 242);
    const Gdiplus::Color cDisFg(178, 185, 196);

    const bool paused = g_paused != 0;

    // ---- 四个主按钮（圆角卡片 + 矢量图标）
    struct MB { int id; const wchar_t* label; int kind; };
    const MB mbs[4] = {
        { IDC_BTN_FULL,   L"录制全屏(F6)", 0 },
        { IDC_BTN_REGION, L"录制区域(F9)", 1 },
        { IDC_BTN_PAUSE,  paused ? L"继续(F7)" : L"暂停(F7)", 2 },
        { IDC_BTN_STOP,   L"停止(F8)", 3 },
    };
    for (const MB& b : mbs) {
        const UiRect r = BtnRect(b.id);
        const bool en = UiEnabled(b.id);
        const bool hov = en && g_hoverId == b.id;
        const bool prs = en && g_pressId == b.id;
        Gdiplus::Color bg = en ? cCard : cDisBg;
        Gdiplus::Color bd = en ? cBorder : cDisBorder;
        if (hov) { bg = Gdiplus::Color(235, 244, 255); bd = Gdiplus::Color(150, 196, 255); }
        if (prs) { bg = Gdiplus::Color(218, 234, 255); bd = Gdiplus::Color(120, 178, 255); }
        FillRound(g, (float)r.x, (float)r.y, (float)r.w, (float)r.h, 14.0f, bg);
        StrokeRound(g, (float)r.x + 0.5f, (float)r.y + 0.5f, (float)r.w - 1.0f, (float)r.h - 1.0f, 14.0f, bd, 1.0f);

        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + 28.0f + (prs ? 1.0f : 0.0f);
        const Gdiplus::Color ic = en ? cText : cDisFg;

        if (b.kind == 0) {          // 显示器 + 红点
            Gdiplus::Pen pen(ic, 2.0f);
            Gdiplus::GraphicsPath mp;
            AddRoundPath(mp, cx - 16.0f, cy - 12.0f, 32.0f, 21.0f, 3.5f);
            g.DrawPath(&pen, &mp);
            g.DrawLine(&pen, cx - 7.0f, cy + 12.0f, cx + 7.0f, cy + 12.0f);
            g.DrawLine(&pen, cx, cy + 9.0f, cx, cy + 12.0f);
            if (en) {
                Gdiplus::SolidBrush rb(Gdiplus::Color(240, 68, 56));
                g.FillEllipse(&rb, cx + 7.0f, cy - 13.0f, 10.0f, 10.0f);
            }
        } else if (b.kind == 1) {   // 虚线选区
            Gdiplus::Pen pen(ic, 2.0f);
            const Gdiplus::REAL dash[2] = { 3.0f, 2.0f };
            pen.SetDashPattern(dash, 2);
            Gdiplus::GraphicsPath rp;
            AddRoundPath(rp, cx - 12.0f, cy - 11.0f, 24.0f, 22.0f, 3.0f);
            g.DrawPath(&pen, &rp);
            if (en) {
                Gdiplus::Pen cp(cAccent, 2.0f);
                g.DrawLine(&cp, cx - 12.0f, cy - 3.0f, cx - 12.0f, cy - 11.0f);
                g.DrawLine(&cp, cx + 12.0f, cy + 3.0f, cx + 12.0f, cy + 11.0f);
            }
        } else if (b.kind == 2) {   // 暂停 / 继续
            if (paused) {
                const Gdiplus::Color pc = en ? Gdiplus::Color(245, 158, 11) : cDisFg;
                Gdiplus::SolidBrush br(pc);
                Gdiplus::PointF pts[3] = { { cx - 6.0f, cy - 11.0f }, { cx - 6.0f, cy + 11.0f }, { cx + 11.0f, cy } };
                g.FillPolygon(&br, pts, 3);
            } else {
                const Gdiplus::Color pc = en ? Gdiplus::Color(245, 158, 11) : cDisFg;
                FillRound(g, cx - 9.0f, cy - 11.0f, 6.0f, 22.0f, 2.5f, pc);
                FillRound(g, cx + 3.0f, cy - 11.0f, 6.0f, 22.0f, 2.5f, pc);
            }
        } else {                    // 停止方块
            const Gdiplus::Color pc = en ? Gdiplus::Color(235, 87, 87) : cDisFg;
            FillRound(g, cx - 9.0f, cy - 9.0f, 18.0f, 18.0f, 4.5f, pc);
        }

        Gdiplus::Font fl(L"Microsoft YaHei UI", 13.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush tb(en ? cText : cDisFg);
        Gdiplus::StringFormat sf;
        sf.SetAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        Gdiplus::RectF lr((float)r.x + 1.0f, (float)(r.y + 45) + (prs ? 1.0f : 0.0f), (float)r.w - 2.0f, 22.0f);
        g.DrawString(b.label, -1, &fl, lr, &sf, &tb);
    }

    // ---- 状态卡片（两行：主文案 + 快捷键提示）
    FillRound(g, 18.0f, 102.0f, 434.0f, 58.0f, 12.0f, cCard);
    StrokeRound(g, 18.5f, 102.5f, 433.0f, 57.0f, 12.0f, cBorder, 1.0f);
    {
        std::wstring line1 = g_statusText, line2;
        const size_t nl = g_statusText.find(L'\n');
        if (nl != std::wstring::npos) {
            line1 = g_statusText.substr(0, nl);
            line2 = g_statusText.substr(nl + 1);
        } else {
            line2 = L"F6 录制全屏 · F9 框选区域 · F7 暂停 · F8 停止";
        }
        Gdiplus::Font f1(L"Microsoft YaHei UI", 12.5f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::Font f2(L"Microsoft YaHei UI", 11.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush br1(cText), br2(cSub);
        Gdiplus::StringFormat sf;
        sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        Gdiplus::RectF r1(32.0f, 108.0f, 406.0f, 21.0f);
        Gdiplus::RectF r2(32.0f, 132.0f, 406.0f, 19.0f);
        g.DrawString(line1.c_str(), (int)line1.size(), &f1, r1, &sf, &br1);
        g.DrawString(line2.c_str(), (int)line2.size(), &f2, r2, &sf, &br2);
    }

    // ---- 输出文件夹按钮
    {
        const UiRect r = BtnRect(IDC_BTN_OPEN);
        const bool hov = g_hoverId == IDC_BTN_OPEN;
        const bool prs = g_pressId == IDC_BTN_OPEN;
        Gdiplus::Color bg(236, 241, 248);
        if (hov) bg = Gdiplus::Color(226, 238, 255);
        if (prs) bg = Gdiplus::Color(214, 230, 255);
        FillRound(g, (float)r.x, (float)r.y, (float)r.w, (float)r.h, 15.0f, bg);
        const float fx = (float)r.x + 14.0f, fy = (float)r.y + 7.0f;
        Gdiplus::SolidBrush fb(cAccent);
        Gdiplus::PointF pf[6] = {
            { fx, fy + 4.0f }, { fx + 7.0f, fy + 4.0f }, { fx + 9.0f, fy + 2.0f },
            { fx + 19.0f, fy + 2.0f }, { fx + 19.0f, fy + 16.0f }, { fx, fy + 16.0f }
        };
        g.FillPolygon(&fb, pf, 6);
        Gdiplus::Font fl(L"Microsoft YaHei UI", 12.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush tb(cText);
        Gdiplus::StringFormat sf;
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        Gdiplus::RectF tr((float)r.x + 40.0f, (float)r.y, (float)r.w - 42.0f, (float)r.h);
        g.DrawString(L"输出文件夹", -1, &fl, tr, &sf, &tb);
    }

    // ---- 音频复选框
    auto drawChk = [&](int id, const wchar_t* label, bool on) {
        const UiRect r = BtnRect(id);
        const bool en = UiEnabled(id);
        const bool hov = en && g_hoverId == id;
        const float bx = (float)r.x + 2.0f;
        const float by = r.y + (r.h - 18) / 2.0f;
        if (on) {
            FillRound(g, bx, by, 18.0f, 18.0f, 5.0f, en ? cAccent : Gdiplus::Color(186, 193, 204));
            Gdiplus::Pen wp(Gdiplus::Color(255, 255, 255), 2.2f);
            wp.SetLineJoin(Gdiplus::LineJoinRound);
            Gdiplus::PointF cp[3] = { { bx + 4.5f, by + 9.0f }, { bx + 8.0f, by + 12.5f }, { bx + 13.5f, by + 5.5f } };
            g.DrawLines(&wp, cp, 3);
        } else {
            FillRound(g, bx, by, 18.0f, 18.0f, 5.0f, hov ? Gdiplus::Color(235, 244, 255) : Gdiplus::Color(255, 255, 255));
            StrokeRound(g, bx + 0.5f, by + 0.5f, 17.0f, 17.0f, 5.0f, en ? Gdiplus::Color(190, 198, 210) : cDisBorder, 1.5f);
        }
        Gdiplus::Font fl(L"Microsoft YaHei UI", 12.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
        Gdiplus::SolidBrush tb(en ? cText : cDisFg);
        Gdiplus::StringFormat sf;
        sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
        sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
        Gdiplus::RectF tr((float)r.x + 24.0f, (float)r.y, (float)r.w - 24.0f, (float)r.h);
        g.DrawString(label, -1, &fl, tr, &sf, &tb);
    };
    drawChk(IDC_CHK_KEYS, L"显示按键", g_optKeys);
    drawChk(IDC_CHK_MIC, L"使用麦克风", g_optMic);
    drawChk(IDC_CHK_SYS, L"使用抓取的声音", g_optSys);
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

static void DoUiAction(HWND h, int id) {
    if (id == IDC_BTN_FULL) RecordFullScreen();
    else if (id == IDC_BTN_REGION) PickRegionAndRecord();
    else if (id == IDC_BTN_PAUSE) { TogglePause(); UpdateButtons(); }
    else if (id == IDC_BTN_STOP) StopRecordingAndWait();
    else if (id == IDC_CHK_KEYS) { g_optKeys = !g_optKeys; UpdateButtons(); }
    else if (id == IDC_CHK_MIC) { g_optMic = !g_optMic; UpdateButtons(); }
    else if (id == IDC_CHK_SYS) { g_optSys = !g_optSys; UpdateButtons(); }
    else if (id == IDC_BTN_OPEN) OpenOutFolder(h);
    else if (id == IDM_TRAY_STOP) StopRecordingAndWait();
    else if (id == IDM_TRAY_PAUSE) { TogglePause(); UpdateButtons(); }
    else if (id == IDM_TRAY_OPEN) OpenOutFolder(h);
    else if (id == IDM_TRAY_EXIT) {
        if (g_recording || g_recThread) StopRecordingAndWait();
        DestroyWindow(h);
    }
}

static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        SetStatus(L"保存到：" + g_outDir + L"\nF6 录制全屏 · F9 框选区域 · F7 暂停 · F8 停止");
        components::AttachToolShortcutButton(h, 2, false, 18, true, 12, 168, 28);
        return 0;
    case WM_SIZE:
        components::LayoutToolShortcutButton(h);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        const int W = rc.right, H = rc.bottom;
        if (W > 0 && H > 0) {
            HDC mem = CreateCompatibleDC(dc);
            HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
            if (mem && bmp) {
                HGDIOBJ old = SelectObject(mem, bmp);
                PaintUi(mem, W, H);
                BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old);
            }
            if (bmp) DeleteObject(bmp);
            if (mem) DeleteDC(mem);
        }
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const int id = HitTestUi(pt);
        const int hov = (id && UiEnabled(id)) ? id : 0;
        if (hov != g_hoverId) {
            g_hoverId = hov;
            InvalidateRect(h, nullptr, FALSE);
        }
        SetCursor(LoadCursorW(nullptr, hov ? IDC_HAND : IDC_ARROW));
        if (!g_mouseTracking) {
            TRACKMOUSEEVENT tme = {};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            g_mouseTracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_mouseTracking = false;
        if (g_hoverId) { g_hoverId = 0; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(h);
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const int id = HitTestUi(pt);
        g_pressId = (id && UiEnabled(id)) ? id : 0;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        const int id = HitTestUi(pt);
        const int press = g_pressId;
        g_pressId = 0;
        InvalidateRect(h, nullptr, FALSE);
        if (press && press == id && UiEnabled(press)) DoUiAction(h, press);
        return 0;
    }
    case WM_COMMAND: {
        DoUiAction(h, LOWORD(wp));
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
        if (lp == WM_LBUTTONUP || lp == WM_LBUTTONDBLCLK) {
            // 不管是否正在录制：单击托盘图标恢复显示窗口
            ShowWindow(h, SW_RESTORE);
            ShowWindow(h, SW_SHOW);
            SetForegroundWindow(h);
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
    wc.hbrBackground = nullptr;
    wc.hIcon = (HICON)LoadIconW(inst, MAKEINTRESOURCEW(REC_ICON_ID));
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    wc.hIconSm = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(REC_ICON_ID), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!wc.hIconSm) wc.hIconSm = wc.hIcon;
    wc.lpszClassName = L"WmScreenRecorder";
    RegisterClassExW(&wc);

    Gdiplus::GdiplusStartupInput gi;
    if (Gdiplus::GdiplusStartup(&g_gdiplusToken, &gi, nullptr) == Gdiplus::Ok) g_gdiplusOk = true;

    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT wr = { 0, 0, kClientW, kClientH };
    AdjustWindowRectEx(&wr, style, FALSE, 0);
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    const int sx = GetSystemMetrics(SM_CXSCREEN), sy = GetSystemMetrics(SM_CYSCREEN);
    g_hwnd = CreateWindowExW(0, L"WmScreenRecorder", L"3A屏幕录像",
                             style, (sx - ww) / 2, (sy - wh) / 2 - 60, ww, wh,
                             nullptr, nullptr, inst, nullptr);
    if (!g_hwnd) return 1;
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_gdiplusOk) Gdiplus::GdiplusShutdown(g_gdiplusToken);
    return 0;
}