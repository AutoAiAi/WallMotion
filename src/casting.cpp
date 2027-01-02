// casting.cpp —— 3A播控台：媒体播控台（本机预览 + 投屏端播出）
// 发送端可选「文件投屏（拖入图片 / 视频 / PPT 等，只投文件内容）/ 整个屏幕 / 指定窗口 / 自定义区域」，
// 通过 TCP 发送 JPEG 帧；接收端使用独立全屏窗口，只显示收到的投屏内容（黑底等比缩放），
// 不显示发送端桌面、任务栏或控制界面，Esc 退出。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <windowsx.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <oleauto.h>
#include <wincodec.h>
#include <gdiplus.h>

#include "casting.h"
#include "components.h"
#include "config.h"
#include "video.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cwctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <tuple>
#include <vector>
#include <zlib.h>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#ifndef IF_TYPE_SOFTWARE_LOOPBACK
#define IF_TYPE_SOFTWARE_LOOPBACK 24
#endif

namespace Gp = Gdiplus;
typedef Gp::RectF RectF;

namespace casting {
namespace {

constexpr uint32_t kMagic = 0x31435357u; // "WSC1"
constexpr int kDefaultPort = 45990;
constexpr int kListenPortMax = 65535;

struct FrameHeader {
    uint32_t magic;
    uint32_t w;
    uint32_t h;
    uint32_t size;
};

// ---------------------------------------------------------------- 基础工具

std::wstring Fmt(const wchar_t* fmt, ...) {
    wchar_t buf[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _countof(buf), _TRUNCATE, fmt, ap);
    va_end(ap);
    return buf;
}

const wchar_t* LStr(const wchar_t* zh, const wchar_t* en) {
    return UiIsEN() ? en : zh;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == L' ' || s[a] == L'\t' || s[a] == L'\r' || s[a] == L'\n')) ++a;
    while (b > a && (s[b - 1] == L' ' || s[b - 1] == L'\t' || s[b - 1] == L'\r' || s[b - 1] == L'\n')) --b;
    return s.substr(a, b - a);
}

std::wstring GetEditText(HWND h) {
    if (!h) return L"";
    const int n = GetWindowTextLengthW(h);
    if (n <= 0) return L"";
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(h, &s[0], n + 1);
    s.resize((size_t)n);
    return Trim(s);
}

int ParsePort(const std::wstring& s, int fallback) {
    if (s.empty()) return fallback;
    wchar_t* end = nullptr;
    long v = wcstol(s.c_str(), &end, 10);
    if (!end || *end != 0 || v <= 0 || v > kListenPortMax) return 0;
    return (int)v;
}

std::wstring SelfExePath() {
    wchar_t buf[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    return buf;
}

bool EnsureWinsock() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        WSADATA wsa = {};
        ok = (WSAStartup(MAKEWORD(2, 2), &wsa) == 0);
    });
    return ok;
}

bool EnsureGdiplus() {
    static std::once_flag once;
    static bool ok = false;
    std::call_once(once, []() {
        Gdiplus::GdiplusStartupInput si;
        ULONG_PTR tok = 0;
        ok = (Gdiplus::GdiplusStartup(&tok, &si, nullptr) == Gdiplus::Ok);
    });
    return ok;
}

bool IsVirtualNetAdapter(const wchar_t* desc) {
    if (!desc || !desc[0]) return false;
    std::wstring d(desc);
    for (auto& c : d) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    static const wchar_t* kKeys[] = {
        L"vmware", L"hyper-v", L"vethernet", L"virtualbox", L"virtual Ethernet", L"virtual wifi",
        L"wi-fi direct", L"microsoft wi-fi", L"bluetooth", L"loopback", L"tap-windows", L"wintun",
        L"wireguard", L"zerotier", L"tailscale", L"vpn", L"teredo", L"isatap", L"wan miniport",
        L"npcap", L"kernel debug", L"clash", L"mihomo", L"sing-box", L"meta ", L"tunnel"
    };
    for (auto k : kKeys) if (d.find(k) != std::wstring::npos) return true;
    return false;
}

std::wstring LocalIPv4() {
    std::wstring fallback;      // 物理网卡（含网线直连 169.254.x.x）
    std::wstring anyFallback;   // 实在没有物理网卡时的兜底
    ULONG len = 16000;
    std::vector<BYTE> buf(len);
    IP_ADAPTER_ADDRESSES* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG r = GetAdaptersAddresses(AF_INET,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr, addrs, &len);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(len);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr, addrs, &len);
    }
    auto addrToW = [](const in_addr& a) -> std::wstring {
        char tmp[64] = {};
        if (!inet_ntop(AF_INET, &a, tmp, sizeof(tmp))) return L"";
        wchar_t wtmp[64] = {};
        MultiByteToWideChar(CP_ACP, 0, tmp, -1, wtmp, 64);
        return wtmp;
    };
    if (r == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES* a = addrs; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            const bool virt = IsVirtualNetAdapter(a->Description);
            for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                const sockaddr_in* sin = (const sockaddr_in*)u->Address.lpSockaddr;
                std::wstring ip = addrToW(sin->sin_addr);
                if (ip.empty() || ip.rfind(L"127.", 0) == 0) continue;
                if (virt) { if (anyFallback.empty()) anyFallback = ip; continue; }
                if (ip.rfind(L"192.168.", 0) == 0 || ip.rfind(L"10.", 0) == 0 ||
                    ip.rfind(L"172.", 0) == 0) return ip;
                // 网线直连两台电脑（无路由器/DHCP）时 Windows 会分配 169.254.x.x 链路本地地址
                if (ip.rfind(L"169.254.", 0) == 0) { if (fallback.empty()) fallback = ip; continue; }
                if (fallback.empty()) fallback = ip;
            }
        }
    }
    if (anyFallback.empty()) anyFallback = fallback;
    if (!fallback.empty()) return fallback;
    if (!anyFallback.empty()) return anyFallback;
    char host[256] = {};
    if (gethostname(host, sizeof(host)) == 0) {
        addrinfo hints = {};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo* res = nullptr;
        if (getaddrinfo(host, nullptr, &hints, &res) == 0) {
            for (addrinfo* ai = res; ai; ai = ai->ai_next) {
                if (!ai->ai_addr || ai->ai_addr->sa_family != AF_INET) continue;
                const sockaddr_in* sin = (const sockaddr_in*)ai->ai_addr;
                std::wstring ip = addrToW(sin->sin_addr);
                if (!ip.empty() && ip.rfind(L"127.", 0) != 0) { fallback = ip; break; }
            }
            if (res) freeaddrinfo(res);
        }
    }
    return fallback.empty() ? L"127.0.0.1" : fallback;
}

void CopyTextToClipboard(HWND owner, const std::wstring& text) {
    if (!OpenClipboard(owner)) return;
    EmptyClipboard();
    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hg) {
        void* p = GlobalLock(hg);
        if (p) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hg);
            SetClipboardData(CF_UNICODETEXT, hg);
        } else {
            GlobalFree(hg);
        }
    }
    CloseClipboard();
}

// ---------------------------------------------------------------- 屏幕 / 窗口抓取

struct CapturedFrame {
    int w = 0;
    int h = 0;
    std::vector<BYTE> bgra;
};

struct Dib {
    HDC dc = nullptr;
    HBITMAP hbm = nullptr;
    HGDIOBJ old = nullptr;
    BYTE* bits = nullptr;
    int w = 0;
    int h = 0;
    ~Dib() {
        if (dc && old) SelectObject(dc, old);
        if (hbm) DeleteObject(hbm);
        if (dc) DeleteDC(dc);
    }
};

bool CreateDib(int w, int h, Dib& d) {
    if (w <= 0 || h <= 0 || w > 10000 || h > 10000) return false;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC sdc = GetDC(nullptr);
    d.hbm = CreateDIBSection(sdc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    d.dc = CreateCompatibleDC(sdc);
    ReleaseDC(nullptr, sdc);
    if (!d.hbm || !d.dc || !bits) return false;
    d.old = SelectObject(d.dc, d.hbm);
    d.bits = (BYTE*)bits;
    d.w = w;
    d.h = h;
    memset(d.bits, 0, (size_t)w * h * 4);
    return true;
}

bool CaptureScreenRect(const RECT& rc, CapturedFrame& out) {
    const int w = rc.right - rc.left;
    const int h = rc.bottom - rc.top;
    if (w < 8 || h < 8) return false;
    Dib d;
    if (!CreateDib(w, h, d)) return false;
    HDC sdc = GetDC(nullptr);
    BOOL ok = BitBlt(d.dc, 0, 0, w, h, sdc, rc.left, rc.top, SRCCOPY | CAPTUREBLT);
    ReleaseDC(nullptr, sdc);
    if (!ok) return false;
    out.w = w;
    out.h = h;
    out.bgra.assign(d.bits, d.bits + (size_t)w * h * 4);
    return true;
}

bool PixelsMostlyBlank(const BYTE* bgra, int w, int h) {
    if (!bgra || w <= 0 || h <= 0) return true;
    int lit = 0, total = 0;
    for (int gy = 0; gy < 8; ++gy) {
        int y = (int)((long long)h * (gy + 1) / 9);
        for (int gx = 0; gx < 12; ++gx) {
            int x = (int)((long long)w * (gx + 1) / 13);
            const BYTE* p = bgra + ((size_t)y * w + x) * 4;
            if ((int)p[0] + p[1] + p[2] > 18) ++lit;
            ++total;
        }
    }
    return lit <= std::max(1, total / 60);
}

// 抓取指定窗口的客户区内容（不包含标题栏和边框）：优先 PrintWindow 离屏抓取，失败时退回屏幕区域抓取
bool CaptureWindowClient(HWND hw, CapturedFrame& out, std::wstring& note) {
    if (!hw || !IsWindow(hw)) {
        note = LStr(L"所选窗口已关闭，请在发送端重新选择窗口", L"Selected window was closed; choose another one");
        return false;
    }
    if (IsIconic(hw)) {
        note = LStr(L"所选窗口已最小化，请先恢复窗口", L"Selected window is minimized; restore it first");
        return false;
    }
    RECT wr = {};
    if (!GetWindowRect(hw, &wr)) return false;
    const int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
    if (ww < 32 || wh < 32 || ww > 10000 || wh > 10000) return false;
    RECT cr = {};
    if (!GetClientRect(hw, &cr)) return false;
    const int cw = cr.right - cr.left, ch = cr.bottom - cr.top;
    if (cw < 24 || ch < 24) return false;
    POINT pt = {0, 0};
    ClientToScreen(hw, &pt);
    const int ox = pt.x - wr.left, oy = pt.y - wr.top;

    Dib d;
    if (CreateDib(ww, wh, d)) {
        BOOL ok = PrintWindow(hw, d.dc, PW_RENDERFULLCONTENT);
        if (ok && ox >= 0 && oy >= 0 && ox + cw <= ww && oy + ch <= wh) {
            CapturedFrame tmp;
            tmp.w = cw;
            tmp.h = ch;
            tmp.bgra.resize((size_t)cw * ch * 4);
            for (int y = 0; y < ch; ++y) {
                memcpy(tmp.bgra.data() + (size_t)y * cw * 4,
                       d.bits + ((size_t)(oy + y) * ww + ox) * 4, (size_t)cw * 4);
            }
            if (!PixelsMostlyBlank(tmp.bgra.data(), cw, ch)) {
                out = std::move(tmp);
                return true;
            }
        }
    }
    RECT src = {pt.x, pt.y, pt.x + cw, pt.y + ch};
    return CaptureScreenRect(src, out);
}

bool GrabSource(int sourceType, HWND srcHwnd, const RECT& region, CapturedFrame& out, std::wstring& note) {
    if (sourceType == 0) {
        const int sw = GetSystemMetrics(SM_CXSCREEN);
        const int sh = GetSystemMetrics(SM_CYSCREEN);
        RECT rc = {0, 0, sw, sh};
        if (!CaptureScreenRect(rc, out)) {
            note = LStr(L"抓取屏幕失败", L"Failed to capture the screen");
            return false;
        }
        return true;
    }
    if (sourceType == 2) {
        if (region.right - region.left < 8 || region.bottom - region.top < 8) {
            note = LStr(L"请先框选投屏区域", L"Select a capture region first");
            return false;
        }
        if (!CaptureScreenRect(region, out)) {
            note = LStr(L"抓取选区失败", L"Failed to capture the selected region");
            return false;
        }
        return true;
    }
    return CaptureWindowClient(srcHwnd, out, note);
}

// ---------------------------------------------------------------- JPEG 编解码（GDI+）

bool GetJpegClsid(CLSID& clsid) {
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) return false;
    std::vector<BYTE> buf(size);
    Gdiplus::ImageCodecInfo* info = (Gdiplus::ImageCodecInfo*)buf.data();
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (info[i].MimeType && wcscmp(info[i].MimeType, L"image/jpeg") == 0) {
            clsid = info[i].Clsid;
            return true;
        }
    }
    return false;
}

bool EncodeJpegScaled(const CapturedFrame& f, int quality, int& outW, int& outH, std::vector<BYTE>& out) {
    if (!EnsureGdiplus() || f.w <= 0 || f.h <= 0 || f.bgra.empty()) return false;
    static CLSID jpegClsid = {};
    static bool haveClsid = false;
    static std::once_flag clsidOnce;
    std::call_once(clsidOnce, []() { haveClsid = GetJpegClsid(jpegClsid); });
    if (!haveClsid) return false;

    const int maxW = 1920, maxH = 1200;
    double scale = 1.0;
    if (f.w > maxW) scale = std::min(scale, (double)maxW / f.w);
    if (f.h > maxH) scale = std::min(scale, (double)maxH / f.h);
    int nw = std::max(1, (int)(f.w * scale + 0.5));
    int nh = std::max(1, (int)(f.h * scale + 0.5));

    Gdiplus::Bitmap src(f.w, f.h, f.w * 4, PixelFormat32bppRGB,
                        const_cast<BYTE*>(f.bgra.data()));
    if (src.GetLastStatus() != Gdiplus::Ok) return false;
    Gdiplus::Bitmap* use = &src;
    std::unique_ptr<Gdiplus::Bitmap> scaled;
    if (nw != f.w || nh != f.h) {
        scaled.reset(new Gdiplus::Bitmap(nw, nh, PixelFormat32bppRGB));
        if (scaled->GetLastStatus() != Gdiplus::Ok) return false;
        Gdiplus::Graphics g(scaled.get());
        g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
        g.DrawImage(&src, 0, 0, nw, nh);
        use = scaled.get();
    }
    outW = use->GetWidth();
    outH = use->GetHeight();

    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &stream)) || !stream) return false;
    Gdiplus::EncoderParameters ep = {};
    ep.Count = 1;
    ep.Parameter[0].Guid = Gdiplus::EncoderQuality;
    ep.Parameter[0].Type = Gdiplus::EncoderParameterValueTypeLong;
    ep.Parameter[0].NumberOfValues = 1;
    ULONG q = (ULONG)std::max(10, std::min(95, quality));
    ep.Parameter[0].Value = &q;
    bool ok = (use->Save(stream, &jpegClsid, &ep) == Gdiplus::Ok);
    if (ok) {
        STATSTG st = {};
        HGLOBAL hg = nullptr;
        if (SUCCEEDED(stream->Stat(&st, STATFLAG_NONAME)) && st.cbSize.QuadPart > 0 &&
            SUCCEEDED(GetHGlobalFromStream(stream, &hg)) && hg) {
            const size_t sz = (size_t)st.cbSize.QuadPart;
            void* p = GlobalLock(hg);
            if (p) {
                out.assign((const BYTE*)p, (const BYTE*)p + sz);
                GlobalUnlock(hg);
            } else {
                ok = false;
            }
        } else {
            ok = false;
        }
    }
    stream->Release();
    return ok && !out.empty();
}

bool DecodeJpeg(const std::vector<BYTE>& jpg, int& w, int& h, std::vector<BYTE>& out) {
    if (!EnsureGdiplus() || jpg.empty()) return false;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, jpg.size());
    if (!mem) return false;
    void* mp = GlobalLock(mem);
    if (!mp) { GlobalFree(mem); return false; }
    memcpy(mp, jpg.data(), jpg.size());
    GlobalUnlock(mem);
    IStream* stream = nullptr;
    if (FAILED(CreateStreamOnHGlobal(mem, TRUE, &stream)) || !stream) {
        GlobalFree(mem);
        return false;
    }
    bool ok = false;
    {
        Gdiplus::Bitmap src(stream, FALSE);
        if (src.GetLastStatus() == Gdiplus::Ok) {
            const int iw = (int)src.GetWidth(), ih = (int)src.GetHeight();
            if (iw > 0 && ih > 0 && iw <= 10000 && ih <= 10000) {
                Gdiplus::Bitmap dst(iw, ih, PixelFormat32bppRGB);
                if (dst.GetLastStatus() == Gdiplus::Ok) {
                    Gdiplus::Graphics g(&dst);
                    g.SetCompositingMode(Gdiplus::CompositingModeSourceCopy);
                    g.DrawImage(&src, 0, 0, iw, ih);
                    Gdiplus::Rect rc(0, 0, iw, ih);
                    Gdiplus::BitmapData bd = {};
                    if (dst.LockBits(&rc, Gdiplus::ImageLockModeRead, PixelFormat32bppRGB, &bd) == Gdiplus::Ok) {
                        out.resize((size_t)iw * ih * 4);
                        for (int y = 0; y < ih; ++y) {
                            memcpy(out.data() + (size_t)y * iw * 4,
                                   (const BYTE*)bd.Scan0 + (size_t)y * bd.Stride, (size_t)iw * 4);
                        }
                        dst.UnlockBits(&bd);
                        w = iw;
                        h = ih;
                        ok = true;
                    }
                }
            }
        }
    }
    stream->Release();
    return ok;
}

// ---------------------------------------------------------------- 文件投屏（只显示拖入软件的文件）
// 支持图片（WIC 解码）、视频（Media Foundation / VideoPlayer）、PPT / PPTX（PowerPoint / WPS COM 导出幻灯片），
// 其它文档尝试系统缩略图首屏预览。发送端把当前文件/幻灯片合成到 1280×720 深色画布后编码发送，
// 接收端仍然只接收 JPEG 帧，不会看到发送端桌面或其它窗口。

enum FileKind { FK_IMAGE = 0, FK_VIDEO = 1, FK_PPT = 2, FK_OTHER = 3, FK_PDF = 4, FK_WINDOW = 5 };
inline bool IsSlideDocKind(FileKind k) { return k == FK_PPT || k == FK_PDF; }

// 播控素材属性（对应右侧属性面板，同时作用于本机预演与外发画面）
struct CastStyle {
    int keepAspect = 1;     // 1 保持比例（完整显示），0 拉伸铺满
    int opacity = 100;      // 0..100
    int rotation = 0;       // 0 / 90 / 180 / 270
    int speedPct = 100;     // 25..200（视频播放倍速）
    int posX = 0, posY = 0; // 相对 1280×720 画布中心的偏移像素
    int scalePct = 100;     // 10..300 画面缩放
    int volume = 100;       // 0..100
    int playFromStart = 1;  // 切换素材时从头播放
    int loopOnce = 0;       // 0 循环播放 / 1 单次播放
    int endAutoNext = 0;    // 0 播完停留 / 1 自动下一条
    int trimEnabled = 0;    // 启用时间裁剪（视频从 0 播到 trimEndPct%）
    int trimEndPct = 100;   // 10..100
    int blendMode = 0;      // 0 正常 / 1 叠加增亮
    int useAlpha = 1;       // 启用素材透明通道
    int mirror = 0;         // 水平镜像
    int fitCover = 0;       // 0 适应(contain) / 1 铺满(cover)
    int showTimecode = 0;   // 画面叠加时间码
    int border = 0;         // 画面边框
    int colorBoost = 0;     // 0 标准 / 1 增亮 / 2 鲜艳
    int rgbCorrect = 0;     // RGB 校色
    bool operator==(const CastStyle& o) const {
        return keepAspect == o.keepAspect && opacity == o.opacity &&
               rotation == o.rotation && speedPct == o.speedPct &&
               posX == o.posX && posY == o.posY && scalePct == o.scalePct &&
               volume == o.volume && playFromStart == o.playFromStart &&
               loopOnce == o.loopOnce && endAutoNext == o.endAutoNext &&
               trimEnabled == o.trimEnabled && trimEndPct == o.trimEndPct &&
               blendMode == o.blendMode && useAlpha == o.useAlpha &&
               mirror == o.mirror && fitCover == o.fitCover &&
               showTimecode == o.showTimecode && border == o.border &&
               colorBoost == o.colorBoost && rgbCorrect == o.rgbCorrect;
    }
    bool operator!=(const CastStyle& o) const { return !(*this == o); }
};

struct CastFile {
    uint64_t id = 0;
    uint64_t rev = 1;
    std::wstring path;
    std::wstring name;
    FileKind kind = FK_OTHER;
    int state = 0;                 // 0 准备中 / 1 就绪 / 2 失败
    int previewOnly = 0;           // 1 = 系统缩略图首屏预览（非完整分页）
    std::wstring status;           // 就绪说明（页数 / 首屏预览）
    std::wstring error;
    std::vector<std::wstring> slides;   // 实际用于渲染的图片路径（PPT 每页一张 PNG）
    CastStyle style;
    int lastSlide = 0;                  // “切换时从头开始播放”关闭时恢复上次页码
    HWND srcHwnd = nullptr;             // FK_WINDOW：被投屏的真实窗口句柄
};

struct FileCastStore {
    std::mutex mu;
    std::vector<CastFile> files;
    uint64_t nextId = 1;
    uint64_t rev = 0;
};

std::shared_ptr<FileCastStore> g_castFileStore = std::make_shared<FileCastStore>();
HWND g_hwnd = nullptr;
const UINT kMsgFilePrepDone = WM_APP + 88;

constexpr int kFileCanvasW = 1280;
constexpr int kFileCanvasH = 720;
std::atomic<bool> g_progPaused{false};   // 播控台本地预览/节目暂停

std::wstring LowerStr(std::wstring s) {
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return s;
}

std::wstring FileExtOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    const size_t dot = path.find_last_of(L'.');
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return L"";
    return LowerStr(path.substr(dot));
}

std::wstring FileNameOf(const std::wstring& path) {
    const size_t slash = path.find_last_of(L"\\/");
    return (slash == std::wstring::npos) ? path : path.substr(slash + 1);
}

FileKind KindOfFile(const std::wstring& path) {
    const std::wstring e = FileExtOf(path);
    if (e == L".png" || e == L".jpg" || e == L".jpeg" || e == L".jfif" || e == L".bmp" || e == L".gif" ||
        e == L".tif" || e == L".tiff" || e == L".webp" || e == L".ico" || e == L".heic" || e == L".avif")
        return FK_IMAGE;
    if (e == L".mp4" || e == L".mov" || e == L".m4v" || e == L".avi" || e == L".wmv" ||
        e == L".mkv" || e == L".webm" || e == L".mpg" || e == L".mpeg" || e == L".ts" || e == L".mts" || e == L".3gp")
        return FK_VIDEO;
    if (e == L".ppt" || e == L".pptx" || e == L".pps" || e == L".ppsx" || e == L".pptm" || e == L".ppsm" || e == L".dps")
        return FK_PPT;
    if (e == L".pdf") return FK_PDF;
    return FK_OTHER;
}

int FileTotalSlides(const CastFile& f) {
    if (IsSlideDocKind(f.kind) && f.state == 1 && !f.slides.empty()) return (int)f.slides.size();
    return 1;
}

bool EnsureDirTree(const std::wstring& dir) {
    if (dir.empty()) return false;
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if ((dir[i] == L'\\' || dir[i] == L'/') && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    DWORD attr = GetFileAttributesW(dir.c_str());
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring FileCacheRoot() {
    wchar_t tmp[MAX_PATH] = {};
    DWORD n = GetTempPathW(MAX_PATH, tmp);
    std::wstring root = (n > 0 ? std::wstring(tmp) : L".\\") + L"3A_WallMotion_Cast";
    EnsureDirTree(root);
    return root;
}

void ClearDirFiles(const std::wstring& dir) {
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        std::wstring p = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            ClearDirFiles(p);
            RemoveDirectoryW(p.c_str());
        } else {
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            DeleteFileW(p.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void RemoveDirTree(const std::wstring& dir) {
    ClearDirFiles(dir);
    RemoveDirectoryW(dir.c_str());
}

// ---- WIC 图片解码 + PNG 编码

bool GetEncoderClsidByMime(const wchar_t* mime, CLSID& clsid) {
    UINT num = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&num, &size) != Gdiplus::Ok || size == 0) return false;
    std::vector<BYTE> buf(size);
    Gdiplus::ImageCodecInfo* info = (Gdiplus::ImageCodecInfo*)buf.data();
    if (Gdiplus::GetImageEncoders(num, size, info) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (info[i].MimeType && wcscmp(info[i].MimeType, mime) == 0) {
            clsid = info[i].Clsid;
            return true;
        }
    }
    return false;
}

bool SaveBgraPng(const std::vector<BYTE>& bgra, int w, int h, const std::wstring& outPath) {
    if (!EnsureGdiplus() || w <= 0 || h <= 0 || bgra.size() < (size_t)w * h * 4) return false;
    CLSID png = {};
    if (!GetEncoderClsidByMime(L"image/png", png)) return false;
    Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppRGB, const_cast<BYTE*>(bgra.data()));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
    return bmp.Save(outPath.c_str(), &png, nullptr) == Gdiplus::Ok;
}

bool LoadImageFitWIC(const std::wstring& path, int maxW, int maxH,
                     std::vector<BYTE>& out, int& outW, int& outH) {
    out.clear();
    outW = outH = 0;
    if (path.empty() || maxW < 1 || maxH < 1) return false;
    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&fac))) || !fac) return false;
    IWICBitmapDecoder* dec = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv = nullptr;
    IWICBitmapScaler* scaler = nullptr;
    bool ok = false;
    if (SUCCEEDED(fac->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &dec)) && dec &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && frame &&
        SUCCEEDED(fac->CreateFormatConverter(&conv)) && conv &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0f,
                                   WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w > 0 && h > 0) {
            const UINT kw = (UINT)maxW, kh = (UINT)maxH;
            IWICBitmapSource* src = conv;
            if (w > kw || h > kh) {
                UINT tw = w, th = h;
                if ((unsigned long long)w * kh > (unsigned long long)h * kw) {
                    tw = kw;
                    th = (UINT)((unsigned long long)h * kw / w);
                } else {
                    th = kh;
                    tw = (UINT)((unsigned long long)w * kh / h);
                }
                if (tw < 1) tw = 1;
                if (th < 1) th = 1;
                if (SUCCEEDED(fac->CreateBitmapScaler(&scaler)) && scaler &&
                    SUCCEEDED(scaler->Initialize(conv, tw, th, WICBitmapInterpolationModeCubic))) {
                    src = scaler;
                    w = tw;
                    h = th;
                }
            }
            out.resize((size_t)w * h * 4);
            if (SUCCEEDED(src->CopyPixels(nullptr, w * 4, (UINT)out.size(), out.data()))) {
                outW = (int)w;
                outH = (int)h;
                ok = true;
            }
        }
    }
    if (scaler) scaler->Release();
    if (conv) conv->Release();
    if (frame) frame->Release();
    if (dec) dec->Release();
    fac->Release();
    if (!ok) out.clear();
    return ok;
}

// ---- 深色画布合成（只包含文件内容，不抓桌面）

bool ComposeFileFrame(const BYTE* content, int cw, int ch, CapturedFrame& out, const CastStyle& st);

// 按属性（比例/旋转/透明度）把一帧内容绘制到 stage；返回旋转后实际占用的包围框
bool DrawStyledContent(Gp::Graphics& g, const BYTE* data, int cw, int ch, const RectF& stage,
                       const CastStyle& st, RectF* outBox) {
    if (outBox) *outBox = RectF(stage.X, stage.Y, 0.0f, 0.0f);
    if (!data || cw <= 0 || ch <= 0) return false;
    // “启用透明通道”：仅当素材确实同时含透明与不透明像素时才按 ARGB 混合
    bool realAlpha = false;
    if (st.useAlpha) {
        bool anyOpaque = false, anyTrans = false;
        const size_t n = (size_t)cw * (size_t)ch;
        for (size_t i = 0; i < n; ++i) {
            const BYTE a = data[i * 4 + 3];
            if (a > 8) anyOpaque = true;
            if (a < 248) anyTrans = true;
            if (anyOpaque && anyTrans) { realAlpha = true; break; }
        }
    }
    Gp::Bitmap src(cw, ch, cw * 4, realAlpha ? PixelFormat32bppARGB : PixelFormat32bppRGB, const_cast<BYTE*>(data));
    if (src.GetLastStatus() != Gp::Ok) return false;
    int rot = st.rotation % 360;
    if (rot < 0) rot += 360;
    if (rot == 90 || rot == 270 || rot == 180 || rot != 0) rot = (rot / 90) * 90;
    const bool swap = (rot == 90 || rot == 270);
    float targetW = 1.0f, targetH = 1.0f;
    if (st.keepAspect) {
        const double sc = swap ? (st.fitCover ? std::max((double)stage.Width / ch, (double)stage.Height / cw)
                                              : std::min((double)stage.Width / ch, (double)stage.Height / cw))
                               : (st.fitCover ? std::max((double)stage.Width / cw, (double)stage.Height / ch)
                                              : std::min((double)stage.Width / cw, (double)stage.Height / ch));
        targetW = (float)std::max(1.0, cw * sc);
        targetH = (float)std::max(1.0, ch * sc);
    } else {
        // 旋转 90/270 时，未旋转的绘制尺寸与舞台宽高互换，旋转后刚好铺满 stage
        targetW = swap ? stage.Height : stage.Width;
        targetH = swap ? stage.Width : stage.Height;
    }
    const float zoom = (float)std::max(10, std::min(300, st.scalePct)) / 100.0f;
    targetW *= zoom;
    targetH *= zoom;
    const float bw = swap ? targetH : targetW;
    const float bh = swap ? targetW : targetH;
    const float unit = std::min(stage.Width / (float)kFileCanvasW, stage.Height / (float)kFileCanvasH);
    const float offX = (float)st.posX * unit;
    const float offY = (float)st.posY * unit;
    const float bx = stage.X + (stage.Width - bw) * 0.5f + offX;
    const float by = stage.Y + (stage.Height - bh) * 0.5f + offY;
    if (outBox) *outBox = RectF(bx, by, bw, bh);

    const float alpha = (float)std::max(0, std::min(100, st.opacity)) / 100.0f;
    Gp::GraphicsState gs = g.Save();
    g.SetClip(Gp::RectF(stage.X, stage.Y, stage.Width, stage.Height));
    g.TranslateTransform(bx + bw * 0.5f, by + bh * 0.5f);
    if (rot != 0) g.RotateTransform((float)rot);
    if (st.mirror) g.ScaleTransform(-1.0f, 1.0f);
    float gainR = 1.0f, gainG = 1.0f, gainB = 1.0f;
    if (st.blendMode == 1) { gainR *= 1.28f; gainG *= 1.28f; gainB *= 1.28f; }
    if (st.colorBoost == 1) { gainR *= 1.16f; gainG *= 1.16f; gainB *= 1.16f; }
    else if (st.colorBoost == 2) { gainR *= 1.18f; gainG *= 1.10f; gainB *= 1.24f; }
    if (st.rgbCorrect) { gainR *= 1.05f; gainG *= 0.98f; gainB *= 1.03f; }
    const bool needAttr = (alpha < 0.999f) || (gainR != 1.0f) || (gainG != 1.0f) || (gainB != 1.0f);
    if (!needAttr) {
        g.DrawImage(&src, RectF(-targetW * 0.5f, -targetH * 0.5f, targetW, targetH),
                    0.0f, 0.0f, (float)cw, (float)ch, Gp::UnitPixel);
    } else {
        Gp::ImageAttributes ia;
        Gp::ColorMatrix cm = {};
        cm.m[0][0] = gainR; cm.m[1][1] = gainG; cm.m[2][2] = gainB;
        cm.m[3][3] = alpha;
        ia.SetColorMatrix(&cm);
        g.DrawImage(&src, RectF(-targetW * 0.5f, -targetH * 0.5f, targetW, targetH),
                    0.0f, 0.0f, (float)cw, (float)ch, Gp::UnitPixel, &ia);
    }
    g.Restore(gs);
    if (st.border) {
        Gp::Pen bp(Gp::Color(230, 240, 150, 58), std::max(2.0f, 2.0f * unit));
        g.DrawRectangle(&bp, bx, by, bw, bh);
    }
    if (st.showTimecode) {
        SYSTEMTIME lt = {};
        GetLocalTime(&lt);
        wchar_t tcb[48] = {};
        swprintf_s(tcb, L"TC %02d:%02d:%02d:%03d", (int)lt.wHour, (int)lt.wMinute, (int)lt.wSecond, (int)lt.wMilliseconds);
        Gp::Font ft(L"Consolas", std::max(9.0f, 12.0f * unit * 1.6f), Gp::FontStyleBold, Gp::UnitPixel);
        Gp::SolidBrush tb(Gp::Color(220, 16, 17, 20));
        const float tw = 170.0f, th = 22.0f;
        const float tx = stage.X + stage.Width - tw - 10.0f, ty = stage.Y + stage.Height - th - 8.0f;
        g.FillRectangle(&tb, tx, ty, tw, th);
        Gp::SolidBrush tf(Gp::Color(255, 246, 186, 92));
        Gp::StringFormat sf;
        sf.SetAlignment(Gp::StringAlignmentCenter);
        sf.SetLineAlignment(Gp::StringAlignmentCenter);
        g.DrawString(tcb, -1, &ft, Gp::RectF(tx, ty, tw, th), &sf, &tf);
    }
    return true;
}

bool ComposeFileFrame(const BYTE* content, int cw, int ch, CapturedFrame& out, const CastStyle& st) {
    if (!EnsureGdiplus() || !content || cw <= 0 || ch <= 0) return false;
    out.w = kFileCanvasW;
    out.h = kFileCanvasH;
    out.bgra.resize((size_t)out.w * out.h * 4);
    Gdiplus::Bitmap dst(out.w, out.h, out.w * 4, PixelFormat32bppRGB, out.bgra.data());
    if (dst.GetLastStatus() != Gdiplus::Ok) return false;
    Gdiplus::Graphics g(&dst);
    g.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    g.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
    Gdiplus::SolidBrush bg(Gdiplus::Color(255, 13, 17, 24));
    g.FillRectangle(&bg, 0, 0, out.w, out.h);
    RectF box;
    return DrawStyledContent(g, content, cw, ch, RectF(0.0f, 0.0f, (float)out.w, (float)out.h), st, &box);
}

void MakeCastMessageFrame(const std::wstring& title, const std::wstring& sub, CapturedFrame& out) {
    EnsureGdiplus();
    out.w = kFileCanvasW;
    out.h = kFileCanvasH;
    out.bgra.resize((size_t)out.w * out.h * 4);
    Gdiplus::Bitmap dst(out.w, out.h, out.w * 4, PixelFormat32bppRGB, out.bgra.data());
    Gdiplus::Graphics g(&dst);
    g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
    Gdiplus::LinearGradientBrush bg(Gdiplus::PointF(0, 0), Gdiplus::PointF((float)out.w, (float)out.h),
                                    Gdiplus::Color(255, 19, 25, 40), Gdiplus::Color(255, 9, 12, 20));
    g.FillRectangle(&bg, 0, 0, out.w, out.h);
    Gdiplus::SolidBrush glow(Gdiplus::Color(34, 106, 116, 248));
    g.FillEllipse(&glow, out.w * 0.5f - 180.0f, 168.0f, 360.0f, 360.0f);
    Gdiplus::SolidBrush card(Gdiplus::Color(150, 255, 255, 255));
    Gdiplus::Font ft(L"Microsoft YaHei UI", 38.0f, Gdiplus::FontStyleBold, Gdiplus::UnitPixel);
    Gdiplus::Font fs(L"Microsoft YaHei UI", 20.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::StringFormat sf;
    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
    sf.SetFormatFlags(Gdiplus::StringFormatFlagsNoWrap);
    Gdiplus::RectF tr(96.0f, 280.0f, (float)out.w - 192.0f, 64.0f);
    g.DrawString(title.c_str(), (int)title.size(), &ft, tr, &sf, &card);
    Gdiplus::SolidBrush subBr(Gdiplus::Color(255, 166, 174, 198));
    Gdiplus::RectF sr(110.0f, 356.0f, (float)out.w - 220.0f, 48.0f);
    g.DrawString(sub.c_str(), (int)sub.size(), &fs, sr, &sf, &subBr);
}

// ---- 系统缩略图（PPT COM 不可用或其它文档的首屏预览）

bool SaveShellThumbPng(const std::wstring& path, const std::wstring& outPng) {
    IShellItemImageFactory* factory = nullptr;
    if (FAILED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&factory))) || !factory)
        return false;
    HBITMAP hbm = nullptr;
    SIZE sz = { kFileCanvasW, kFileCanvasH };
    HRESULT hr = factory->GetImage(sz, SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK, &hbm);
    if (FAILED(hr) || !hbm) hr = factory->GetImage(sz, SIIGBF_BIGGERSIZEOK, &hbm);
    factory->Release();
    if (FAILED(hr) || !hbm) return false;
    BITMAP bm = {};
    if (!GetObjectW(hbm, sizeof(bm), &bm)) { DeleteObject(hbm); return false; }
    const int w = bm.bmWidth, h = bm.bmHeight > 0 ? bm.bmHeight : -bm.bmHeight;
    if (w <= 0 || h <= 0 || w > 4096 || h > 4096) { DeleteObject(hbm); return false; }
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    std::vector<BYTE> buf((size_t)w * h * 4, 0);
    HDC dc = CreateCompatibleDC(nullptr);
    const int got = GetDIBits(dc, hbm, 0, (UINT)h, buf.data(), &bmi, DIB_RGB_COLORS);
    DeleteDC(dc);
    DeleteObject(hbm);
    if (got == 0) return false;
    for (size_t i = 3; i < buf.size(); i += 4) buf[i] = 255;   // 缩略图按不透明显示，避免 alpha 全 0 变黑
    return SaveBgraPng(buf, w, h, outPng);
}

// ---- 用本机 Office / WPS 解析 PPT 与 PDF：由隐藏的 Windows PowerShell 辅助进程调用其 COM 自动化
// （本机安装的 PowerPoint / WPS 均为 32 位进程，直接在 64 位 UI 工作线程里 CoCreateInstance 易卡死，
//   独立 STA 的 PowerShell 进程调用稳定、无需额外依赖）
void CollectDocSlidePngs(const std::wstring& outDir, std::vector<std::wstring>& slides) {
    slides.clear();
    std::vector<std::pair<int, std::wstring>> got;
    WIN32_FIND_DATAW fd = {};
    HANDLE hf = FindFirstFileW((outDir + L"\\*.png").c_str(), &fd);
    if (hf != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                const std::wstring nm = fd.cFileName;
                int pg = 0;
                const size_t us = nm.find_last_of(L'_');
                const size_t dot = nm.find_last_of(L'.');
                if (us != std::wstring::npos && dot != std::wstring::npos && dot > us + 1)
                    pg = _wtoi(nm.substr(us + 1, dot - us - 1).c_str());
                const unsigned long long fsz = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
                if (fsz > 0) got.emplace_back(pg, outDir + L"\\" + nm);
            }
        } while (FindNextFileW(hf, &fd));
        FindClose(hf);
    }
    std::sort(got.begin(), got.end(), [](const std::pair<int, std::wstring>& a, const std::pair<int, std::wstring>& b) {
        if (a.first != b.first) return a.first < b.first;
        return a.second < b.second;
    });
    for (const auto& g : got) slides.push_back(g.second);
}

bool RunDocExportHelper(const wchar_t* mode, const std::wstring& srcPath, const std::wstring& outDir,
                        std::vector<std::wstring>& slides) {
    static std::mutex s_docExportMu;
    std::lock_guard<std::mutex> lkGuard(s_docExportMu);
    slides.clear();
    ClearDirFiles(outDir);
    EnsureDirTree(outDir);
    const std::wstring scriptPath = FileCacheRoot() + L"\\doc_export.ps1";
    static const char* kScript = R"PS1(param(
  [string]$Mode,
  [string]$Src,
  [string]$OutDir
)
$ErrorActionPreference = 'Stop'
function Release-Com($o) {
  if ($null -ne $o) { try { [void][Runtime.InteropServices.Marshal]::FinalReleaseComObject($o) } catch {} }
}
function Export-Ppt([string]$progId) {
  $app = $null; $pres = $null
  try {
    $app = New-Object -ComObject $progId
    try { $app.Visible = $false } catch {}
    $pres = $app.Presentations.Open($Src, $true, $false, $false)
    $n = [int]$pres.Slides.Count
    if ($n -le 0) { return $false }
    for ($i = 1; $i -le $n; $i++) {
      $slide = $pres.Slides.Item($i)
      $p = Join-Path $OutDir ("slide_{0:D4}.png" -f $i)
      try { $slide.Export($p, "PNG", 1280, 720) } catch { $slide.Export($p, "PNG") }
      Release-Com $slide
    }
    try { $pres.Close() } catch {}
    Release-Com $pres; $pres = $null
    try { $app.Quit() } catch {}
    Release-Com $app; $app = $null
    return $true
  } catch {
    try { if ($null -ne $pres) { $pres.Close() } } catch {}
    Release-Com $pres; Release-Com $app
    return $false
  }
}
function Export-Pdf {
  $app = $null; $doc = $null
  try {
    $app = New-Object -ComObject KPDF.Application
    try { $app.Visible = $false } catch {}
    $doc = $app.Documents.Open($Src)
    $n = [int]$doc.PageCount
    if ($n -le 0) { return $false }
    try { $doc.PdfToImage($false, 2, 100, $OutDir) | Out-Null } catch { $doc.PdfToImage($false, 2, 100, ($OutDir + '\')) | Out-Null }
    try { $doc.Close() } catch {}
    Release-Com $doc; $doc = $null
    try { $app.Quit() } catch {}
    Release-Com $app; $app = $null
    return $true
  } catch {
    try { if ($null -ne $doc) { $doc.Close() } } catch {}
    Release-Com $doc; Release-Com $app
    return $false
  }
}
$ok = $false
if ($Mode -eq 'ppt') {
  if (Export-Ppt 'PowerPoint.Application') { $ok = $true }
  elseif (Export-Ppt 'KWPP.Application') { $ok = $true }
} elseif ($Mode -eq 'pdf') {
  $ok = Export-Pdf
}
if ($ok) { exit 0 } else { exit 3 }
)PS1";
    {
        HANDLE hf = CreateFileW(scriptPath.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hf == INVALID_HANDLE_VALUE) return false;
        DWORD written = 0;
        WriteFile(hf, kScript, (DWORD)strlen(kScript), &written, nullptr);
        CloseHandle(hf);
    }
    wchar_t sysDir[MAX_PATH] = {};
    if (GetSystemDirectoryW(sysDir, MAX_PATH) == 0) return false;
    const std::wstring psExe = std::wstring(sysDir) + L"\\WindowsPowerShell\\v1.0\\powershell.exe";
    if (GetFileAttributesW(psExe.c_str()) == INVALID_FILE_ATTRIBUTES) return false;
    std::wstring cmd = L"\"" + psExe + L"\" -NoProfile -NonInteractive -ExecutionPolicy Bypass -WindowStyle Hidden -File \""
                       + scriptPath + L"\" -Mode " + mode + L" -Src \"" + srcPath + L"\" -OutDir \"" + outDir + L"\"";
    std::vector<wchar_t> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back(0);
    STARTUPINFOW si = {};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi = {};
    if (!CreateProcessW(psExe.c_str(), cmdbuf.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return false;
    const DWORD waitRc = WaitForSingleObject(pi.hProcess, 30000);
    DWORD exitCode = 1;
    if (waitRc == WAIT_TIMEOUT) {
        TerminateProcess(pi.hProcess, 1);
    } else {
        GetExitCodeProcess(pi.hProcess, &exitCode);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (exitCode != 0) return false;
    CollectDocSlidePngs(outDir, slides);
    return !slides.empty();
}

// ---- 无 Office / WPS 时的 PPTX 轻量渲染（解包后按 DrawingML 坐标绘制文本、色块、图片）
std::wstring ReadTextFileUtf8(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return L"";
    LARGE_INTEGER sz = {};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > 64LL * 1024 * 1024) {
        CloseHandle(h);
        return L"";
    }
    std::string bytes((size_t)sz.QuadPart, '\0');
    DWORD rd = 0;
    const BOOL ok = ReadFile(h, &bytes[0], (DWORD)bytes.size(), &rd, nullptr);
    CloseHandle(h);
    if (!ok || rd == 0) return L"";
    bytes.resize(rd);
    size_t off = 0;
    if (bytes.size() >= 3 && (BYTE)bytes[0] == 0xEF && (BYTE)bytes[1] == 0xBB && (BYTE)bytes[2] == 0xBF) off = 3;
    const int n = MultiByteToWideChar(CP_UTF8, 0, bytes.data() + off, (int)(bytes.size() - off), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, bytes.data() + off, (int)(bytes.size() - off), &w[0], n);
    return w;
}

std::wstring XmlAttr(const std::wstring& tag, const wchar_t* name) {
    std::wstring key = L" ";
    key += name;
    key += L"=\"";
    size_t p = tag.find(key);
    if (p == std::wstring::npos) {
        key = std::wstring(name) + L"=\"";
        p = tag.find(key);
        if (p == std::wstring::npos) return L"";
    }
    p += key.size();
    const size_t e = tag.find(L'"', p);
    if (e == std::wstring::npos) return L"";
    return tag.substr(p, e - p);
}

std::wstring XmlUnescape(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'&') { out.push_back(s[i]); continue; }
        const size_t e = s.find(L';', i + 1);
        if (e == std::wstring::npos || e - i > 12) { out.push_back(s[i]); continue; }
        const std::wstring ent = s.substr(i + 1, e - i - 1);
        if (ent == L"amp") out.push_back(L'&');
        else if (ent == L"lt") out.push_back(L'<');
        else if (ent == L"gt") out.push_back(L'>');
        else if (ent == L"quot") out.push_back(L'"');
        else if (ent == L"apos") out.push_back(L'\'');
        else if (!ent.empty() && ent[0] == L'#') {
            wchar_t* ep = nullptr;
            const long cp = (ent.size() > 1 && (ent[1] == L'x' || ent[1] == L'X'))
                                ? wcstol(ent.c_str() + 2, &ep, 16)
                                : wcstol(ent.c_str() + 1, &ep, 10);
            if (cp > 0 && cp <= 0xFFFF) out.push_back((wchar_t)cp);
        } else {
            out.append(s, i, e - i + 1);
        }
        i = e;
    }
    return out;
}

std::wstring XlsxNormalizePath(const std::wstring& baseDir, const std::wstring& target) {
    std::wstring t = target;
    for (auto& c : t) if (c == L'\\') c = L'/';
    std::wstring full;
    if (!t.empty() && t[0] == L'/') full = t;
    else full = baseDir + L"/" + t;
    std::vector<std::wstring> parts;
    size_t i = 0;
    while (i < full.size()) {
        size_t j = full.find(L'/', i);
        if (j == std::wstring::npos) j = full.size();
        const std::wstring seg = full.substr(i, j - i);
        if (seg == L"..") { if (!parts.empty()) parts.pop_back(); }
        else if (!seg.empty() && seg != L".") parts.push_back(seg);
        i = j + 1;
    }
    std::wstring res;
    for (const auto& p : parts) { if (!res.empty()) res += L'\\'; res += p; }
    return res;
}

void CollectPptRels(const std::wstring& relsXml, std::vector<std::pair<std::wstring, std::wstring>>& out) {
    size_t pos = 0;
    while (true) {
        const size_t p = relsXml.find(L"<Relationship ", pos);
        if (p == std::wstring::npos) break;
        const size_t e = relsXml.find(L">", p);
        if (e == std::wstring::npos) break;
        const std::wstring tag = relsXml.substr(p, e - p + 1);
        const std::wstring id = XmlAttr(tag, L"Id");
        const std::wstring target = XmlAttr(tag, L"Target");
        if (!id.empty() && !target.empty()) out.emplace_back(id, target);
        pos = e + 1;
    }
}

std::wstring PptRelLookup(const std::vector<std::pair<std::wstring, std::wstring>>& rels, const std::wstring& id) {
    for (const auto& r : rels) if (_wcsicmp(r.first.c_str(), id.c_str()) == 0) return r.second;
    return L"";
}

// 纯 zlib 解包 PPTX（ZIP）：不启动 PowerShell，几十毫秒完成，避免外部进程卡住/被拦截
bool ExtractZipWithZlib(const std::wstring& zipPath, const std::wstring& destDir) {
    RemoveDirTree(destDir);
    EnsureDirTree(destDir);
    HANDLE hf = CreateFileW(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz = {};
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < 22 || fsz.QuadPart > 128LL * 1024 * 1024) { CloseHandle(hf); return false; }
    std::vector<BYTE> buf((size_t)fsz.QuadPart);
    DWORD rd = 0;
    const BOOL rok = ReadFile(hf, buf.data(), (DWORD)buf.size(), &rd, nullptr);
    CloseHandle(hf);
    if (!rok || rd != buf.size()) return false;
    auto u16 = [&](size_t o) -> uint16_t { return (uint16_t)(buf[o] | ((uint16_t)buf[o + 1] << 8)); };
    auto u32 = [&](size_t o) -> uint32_t {
        return (uint32_t)buf[o] | ((uint32_t)buf[o + 1] << 8) | ((uint32_t)buf[o + 2] << 16) | ((uint32_t)buf[o + 3] << 24);
    };
    // 从尾部查找 End Of Central Directory
    size_t eocd = std::string::npos;
    const size_t minPos = buf.size() > 65557 ? buf.size() - 65557 : 0;
    for (size_t i = buf.size() - 22; ; --i) {
        if (u32(i) == 0x06054b50u) { eocd = i; break; }
        if (i == minPos) break;
    }
    if (eocd == std::string::npos) return false;
    const int total = (int)u16(eocd + 10);
    size_t cd = (size_t)u32(eocd + 16);
    if (cd >= buf.size()) return false;
    int okFiles = 0;
    for (int i = 0; i < total && cd + 46 <= buf.size(); ++i) {
        if (u32(cd) != 0x02014b50u) break;
        const int method = (int)u16(cd + 10);
        const uint32_t csize = u32(cd + 20);
        const uint32_t usize = u32(cd + 24);
        const size_t nlen = (size_t)u16(cd + 28), elen = (size_t)u16(cd + 30), clen = (size_t)u16(cd + 32);
        const size_t lho = (size_t)u32(cd + 42);
        if (cd + 46 + nlen > buf.size()) break;
        std::string name((const char*)buf.data() + cd + 46, nlen);
        cd += 46 + nlen + elen + clen;
        if (name.empty() || name.back() == '/') continue;
        if (method != 0 && method != 8) continue;
        if (usize > 32u * 1024u * 1024u) continue;
        std::wstring wname = Utf8ToWide(name);
        for (auto& ch : wname) { if (ch == L'/') ch = L'\\'; if (ch == ':') return false; }
        if (wname.empty() || wname[0] == L'\\' || wname.find(L"..") != std::wstring::npos) continue;
        if (lho + 30 > buf.size() || u32(lho) != 0x04034b50u) continue;
        const size_t lnlen = (size_t)u16(lho + 26), lelen = (size_t)u16(lho + 28);
        const size_t dataOff = lho + 30 + lnlen + lelen;
        if (dataOff + csize > buf.size()) continue;
        const std::wstring outPath = destDir + L"\\" + wname;
        const size_t sl = outPath.find_last_of(L'\\');
        if (sl != std::wstring::npos) EnsureDirTree(outPath.substr(0, sl));
        std::vector<BYTE> out;
        if (method == 0) {
            out.assign(buf.begin() + (ptrdiff_t)dataOff, buf.begin() + (ptrdiff_t)(dataOff + csize));
        } else {
            out.resize(usize > 0 ? usize : 1);
            z_stream zs = {};
            if (inflateInit2(&zs, -MAX_WBITS) != Z_OK) continue;
            zs.next_in = buf.data() + dataOff;
            zs.avail_in = csize;
            zs.next_out = out.data();
            zs.avail_out = (uInt)out.size();
            const int zr = inflate(&zs, Z_FINISH);
            const uLong produced = zs.total_out;
            inflateEnd(&zs);
            if (zr != Z_STREAM_END && zr != Z_BUF_ERROR) continue;
            out.resize((size_t)std::min<uLong>(produced, out.size()));
        }
        HANDLE of = CreateFileW(outPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (of == INVALID_HANDLE_VALUE) continue;
        DWORD wr = 0;
        if (!out.empty()) WriteFile(of, out.data(), (DWORD)out.size(), &wr, nullptr);
        CloseHandle(of);
        ++okFiles;
    }
    return okFiles > 0 && GetFileAttributesW((destDir + L"\\ppt\\slides").c_str()) != INVALID_FILE_ATTRIBUTES;
}

bool RenderPptxWithoutOffice(const std::wstring& srcPath, const std::wstring& outDir,
                             std::vector<std::wstring>& slides) {
    slides.clear();
    if (!EnsureGdiplus()) return false;
    const std::wstring xdir = outDir + L"\\pptx_x";
    if (!ExtractZipWithZlib(srcPath, xdir)) { RemoveDirTree(xdir); return false; }
    const std::wstring presPath = xdir + L"\\ppt\\presentation.xml";
    const std::wstring presXml = ReadTextFileUtf8(presPath);
    if (presXml.empty()) { RemoveDirTree(xdir); return false; }

    long long slideW = 12192000LL, slideH = 6858000LL;
    {
        const size_t p = presXml.find(L"<p:sldSz");
        if (p != std::wstring::npos) {
            const size_t e = presXml.find(L">", p);
            if (e != std::wstring::npos) {
                const std::wstring tag = presXml.substr(p, e - p + 1);
                const long long w = _wtoi64(XmlAttr(tag, L"cx").c_str());
                const long long h = _wtoi64(XmlAttr(tag, L"cy").c_str());
                if (w > 0 && h > 0) { slideW = w; slideH = h; }
            }
        }
    }
    std::vector<std::pair<std::wstring, std::wstring>> presRels;
    CollectPptRels(ReadTextFileUtf8(xdir + L"\\ppt\\_rels\\presentation.xml.rels"), presRels);
    std::vector<std::wstring> slideFiles;
    {
        const size_t l0 = presXml.find(L"<p:sldIdLst");
        const size_t l1 = (l0 == std::wstring::npos) ? std::wstring::npos : presXml.find(L"</p:sldIdLst>", l0);
        if (l0 != std::wstring::npos && l1 != std::wstring::npos) {
            size_t pos = l0;
            while (true) {
                const size_t p = presXml.find(L"<p:sldId ", pos);
                if (p == std::wstring::npos || p >= l1) break;
                const size_t e = presXml.find(L">", p);
                if (e == std::wstring::npos || e > l1) break;
                const std::wstring tag = presXml.substr(p, e - p + 1);
                const std::wstring rid = XmlAttr(tag, L"r:id");
                const std::wstring target = PptRelLookup(presRels, rid);
                if (!target.empty()) {
                    const std::wstring f = XlsxNormalizePath(xdir + L"\\ppt", target);
                    if (GetFileAttributesW(f.c_str()) != INVALID_FILE_ATTRIBUTES) slideFiles.push_back(f);
                }
                pos = e + 1;
            }
        }
    }
    if (slideFiles.empty()) {
        for (int i = 1; i <= 200; ++i) {
            wchar_t nm[32] = {};
            swprintf_s(nm, L"\\ppt\\slides\\slide%d.xml", i);
            const std::wstring f = xdir + nm;
            if (GetFileAttributesW(f.c_str()) == INVALID_FILE_ATTRIBUTES) break;
            slideFiles.push_back(f);
        }
    }
    if (slideFiles.empty()) { RemoveDirTree(xdir); return false; }

    const int CW = kFileCanvasW, CH = kFileCanvasH;
    const double sc = std::min((double)CW / (double)slideW, (double)CH / (double)slideH);
    const double ox = (CW - (double)slideW * sc) * 0.5;
    const double oy = (CH - (double)slideH * sc) * 0.5;
    auto emuX = [&](long long v) -> float { return (float)(ox + (double)v * sc); };
    auto emuY = [&](long long v) -> float { return (float)(oy + (double)v * sc); };
    auto emuW = [&](long long v) -> float { return (float)((double)v * sc); };

    auto parseArgb = [](const std::wstring& block, const wchar_t* tagName, Gdiplus::Color& out) -> bool {
        const size_t p = block.find(tagName);
        if (p == std::wstring::npos) return false;
        const size_t clrPos = block.find(L"<a:srgbClr", p);
        if (clrPos == std::wstring::npos) return false;
        const size_t clrEnd = block.find(L">", clrPos);
        if (clrEnd == std::wstring::npos) return false;
        const std::wstring val = XmlAttr(block.substr(clrPos, clrEnd - clrPos + 1), L"val");
        if (val.size() < 6) return false;
        wchar_t* ep = nullptr;
        const unsigned long rgb = wcstoul(val.c_str(), &ep, 16);
        out = Gdiplus::Color(255, (BYTE)((rgb >> 16) & 0xFF), (BYTE)((rgb >> 8) & 0xFF), (BYTE)(rgb & 0xFF));
        return true;
    };

    int rendered = 0;
    for (size_t si = 0; si < slideFiles.size() && si < 60; ++si) {
        const std::wstring& sf = slideFiles[si];
        const std::wstring xml = ReadTextFileUtf8(sf);
        if (xml.empty()) continue;
        std::vector<BYTE> bgra((size_t)CW * CH * 4, 255);
        {
            Gdiplus::Bitmap dst(CW, CH, CW * 4, PixelFormat32bppRGB, bgra.data());
            Gdiplus::Graphics g(&dst);
            g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            g.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            g.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);
            Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
            g.FillRectangle(&white, 0, 0, CW, CH);
            // 背景色
            {
                const size_t bg = xml.find(L"<p:bg");
                const size_t bgEnd = (bg == std::wstring::npos) ? std::wstring::npos : xml.find(L"</p:bg>", bg);
                if (bg != std::wstring::npos && bgEnd != std::wstring::npos) {
                    Gdiplus::Color bc(255, 255, 255, 255);
                    if (parseArgb(xml.substr(bg, bgEnd - bg), L"<a:solidFill", bc)) {
                        Gdiplus::SolidBrush b(bc);
                        g.FillRectangle(&b, (float)ox, (float)oy, (float)((double)slideW * sc), (float)((double)slideH * sc));
                    }
                }
            }
            // 幻灯片图片关系
            std::wstring relPath = sf;
            const size_t slash = relPath.find_last_of(L"\\/");
            if (slash != std::wstring::npos) {
                relPath = relPath.substr(0, slash + 1) + L"_rels\\" + relPath.substr(slash + 1) + L".rels";
            }
            std::vector<std::pair<std::wstring, std::wstring>> srels;
            CollectPptRels(ReadTextFileUtf8(relPath), srels);

            size_t pos = 0;
            while (true) {
                auto findOpen = [&](const wchar_t* tag, size_t from) -> size_t {
                    const size_t tl = wcslen(tag);
                    size_t p = from;
                    while (true) {
                        p = xml.find(tag, p);
                        if (p == std::wstring::npos) return std::wstring::npos;
                        const wchar_t c = (p + tl < xml.size()) ? xml[p + tl] : L'\0';
                        if (c == L'>' || c == L' ') return p;
                        p += tl;
                    }
                };
                size_t sp = findOpen(L"<p:sp", pos);
                size_t pic = findOpen(L"<p:pic", pos);
                bool isPic = false;
                size_t start = std::wstring::npos;
                if (sp != std::wstring::npos) start = sp;
                if (pic != std::wstring::npos && (start == std::wstring::npos || pic < start)) { start = pic; isPic = true; }
                if (start == std::wstring::npos) break;
                const std::wstring openEnd = isPic ? L"</p:pic>" : L"</p:sp>";
                const size_t bodyStart = xml.find(L">", start);
                const size_t endPos = (bodyStart == std::wstring::npos) ? std::wstring::npos : xml.find(openEnd, bodyStart);
                if (endPos == std::wstring::npos) break;
                const std::wstring block = xml.substr(start, endPos - start + openEnd.size());
                pos = endPos + openEnd.size();

                const size_t xf = block.find(L"<a:xfrm");
                if (xf == std::wstring::npos) continue;
                const size_t xfEnd = block.find(L"</a:xfrm>", xf);
                const std::wstring xfrm = block.substr(xf, (xfEnd == std::wstring::npos) ? std::wstring::npos : xfEnd - xf);
                long long x = 0, y = 0, cx = 0, cy = 0;
                const size_t offP = xfrm.find(L"<a:off");
                if (offP != std::wstring::npos) {
                    const std::wstring t = xfrm.substr(offP, xfrm.find(L">", offP) - offP + 1);
                    x = _wtoi64(XmlAttr(t, L"x").c_str());
                    y = _wtoi64(XmlAttr(t, L"y").c_str());
                }
                const size_t extP = xfrm.find(L"<a:ext");
                if (extP != std::wstring::npos) {
                    const std::wstring t = xfrm.substr(extP, xfrm.find(L">", extP) - extP + 1);
                    cx = _wtoi64(XmlAttr(t, L"cx").c_str());
                    cy = _wtoi64(XmlAttr(t, L"cy").c_str());
                }
                if (cx <= 0 || cy <= 0) continue;
                const float rx = emuX(x), ry = emuY(y), rw = emuW(cx), rh = emuW(cy);
                if (isPic) {
                    const size_t blipP = block.find(L"<a:blip");
                    if (blipP != std::wstring::npos) {
                        const size_t blipE = block.find(L">", blipP);
                        const std::wstring blip = block.substr(blipP, (blipE == std::wstring::npos) ? std::wstring::npos : blipE - blipP);
                        const std::wstring rid = XmlAttr(blip, L"r:embed");
                        const std::wstring target = PptRelLookup(srels, rid);
                        if (!target.empty()) {
                            std::wstring base;
                            const size_t sl = sf.find_last_of(L"\\/");
                            if (sl != std::wstring::npos) base = sf.substr(0, sl);
                            const std::wstring imgPath = XlsxNormalizePath(base, target);
                            Gdiplus::Bitmap img(imgPath.c_str());
                            if (img.GetLastStatus() == Gdiplus::Ok) {
                                g.DrawImage(&img, rx, ry, rw, rh);
                            }
                        }
                    }
                    continue;
                }
                // 形状填充
                const size_t spPr = block.find(L"<p:spPr");
                const size_t spPrEnd = (spPr == std::wstring::npos) ? std::wstring::npos : block.find(L"</p:spPr>", spPr);
                if (spPr != std::wstring::npos && spPrEnd != std::wstring::npos) {
                    const std::wstring spr = block.substr(spPr, spPrEnd - spPr);
                    Gdiplus::Color fc(0, 0, 0, 0);
                    if (parseArgb(spr, L"<a:solidFill", fc)) {
                        const bool ellipse = spr.find(L"prst=\"ellipse\"") != std::wstring::npos;
                        Gdiplus::SolidBrush br(fc);
                        if (ellipse) g.FillEllipse(&br, rx, ry, rw, rh);
                        else g.FillRectangle(&br, rx, ry, rw, rh);
                    }
                }
                // 文本
                const size_t txP = block.find(L"<p:txBody");
                if (txP == std::wstring::npos) continue;
                const size_t txEnd = block.find(L"</p:txBody>", txP);
                const std::wstring tx = block.substr(txP, (txEnd == std::wstring::npos) ? std::wstring::npos : txEnd - txP);
                int anchor = 0;   // 0 top / 1 middle / 2 bottom
                const size_t bp = tx.find(L"<a:bodyPr");
                if (bp != std::wstring::npos) {
                    const std::wstring bpt = tx.substr(bp, tx.find(L">", bp) - bp + 1);
                    const std::wstring anc = XmlAttr(bpt, L"anchor");
                    if (anc == L"ctr") anchor = 1;
                    else if (anc == L"b") anchor = 2;
                }
                struct Para { std::wstring text; float px; bool bold; Gdiplus::Color color; int align; };
                std::vector<Para> paras;
                size_t pp = 0;
                while (true) {
                    size_t p0 = tx.find(L"<a:p>", pp);
                    size_t p0b = tx.find(L"<a:p ", pp);
                    if (p0 == std::wstring::npos || (p0b != std::wstring::npos && p0b < p0)) p0 = p0b;
                    if (p0 == std::wstring::npos) break;
                    const size_t p1 = tx.find(L"</a:p>", p0);
                    if (p1 == std::wstring::npos) break;
                    const std::wstring pb = tx.substr(p0, p1 - p0);
                    pp = p1 + 6;
                    Para pr;
                    pr.text.clear();
                    pr.px = 18.0f * 12700.0f * (float)sc;   // 默认 18pt
                    pr.bold = false;
                    pr.color = Gdiplus::Color(255, 32, 36, 48);
                    pr.align = 0;
                    const size_t pPr = pb.find(L"<a:pPr");
                    if (pPr != std::wstring::npos) {
                        const std::wstring pprTag = pb.substr(pPr, pb.find(L">", pPr) - pPr + 1);
                        const std::wstring algn = XmlAttr(pprTag, L"algn");
                        if (algn == L"ctr") pr.align = 1;
                        else if (algn == L"r") pr.align = 2;
                    }
                    bool gotStyle = false;
                    size_t rp = 0;
                    while (true) {
                        size_t t0 = pb.find(L"<a:t>", rp);
                        size_t t0b = pb.find(L"<a:t ", rp);
                        if (t0 == std::wstring::npos || (t0b != std::wstring::npos && t0b < t0)) t0 = t0b;
                        if (t0 == std::wstring::npos) break;
                        const size_t gt = pb.find(L">", t0);
                        const size_t te = pb.find(L"</a:t>", gt);
                        if (gt == std::wstring::npos || te == std::wstring::npos) break;
                        pr.text += XmlUnescape(pb.substr(gt + 1, te - gt - 1));
                        if (!gotStyle) {
                            // 在最近的 <a:rPr 中取字号/加粗/颜色
                            const size_t rpr = pb.rfind(L"<a:rPr", t0);
                            if (rpr != std::wstring::npos) {
                                const size_t rprEnd = pb.find(L"</a:rPr>", rpr);
                                const size_t rprSelf = pb.find(L"/>", rpr);
                                size_t rprStop = rprEnd;
                                if (rprStop == std::wstring::npos || (rprSelf != std::wstring::npos && rprSelf < rprStop)) rprStop = rprSelf;
                                if (rprStop != std::wstring::npos && rprStop > t0) rprStop = t0;
                                const std::wstring rprTag = pb.substr(rpr, pb.find(L">", rpr) - rpr + 1);
                                const std::wstring szs = XmlAttr(rprTag, L"sz");
                                if (!szs.empty()) {
                                    const float szPt = (float)_wtof(szs.c_str()) / 100.0f;
                                    pr.px = std::max(6.0f, szPt * 12700.0f * (float)sc);
                                    gotStyle = true;
                                }
                                pr.bold = (XmlAttr(rprTag, L"b") == L"1");
                                Gdiplus::Color tc;
                                if (parseArgb(pb.substr(rpr, (rprStop == std::wstring::npos) ? std::wstring::npos : rprStop - rpr),
                                              L"<a:solidFill", tc)) pr.color = tc;
                            }
                            if (!gotStyle) {
                                const size_t defRpr = pb.find(L"<a:defRPr", pPr == std::wstring::npos ? 0 : pPr);
                                if (defRpr != std::wstring::npos && defRpr < t0) {
                                    const std::wstring dtag = pb.substr(defRpr, pb.find(L">", defRpr) - defRpr + 1);
                                    const std::wstring szs = XmlAttr(dtag, L"sz");
                                    if (!szs.empty()) pr.px = std::max(6.0f, (float)_wtof(szs.c_str()) / 100.0f * 12700.0f * (float)sc);
                                    pr.bold = (XmlAttr(dtag, L"b") == L"1");
                                }
                            }
                        }
                        rp = te + 6;
                    }
                    pr.px = std::max(6.0f, std::min(pr.px, (float)CH * 0.6f));
                    if (!pr.text.empty()) paras.push_back(pr);
                }
                if (paras.empty()) continue;
                const float pad = 91440.0f * (float)sc;   // 0.1 inch 内边距
                const float tx0 = rx + pad * 0.5f, ty0 = ry + pad * 0.4f;
                const float tw = std::max(4.0f, rw - pad), th = std::max(4.0f, rh - pad * 0.8f);
                std::vector<float> paraH(paras.size(), 0.0f);
                float totalH = 0.0f;
                for (size_t pi = 0; pi < paras.size(); ++pi) {
                    const Para& pr = paras[pi];
                    Gdiplus::FontStyle fs = pr.bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular;
                    Gdiplus::Font font(L"Microsoft YaHei UI", pr.px, fs, Gdiplus::UnitPixel);
                    Gdiplus::StringFormat fmt;
                    fmt.SetAlignment(pr.align == 1 ? Gdiplus::StringAlignmentCenter : (pr.align == 2 ? Gdiplus::StringAlignmentFar : Gdiplus::StringAlignmentNear));
                    fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
                    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
                    Gdiplus::RectF measured;
                    g.MeasureString(pr.text.c_str(), (int)pr.text.size(), &font,
                                    Gdiplus::RectF(0.0f, 0.0f, tw, 10000.0f), &fmt, &measured);
                    paraH[pi] = std::max(pr.px * 1.22f, measured.Height + 2.0f);
                    totalH += paraH[pi];
                }
                float curY = ty0;
                if (anchor == 1) curY = ty0 + std::max(0.0f, (th - totalH) * 0.5f);
                else if (anchor == 2) curY = ty0 + std::max(0.0f, th - totalH);
                for (size_t pi = 0; pi < paras.size(); ++pi) {
                    const Para& pr = paras[pi];
                    Gdiplus::FontStyle fs = pr.bold ? Gdiplus::FontStyleBold : Gdiplus::FontStyleRegular;
                    Gdiplus::Font font(L"Microsoft YaHei UI", pr.px, fs, Gdiplus::UnitPixel);
                    Gdiplus::StringFormat fmt;
                    fmt.SetAlignment(pr.align == 1 ? Gdiplus::StringAlignmentCenter : (pr.align == 2 ? Gdiplus::StringAlignmentFar : Gdiplus::StringAlignmentNear));
                    fmt.SetLineAlignment(Gdiplus::StringAlignmentNear);
                    fmt.SetTrimming(Gdiplus::StringTrimmingEllipsisCharacter);
                    Gdiplus::SolidBrush br(pr.color);
                    Gdiplus::RectF r(tx0, curY, tw, paraH[pi] + 2.0f);
                    g.DrawString(pr.text.c_str(), (int)pr.text.size(), &font, r, &fmt, &br);
                    curY += paraH[pi];
                }
            }
        }
        wchar_t fname[64] = {};
        swprintf_s(fname, L"slide_%04d.png", (int)slides.size() + 1);
        const std::wstring outPath = outDir + L"\\" + fname;
        if (SaveBgraPng(bgra, CW, CH, outPath)) {
            slides.push_back(outPath);
            ++rendered;
        }
    }
    RemoveDirTree(xdir);
    return rendered > 0;
}

void CompleteFilePrep(const std::shared_ptr<FileCastStore>& store, uint64_t id,
                      bool ok, bool previewOnly, std::vector<std::wstring> slides,
                      std::wstring error) {
    bool found = false;
    {
        std::lock_guard<std::mutex> lk(store->mu);
        for (auto& f : store->files) {
            if (f.id != id) continue;
            found = true;
            f.rev++;
            f.previewOnly = previewOnly ? 1 : 0;
            if (ok) {
                f.state = 1;
                f.slides = std::move(slides);
                f.error.clear();
                if (IsSlideDocKind(f.kind)) {
                    if (previewOnly) f.status = LStr(L"首屏预览", L"First-slide preview");
                    else f.status = Fmt(LStr(L"%d 页", L"%d slides"), (int)f.slides.size());
                } else {
                    f.status = LStr(L"首屏预览", L"First-slide preview");
                }
            } else {
                f.state = 2;
                f.slides.clear();
                f.error = error.empty() ? LStr(L"无法预览此文件", L"Cannot preview this file") : error;
            }
            ++store->rev;
            break;
        }
    }
    if (found) {
        HWND hw = g_hwnd;
        if (hw && IsWindow(hw)) PostMessageW(hw, kMsgFilePrepDone, 0, 0);
    }
}

void PrepareDocumentFile(std::shared_ptr<FileCastStore> store, uint64_t id,
                         std::wstring path, FileKind kind) {
    HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const std::wstring outDir = FileCacheRoot() + L"\\doc_" + std::to_wstring(GetCurrentProcessId()) +
                                L"_" + std::to_wstring(id);
    EnsureDirTree(outDir);
    std::vector<std::wstring> slides;
    bool ok = false;
    bool previewOnly = false;
    std::wstring err;
    if (kind == FK_PPT) {
        if (RunDocExportHelper(L"ppt", path, outDir, slides) && !slides.empty()) {
            ok = true;
            previewOnly = false;
        } else if (RenderPptxWithoutOffice(path, outDir, slides) && !slides.empty()) {
            ok = true;
            previewOnly = false;
        } else {
            err = LStr(L"无法渲染此演示文稿（可安装 PowerPoint / WPS，或另存为 .pptx）",
                       L"Cannot render this presentation (install PowerPoint / WPS, or save as .pptx)");
        }
    } else if (kind == FK_PDF) {
        if (RunDocExportHelper(L"pdf", path, outDir, slides) && !slides.empty()) {
            ok = true;
            previewOnly = false;
        } else {
            const std::wstring thumb = outDir + L"\\thumb.png";
            if (SaveShellThumbPng(path, thumb)) {
                slides.push_back(thumb);
                ok = true;
                previewOnly = true;
            } else {
                err = LStr(L"无法渲染此 PDF（请安装 WPS PDF 或 Adobe Acrobat）",
                           L"Cannot render this PDF (install WPS PDF or Adobe Acrobat)");
            }
        }
    } else {
        const std::wstring thumb = outDir + L"\\thumb.png";
        if (SaveShellThumbPng(path, thumb)) {
            slides.push_back(thumb);
            ok = true;
            previewOnly = true;
        } else {
            err = LStr(L"暂不支持预览此文件格式", L"Preview not supported for this file type");
        }
    }
    if (!ok) RemoveDirTree(outDir);
    CompleteFilePrep(store, id, ok, previewOnly, std::move(slides), err);
    if (SUCCEEDED(co)) CoUninitialize();
}

// ---- 发送线程侧的文件画面生成器（只在 SendWorker 线程内访问）

struct FileSnap {
    bool exists = false;
    uint64_t rev = 0;
    FileKind kind = FK_OTHER;
    int state = 0;
    int previewOnly = 0;
    std::wstring path;
    std::wstring name;
    std::wstring error;
    std::vector<std::wstring> slides;
    CastStyle style;
    HWND hwnd = nullptr;
};

FileSnap SnapshotCastFile(uint64_t id) {
    FileSnap s;
    if (id == 0) return s;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    for (const auto& f : g_castFileStore->files) {
        if (f.id != id) continue;
        s.exists = true;
        s.rev = f.rev;
        s.kind = f.kind;
        s.state = f.state;
        s.previewOnly = f.previewOnly;
        s.path = f.path;
        s.name = f.name;
        s.error = f.error;
        s.slides = f.slides;
        s.style = f.style;
        s.hwnd = f.srcHwnd;
        break;
    }
    return s;
}

struct FileCastProducer {
    bool audioEnabled = false;   // 仅副屏节目输出开启声音（网络发送侧保持静音）
    CapturedFrame curFrame;
    bool hasFrame = false;
    uint64_t curSerial = 0;
    uint64_t gen = 0;

    // 消息帧缓存
    uint64_t msgId = 0, msgRev = 0;
    int msgState = -1, msgKind = -1;
    std::wstring msgName, msgSub;
    bool msgValid = false;

    // 静态图缓存
    uint64_t stId = 0, stRev = 0;
    int stSlide = -1;
    bool stValid = false;

    // 视频
    std::unique_ptr<VideoPlayer> video;
    uint64_t vidId = 0, vidRev = 0;
    int vidState = -1;
    std::wstring vidPath;
    uint64_t vidTick = 0;
    unsigned vidLastSerial = 0;
    bool vidHasSerial = false;

    // 窗口投屏缓存
    uint64_t winId = 0;
    HWND winHwnd = nullptr;
    uint64_t winLastTick = 0;

    // 样式缓存（属性面板改动时无需重开视频文件）
    CastStyle lastStyle;
    bool lastStyleValid = false;
};

void ProducerEmit(FileCastProducer& p) {
    p.curSerial = ++p.gen;
    p.hasFrame = true;
}

void ProducerMessage(FileCastProducer& p, uint64_t id, uint64_t rev, int state, int kind,
                     const std::wstring& name, const std::wstring& sub) {
    if (p.msgValid && p.msgId == id && p.msgRev == rev && p.msgState == state &&
        p.msgKind == kind && p.msgName == name && p.msgSub == sub) return;
    MakeCastMessageFrame(name, sub, p.curFrame);
    p.msgValid = true;
    p.msgId = id; p.msgRev = rev; p.msgState = state; p.msgKind = kind;
    p.msgName = name; p.msgSub = sub;
    p.stValid = false;
    ProducerEmit(p);
}

void GrabFileFrame(FileCastProducer& p, uint64_t id, int slide, bool& contentChanged,
                   const CapturedFrame*& outFrame) {
    contentChanged = false;
    const uint64_t beforeSerial = p.curSerial;
    const FileSnap snap = SnapshotCastFile(id);
    const bool styleChanged = !p.lastStyleValid || (p.lastStyle != snap.style);
    p.lastStyle = snap.style;
    p.lastStyleValid = true;

    if (!snap.exists) {
        // 还没拖入文件：只显示引导页，不采集桌面
        p.video.reset();
        p.vidHasSerial = false;
        ProducerMessage(p, 0, 0, 0, -1, L"",
                        LStr(L"把图片 / 视频 / PPT 拖入软件\n只有拖入软件的文件才会显示在投屏中",
                             L"Drop images / videos / PPTs into this app\nOnly files dropped here appear in the cast"));
    } else if (snap.state != 1) {
        p.video.reset();
        p.vidHasSerial = false;
        std::wstring sub;
        if (snap.state == 0) {
            sub = (snap.kind == FK_PPT) ? LStr(L"正在准备演示文稿…", L"Preparing presentation…")
                : (snap.kind == FK_PDF) ? LStr(L"正在解析 PDF…", L"Rendering PDF…")
                                        : LStr(L"正在生成预览…", L"Generating preview…");
        } else {
            sub = snap.error.empty() ? LStr(L"无法预览此文件", L"Cannot preview this file") : snap.error;
        }
        ProducerMessage(p, id, snap.rev, snap.state, (int)snap.kind, snap.name, sub);
    } else if (snap.kind == FK_WINDOW) {
        // 实时窗口投屏：定时抓取所选窗口客户区，按素材样式合成到 1280×720 画布
        if (p.video) { p.video->Close(); p.video.reset(); }
        p.vidHasSerial = false;
        const HWND wh = snap.hwnd;
        if (!wh || !IsWindow(wh)) {
            ProducerMessage(p, id, snap.rev * 100 + 7, 2, (int)snap.kind, snap.name,
                            LStr(L"窗口已关闭，请在输入源重新选择窗口投屏",
                                 L"Window closed; pick another window in Input Sources"));
        } else {
            const uint64_t now = GetTickCount64();
            const bool need = (!p.hasFrame || p.winId != id || p.winHwnd != wh || styleChanged ||
                               now - p.winLastTick >= 40);
            if (need) {
                CapturedFrame cap;
                std::wstring note;
                if (GrabSource(1, wh, RECT{}, cap, note) && cap.w > 0 && cap.h > 0) {
                    CapturedFrame composed;
                    if (ComposeFileFrame(cap.bgra.data(), cap.w, cap.h, composed, snap.style)) {
                        p.curFrame = std::move(composed);
                        p.winId = id;
                        p.winHwnd = wh;
                        p.winLastTick = now;
                        p.msgValid = false;
                        p.stValid = false;
                        ProducerEmit(p);
                    }
                } else {
                    ProducerMessage(p, id, snap.rev * 100 + 8, 2, (int)snap.kind, snap.name,
                                    note.empty() ? LStr(L"无法抓取窗口画面", L"Cannot capture this window") : note);
                }
            }
        }
    } else if (snap.kind == FK_VIDEO) {
        const std::wstring path = snap.slides.empty() ? snap.path : snap.slides[0];
        if (!p.video || p.vidId != id || p.vidRev != snap.rev || p.vidPath != path) {
            p.video.reset(new VideoPlayer());
            p.video->SetAudioEnabled(p.audioEnabled);
            p.video->SetAudioVolume(snap.style.volume);
            p.vidId = id;
            p.vidRev = snap.rev;
            p.vidPath = path;
            p.vidHasSerial = false;
            p.stValid = false;
            p.msgValid = false;
            if (p.video->Open(path) && p.video->HasFrame()) {
                p.vidTick = GetTickCount64();
            }
        }
        if (p.video && p.video->IsOpen()) p.video->SetAudioVolume(snap.style.volume);
        if (!p.video || !p.video->IsOpen() || !p.video->HasFrame()) {
            std::wstring err = (p.video && !p.video->Error().empty())
                                   ? p.video->Error()
                                   : LStr(L"无法播放此视频（缺少解码器或文件损坏）", L"Cannot play this video (codec missing or file corrupted)");
            ProducerMessage(p, id, snap.rev, 2, (int)snap.kind, snap.name, err);
        } else {
            const ULONGLONG now = GetTickCount64();
            double dt = (p.vidTick && now > p.vidTick) ? (double)(now - p.vidTick) / 1000.0 : 0.0;
            p.vidTick = now;
            if (dt > 0.0 && !g_progPaused.load()) {
                const double speed = std::max(50, std::min(200, snap.style.speedPct)) / 100.0;
                p.video->Advance(dt * speed);
            }
            const unsigned s = p.video->Serial();
            if (!p.hasFrame || !p.vidHasSerial || s != p.vidLastSerial || styleChanged) {
                CapturedFrame f;
                if (ComposeFileFrame(p.video->FrameData(), p.video->FrameWidth(),
                                     p.video->FrameHeight(), f, snap.style)) {
                    p.curFrame = std::move(f);
                    p.msgValid = false;
                    p.stValid = false;
                    ProducerEmit(p);
                }
                p.vidLastSerial = s;
                p.vidHasSerial = true;
            }
        }
    } else {
        // 图片 / PPT 导出的 PNG / 文档首屏预览：都走 WIC 解码成静态图
        if (p.video) { p.video->Close(); p.video.reset(); }
        p.vidHasSerial = false;
        if (snap.slides.empty()) {
            ProducerMessage(p, id, snap.rev, 2, (int)snap.kind, snap.name,
                            LStr(L"文件没有可显示的内容", L"No displayable content in this file"));
        } else {
            int sIdx = std::max(0, std::min(slide, (int)snap.slides.size() - 1));
            if (!p.stValid || p.stId != id || p.stRev != snap.rev || p.stSlide != sIdx || styleChanged) {
                std::vector<BYTE> bgra;
                int w = 0, h = 0;
                if (LoadImageFitWIC(snap.slides[sIdx], kFileCanvasW, kFileCanvasH, bgra, w, h) &&
                    ComposeFileFrame(bgra.data(), w, h, p.curFrame, snap.style)) {
                    p.stValid = true;
                    p.stId = id; p.stRev = snap.rev; p.stSlide = sIdx;
                    p.msgValid = false;
                    ProducerEmit(p);
                } else {
                    p.stValid = false;
                    ProducerMessage(p, id, snap.rev * 100 + (uint64_t)sIdx, 2, (int)snap.kind,
                                    snap.name, LStr(L"无法读取文件画面", L"Cannot read this file's image"));
                }
            }
        }
    }
    contentChanged = (p.curSerial != beforeSerial);
    outFrame = &p.curFrame;
}

// ---------------------------------------------------------------- 网络收发

bool SendAll(SOCKET s, const char* data, size_t n, const std::atomic<bool>& run) {
    size_t off = 0;
    while (off < n && run.load()) {
        int chunk = (int)std::min<size_t>(n - off, 1 << 20);
        int r = send(s, data + off, chunk, 0);
        if (r > 0) { off += (size_t)r; continue; }
        if (r == SOCKET_ERROR) {
            int e = WSAGetLastError();
            if (e == WSAEWOULDBLOCK || e == WSAETIMEDOUT) { Sleep(3); continue; }
            if (e == WSAEINTR) continue;
        }
        return false;
    }
    return off == n;
}

bool RecvExact(SOCKET s, char* data, size_t n, const std::atomic<bool>& run) {
    size_t off = 0;
    while (off < n && run.load()) {
        int chunk = (int)std::min<size_t>(n - off, 1 << 20);
        int r = recv(s, data + off, chunk, 0);
        if (r > 0) { off += (size_t)r; continue; }
        if (r == 0) return false;
        int e = WSAGetLastError();
        if (e == WSAEWOULDBLOCK || e == WSAETIMEDOUT) { Sleep(3); continue; }
        if (e == WSAEINTR) continue;
        return false;
    }
    return off == n;
}

void ConfigureClientSocket(SOCKET s) {
    BOOL nodelay = TRUE;
    setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char*)&nodelay, sizeof(nodelay));
    DWORD tv = 400;
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
}

SOCKET ConnectToHost(const std::wstring& ip, int port, const std::atomic<bool>& run, std::wstring& err) {
    if (!EnsureWinsock()) { err = LStr(L"网络初始化失败", L"Network init failed"); return INVALID_SOCKET; }
    char ipA[128] = {};
    WideCharToMultiByte(CP_ACP, 0, ip.c_str(), -1, ipA, sizeof(ipA), nullptr, nullptr);
    char portA[16] = {};
    sprintf(portA, "%d", port);
    addrinfo hints = {};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    addrinfo* res = nullptr;
    if (getaddrinfo(ipA, portA, &hints, &res) != 0 || !res) {
        err = LStr(L"IP 地址格式无效", L"Invalid IP address");
        return INVALID_SOCKET;
    }
    SOCKET ret = INVALID_SOCKET;
    for (addrinfo* ai = res; ai && run.load(); ai = ai->ai_next) {
        SOCKET s = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        u_long nb = 1;
        ioctlsocket(s, FIONBIO, &nb);
        int cr = connect(s, ai->ai_addr, (int)ai->ai_addrlen);
        bool ok = false;
        if (cr == 0) ok = true;
        else {
            int ce = WSAGetLastError();
            if (ce == WSAEWOULDBLOCK || ce == WSAEINPROGRESS) {
                for (int i = 0; i < 30 && run.load(); ++i) {
                    fd_set wf, ef;
                    FD_ZERO(&wf); FD_ZERO(&ef);
                    FD_SET(s, &wf); FD_SET(s, &ef);
                    timeval tv = {0, 100000};
                    int sl = select(0, nullptr, &wf, &ef, &tv);
                    if (sl > 0) {
                        if (FD_ISSET(s, &wf)) {
                            int soerr = 0;
                            int slen = sizeof(soerr);
                            getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&soerr, &slen);
                            ok = (soerr == 0);
                        }
                        break;
                    }
                    if (sl == SOCKET_ERROR) break;
                }
            }
        }
        if (ok) {
            u_long blk = 0;
            ioctlsocket(s, FIONBIO, &blk);
            ret = s;
            break;
        }
        closesocket(s);
    }
    freeaddrinfo(res);
    if (ret == INVALID_SOCKET && run.load() && err.empty()) {
        err = LStr(L"无法连接（请检查 IP、端口及防火墙）", L"Connection failed (check IP, port and firewall)");
    }
    return ret;
}

// ---------------------------------------------------------------- 发送端共享状态与线程

struct SendShared {
    std::mutex mu;
    std::wstring status;
    bool connected = false;
    int fps = 0;
};
SendShared g_sendShared;
std::thread g_sendThread;
std::atomic<bool> g_sendRun{false};
std::atomic<int> g_activeSendPort{0};   // 实际成功监听的端口（0 = 未在监听），供局域网/有线发现应答使用
int g_sendPort = kDefaultPort;
int g_sendSource = 0;
HWND g_sendHwnd = nullptr;
RECT g_sendRegion = {};
uint64_t g_sendFileId = 0;
int g_sendSlide = 0;
std::mutex g_srcMu;                     // 保护投屏源（支持投屏过程中实时切换内容）

void SetSendStatus(const std::wstring& s, bool connected = false, int fps = 0) {
    std::lock_guard<std::mutex> lk(g_sendShared.mu);
    g_sendShared.status = s;
    g_sendShared.connected = connected;
    g_sendShared.fps = fps;
}

std::wstring GetSendStatus(bool& connected, int& fps) {
    std::lock_guard<std::mutex> lk(g_sendShared.mu);
    connected = g_sendShared.connected;
    fps = g_sendShared.fps;
    return g_sendShared.status;
}

void SendWorker() {
    EnsureWinsock();
    EnsureGdiplus();
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct CoFin { HRESULT hr; ~CoFin() { if (SUCCEEDED(hr)) CoUninitialize(); } } coFin{coHr};
    SetSendStatus(LStr(L"正在启动投屏服务…", L"Starting screen cast server…"));
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) {
        SetSendStatus(LStr(L"创建监听套接字失败", L"Failed to create listening socket"));
        g_sendRun.store(false);
        return;
    }
    BOOL reuse = TRUE;
    setsockopt(ls, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((u_short)g_sendPort);
    if (bind(ls, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR || listen(ls, 2) == SOCKET_ERROR) {
        closesocket(ls);
        SetSendStatus(LStr(L"端口被占用或无权限监听，请更换端口重试", L"Port in use or listen failed; try another port"));
        g_sendRun.store(false);
        g_activeSendPort.store(0);
        return;
    }
    g_activeSendPort.store(g_sendPort);
    const std::wstring local = LocalIPv4() + L":" + std::to_wstring(g_sendPort);
    SetSendStatus(Fmt(LStr(L"等待对方连接：%ls", L"Waiting for connection: %ls"), local.c_str()), false, 0);

    while (g_sendRun.load()) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(ls, &rf);
        timeval tv = {0, 150000};
        int sel = select(0, &rf, nullptr, nullptr, &tv);
        if (sel <= 0) continue;
        SOCKET c = accept(ls, nullptr, nullptr);
        if (c == INVALID_SOCKET) continue;
        ConfigureClientSocket(c);
        SetSendStatus(LStr(L"已连接，正在投屏…", L"Connected, casting…"), true, 0);
        int frames = 0;
        DWORD fpsT = GetTickCount();
        int fpsShow = 0;
        FileCastProducer fileProd;
        std::vector<BYTE> cachedFileJpg;
        int cachedFileW = 0, cachedFileH = 0;
        bool usingFileCache = false;
        while (g_sendRun.load()) {
            DWORD t0 = GetTickCount();
            CapturedFrame f;
            std::wstring note;
            int srcType = 0;
            HWND srcHw = nullptr;
            RECT srcRc = {};
            uint64_t srcFileId = 0;
            int srcSlide = 0;
            {
                std::lock_guard<std::mutex> lk(g_srcMu);
                srcType = g_sendSource;
                srcHw = g_sendHwnd;
                srcRc = g_sendRegion;
                srcFileId = g_sendFileId;
                srcSlide = g_sendSlide;
            }
            int ow = 0, oh = 0;
            std::vector<BYTE> screenJpg;
            const std::vector<BYTE>* jpg = nullptr;
            if (srcType == 3) {
                bool changed = false;
                const CapturedFrame* fp = nullptr;
                GrabFileFrame(fileProd, srcFileId, srcSlide, changed, fp);
                if (!fp || fp->bgra.empty()) {
                    Sleep(25);
                    continue;
                }
                if (changed || cachedFileJpg.empty() || !usingFileCache) {
                    if (!EncodeJpegScaled(*fp, 68, cachedFileW, cachedFileH, cachedFileJpg)) {
                        Sleep(25);
                        continue;
                    }
                    usingFileCache = true;
                }
                ow = cachedFileW;
                oh = cachedFileH;
                jpg = &cachedFileJpg;
            } else {
                usingFileCache = false;
                cachedFileJpg.clear();
                if (!GrabSource(srcType, srcHw, srcRc, f, note)) {
                    if (!note.empty()) SetSendStatus(note, true, 0);
                    Sleep(120);
                    continue;
                }
                if (!EncodeJpegScaled(f, 68, ow, oh, screenJpg)) {
                    Sleep(25);
                    continue;
                }
                jpg = &screenJpg;
            }
            FrameHeader hdr = {kMagic, (uint32_t)ow, (uint32_t)oh, (uint32_t)jpg->size()};
            if (!SendAll(c, (const char*)&hdr, sizeof(hdr), g_sendRun) ||
                !SendAll(c, (const char*)jpg->data(), jpg->size(), g_sendRun)) {
                break;
            }
            ++frames;
            const DWORD now = GetTickCount();
            if (now - fpsT >= 1000) {
                fpsShow = (int)((long long)frames * 1000 / std::max<DWORD>(1, now - fpsT));
                frames = 0;
                fpsT = now;
                SetSendStatus(Fmt(LStr(L"已连接，正在投屏 · %d FPS", L"Connected, casting · %d FPS"), fpsShow), true, fpsShow);
            }
            const DWORD elapsed = GetTickCount() - t0;
            const DWORD target = 1000 / 15;
            if (elapsed < target) Sleep(target - elapsed);
        }
        closesocket(c);
        if (g_sendRun.load()) {
            SetSendStatus(Fmt(LStr(L"连接已断开，等待重新连接：%ls", L"Disconnected, waiting for reconnect: %ls"), local.c_str()), false, 0);
        }
        frames = 0;
        fpsShow = 0;
    }
    closesocket(ls);
    g_activeSendPort.store(0);
    SetSendStatus(LStr(L"投屏已停止", L"Screen casting stopped"));
}

void StartSendThread() {
    if (g_sendThread.joinable()) g_sendThread.join();
    g_sendRun.store(true);
    g_sendThread = std::thread(SendWorker);
}

void StopSendThread() {
    g_sendRun.store(false);
    if (g_sendThread.joinable()) g_sendThread.join();
}

// ---------------------------------------------------------------- 副屏节目输出（播出时在扩展屏全屏显示节目画面）

const wchar_t* kOutClass = L"WmCastOut";
std::atomic<bool> g_outRun{false};
std::atomic<bool> g_outReady{false};
std::atomic<bool> g_outFailed{false};
std::atomic<HWND> g_outHwnd{nullptr};
std::thread g_outThread;
std::mutex g_outInfoMu;
std::wstring g_outDisplayText;
bool g_outSecondary = false;
// 副屏投屏窗口大小配置（可调；缺省 1280×720 窗口，可切回副屏全屏）
std::atomic<int> g_outWinW{1280};
std::atomic<int> g_outWinH{720};
std::atomic<bool> g_outFullscreen{false};
const UINT kMsgOutApplySize = WM_APP + 91;

void SaveOutSizeConfig() {
    const std::wstring ini = UserCfgFile(L"cast.ini");
    WritePrivateProfileStringW(L"cast", L"out_mode", g_outFullscreen.load() ? L"full" : L"window", ini.c_str());
    wchar_t b[32] = {};
    swprintf_s(b, L"%d", (int)g_outWinW.load());
    WritePrivateProfileStringW(L"cast", L"out_w", b, ini.c_str());
    swprintf_s(b, L"%d", (int)g_outWinH.load());
    WritePrivateProfileStringW(L"cast", L"out_h", b, ini.c_str());
}

void LoadOutSizeConfig() {
    const std::wstring ini = UserCfgFile(L"cast.ini");
    wchar_t mode[32] = {};
    GetPrivateProfileStringW(L"cast", L"out_mode", L"window", mode, 32, ini.c_str());
    g_outFullscreen.store(_wcsicmp(mode, L"full") == 0);
    int w = GetPrivateProfileIntW(L"cast", L"out_w", 1280, ini.c_str());
    int h = GetPrivateProfileIntW(L"cast", L"out_h", 720, ini.c_str());
    if (w < 320) w = 320; if (w > 7680) w = 7680;
    if (h < 180) h = 180; if (h > 4320) h = 4320;
    g_outWinW.store(w);
    g_outWinH.store(h);
}

void SetOutWindowSize(bool fullscreen, int w, int h) {
    g_outFullscreen.store(fullscreen);
    if (w >= 320 && w <= 7680) g_outWinW.store(w);
    if (h >= 180 && h <= 4320) g_outWinH.store(h);
    SaveOutSizeConfig();
    HWND oh = g_outHwnd.load();
    if (oh && IsWindow(oh)) PostMessageW(oh, kMsgOutApplySize, 0, 0);
    if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
}

struct OutMonitor {
    RECT rc = {};
    std::wstring device;
    std::wstring name;
    bool primary = false;
};

BOOL CALLBACK EnumProgramMonitorProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* vec = (std::vector<OutMonitor>*)lp;
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;
    OutMonitor m;
    m.rc = mi.rcMonitor;
    m.device = mi.szDevice;
    m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
    DISPLAY_DEVICEW dd = {};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0]) m.name = dd.DeviceString;
    vec->push_back(m);
    return TRUE;
}

std::wstring DisplayLabelFromDevice(const std::wstring& dev, int w, int h) {
    std::wstring shortName = dev;
    const size_t pos = shortName.find_last_of(L'\\');
    if (pos != std::wstring::npos) shortName = shortName.substr(pos + 1);
    if (shortName.empty()) shortName = L"DISPLAY";
    return Fmt(L"%ls %d×%d", shortName.c_str(), w, h);
}

// 优先选择扩展副屏（非主屏）；没有副屏时退回主屏窗口显示
bool PickProgramMonitor(RECT& rc, std::wstring& label, bool& secondary, bool& primaryWork) {
    std::vector<OutMonitor> mons;
    EnumDisplayMonitors(nullptr, nullptr, EnumProgramMonitorProc, (LPARAM)&mons);
    if (mons.empty()) return false;
    const OutMonitor* pick = nullptr;
    for (const auto& m : mons) {
        if (m.primary) continue;
        if (!pick) { pick = &m; continue; }
        const long long a = (long long)(m.rc.right - m.rc.left) * (m.rc.bottom - m.rc.top);
        const long long b = (long long)(pick->rc.right - pick->rc.left) * (pick->rc.bottom - pick->rc.top);
        if (a > b) pick = &m;
    }
    secondary = (pick != nullptr);
    if (secondary) {
        rc = pick->rc;
        label = DisplayLabelFromDevice(pick->device, rc.right - rc.left, rc.bottom - rc.top);
        primaryWork = false;
        return true;
    }
    for (const auto& m : mons) {
        if (m.primary) {
            rc = m.rc;
            label = DisplayLabelFromDevice(m.device, rc.right - rc.left, rc.bottom - rc.top);
            primaryWork = true;
            return true;
        }
    }
    rc = mons[0].rc;
    label = DisplayLabelFromDevice(mons[0].device, rc.right - rc.left, rc.bottom - rc.top);
    primaryWork = true;
    return true;
}

struct ProgramOutState {
    FileCastProducer prod;
    CapturedFrame cap;
    const CapturedFrame* view = nullptr;
    bool painted = false;
    uint64_t lastPaintTick = 0;
};

void DrawProgramOutput(HDC dc, const ProgramOutState* st, int cw, int ch) {
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, cw), std::max(1, ch));
    HGDIOBJ old = SelectObject(mem, bmp);
    RECT full = { 0, 0, cw, ch };
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &full, black);
    DeleteObject(black);
    if (st && st->view && st->view->w > 0 && st->view->h > 0 && !st->view->bgra.empty()) {
        const int fw = st->view->w, fh = st->view->h;
        const double sc = std::min((double)cw / fw, (double)ch / fh);
        const int dw = std::max(1, (int)(fw * sc + 0.5));
        const int dh = std::max(1, (int)(fh * sc + 0.5));
        const int dx = (cw - dw) / 2;
        const int dy = (ch - dh) / 2;
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = fw;
        bi.bmiHeader.biHeight = -fh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(mem, HALFTONE);
        SetBrushOrgEx(mem, 0, 0, nullptr);
        StretchDIBits(mem, dx, dy, dw, dh, 0, 0, fw, fh,
                      st->view->bgra.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    BitBlt(dc, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

void ProgramOutTick(HWND hw, ProgramOutState* st) {
    if (!st) return;
    int srcType = 0;
    HWND srcHw = nullptr;
    RECT srcRc = {};
    uint64_t fileId = 0;
    int slide = 0;
    {
        std::lock_guard<std::mutex> lk(g_srcMu);
        srcType = g_sendSource;
        srcHw = g_sendHwnd;
        srcRc = g_sendRegion;
        fileId = g_sendFileId;
        slide = g_sendSlide;
    }
    bool updated = false;
    if (srcType == 3) {
        bool changed = false;
        const CapturedFrame* fp = nullptr;
        GrabFileFrame(st->prod, fileId, slide, changed, fp);
        if (fp && fp->w > 0 && fp->h > 0 && !fp->bgra.empty()) {
            st->view = fp;
            if (changed || !st->painted) updated = true;
        }
    } else {
        CapturedFrame f;
        std::wstring note;
        if (GrabSource(srcType, srcHw, srcRc, f, note) && f.w > 0 && f.h > 0 && !f.bgra.empty()) {
            st->cap = std::move(f);
            st->view = &st->cap;
            updated = true;
        }
    }
    if (updated) {
        st->painted = true;
        st->lastPaintTick = GetTickCount();
        InvalidateRect(hw, nullptr, FALSE);
    }
}

void ComputeProgramWindowPlacement(bool& secondary, int& x, int& y, int& w, int& h) {
    RECT monRc = {};
    std::wstring label;
    bool primaryWork = false;
    if (!PickProgramMonitor(monRc, label, secondary, primaryWork)) return;
    const int mw = std::max(320, (int)(monRc.right - monRc.left));
    const int mh = std::max(180, (int)(monRc.bottom - monRc.top));
    if (g_outFullscreen.load()) {
        x = monRc.left;
        y = monRc.top;
        w = mw;
        h = mh;
    } else {
        int cw = std::max(320, std::min((int)g_outWinW.load(), mw));
        int ch = std::max(180, std::min((int)g_outWinH.load(), mh));
        const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        const DWORD ex = WS_EX_TOOLWINDOW;
        RECT wr = { 0, 0, cw, ch };
        AdjustWindowRectEx(&wr, style, FALSE, ex);
        const int ow = wr.right - wr.left;
        const int oh = wr.bottom - wr.top;
        RECT area = monRc;
        if (primaryWork) SystemParametersInfoW(SPI_GETWORKAREA, 0, &area, 0);
        x = area.left + ((area.right - area.left) - ow) / 2;
        y = area.top + ((area.bottom - area.top) - oh) / 2;
        w = ow;
        h = oh;
    }
    {
        std::lock_guard<std::mutex> lk(g_outInfoMu);
        g_outSecondary = secondary;
        g_outDisplayText = secondary
            ? Fmt(LStr(L"副屏 %ls", L"Display %ls"), label.c_str())
            : Fmt(LStr(L"主屏窗口 %ls（未检测到副屏）", L"Main window %ls (no secondary display)"), label.c_str());
    }
}

void PositionProgramWindow(HWND hw) {
    if (!hw || !IsWindow(hw)) return;
    bool secondary = false;
    int x = 0, y = 0, w = 1280, h = 720;
    ComputeProgramWindowPlacement(secondary, x, y, w, h);
    SetWindowPos(hw, secondary ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, std::max(320, w), std::max(180, h),
                 SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

void ApplyProgramWindowMode(HWND hw) {
    if (!hw || !IsWindow(hw)) return;
    const bool full = g_outFullscreen.load();
    if (full) {
        SetWindowLongPtrW(hw, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowLongPtrW(hw, GWL_EXSTYLE, WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE);
    } else {
        SetWindowLongPtrW(hw, GWL_STYLE, WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_THICKFRAME |
                                        WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_VISIBLE | WS_CLIPCHILDREN);
        SetWindowLongPtrW(hw, GWL_EXSTYLE, WS_EX_TOOLWINDOW);
    }
    PositionProgramWindow(hw);
    InvalidateRect(hw, nullptr, FALSE);
}

LRESULT CALLBACK ProgramOutProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    ProgramOutState* st = (ProgramOutState*)GetWindowLongPtrW(hw, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        CREATESTRUCTW* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE:
        SetTimer(hw, 1, 16, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(hw, &ps);
        RECT cr = {};
        GetClientRect(hw, &cr);
        DrawProgramOutput(dc, st, std::max(1, (int)cr.right), std::max(1, (int)cr.bottom));
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) ProgramOutTick(hw, st);
        return 0;
    case kMsgOutApplySize:
        ApplyProgramWindowMode(hw);
        return 0;
    case WM_DISPLAYCHANGE:
        ApplyProgramWindowMode(hw);
        return 0;
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        if (!g_outFullscreen.load()) {
            mmi->ptMinTrackSize.x = 340;
            mmi->ptMinTrackSize.y = 220;
        }
        return 0;
    }
    case WM_EXITSIZEMOVE:
        if (!g_outFullscreen.load()) {
            RECT cr = {};
            GetClientRect(hw, &cr);
            const int cw = (int)(cr.right - cr.left), ch = (int)(cr.bottom - cr.top);
            if (cw >= 320 && ch >= 180) {
                g_outWinW.store(cw);
                g_outWinH.store(ch);
                SaveOutSizeConfig();
                if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
            }
        }
        return 0;
    case WM_SETCURSOR:
        SetCursor(nullptr);
        return TRUE;
    case WM_KEYDOWN:
        return 0;   // 副屏输出窗口不抢占播控台键盘操作
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        if (g_outHwnd.load() == hw) g_outHwnd.store(nullptr);
        PostQuitMessage(0);
        return 0;
    case WM_NCDESTROY:
        SetWindowLongPtrW(hw, GWLP_USERDATA, 0);
        delete st;
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void EnsureProgramOutClass() {
    static bool reg = false;
    if (reg) return;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ProgramOutProc;
    wc.hInstance = hi;
    wc.hCursor = nullptr;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kOutClass;
    if (RegisterClassExW(&wc)) reg = true;
}

void ProgramOutWorker() {
    EnsureGdiplus();
    const HRESULT coHr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct CoFin { HRESULT hr; ~CoFin() { if (SUCCEEDED(hr)) CoUninitialize(); } } coFin{coHr};
    EnsureProgramOutClass();
    bool secondary = false;
    int x = 0, y = 0, w = 1280, h = 720;
    ComputeProgramWindowPlacement(secondary, x, y, w, h);
    auto* st = new ProgramOutState();
    st->prod.audioEnabled = true;   // 副屏节目输出：视频投屏带声音
    const DWORD ex = WS_EX_TOOLWINDOW | (g_outFullscreen.load() ? WS_EX_NOACTIVATE : 0) |
                     (secondary ? WS_EX_TOPMOST : 0);
    HWND hw = CreateWindowExW(ex, kOutClass, L"3A播控台 · 副屏输出", WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                              x, y, std::max(320, w), std::max(180, h), nullptr, nullptr,
                              GetModuleHandleW(nullptr), st);
    if (!hw) {
        delete st;
        g_outFailed.store(true);
        g_outRun.store(false);
        return;
    }
    g_outHwnd.store(hw);
    if (!g_outFullscreen.load()) ApplyProgramWindowMode(hw);
    g_outReady.store(true);
    ShowWindow(hw, SW_SHOWNOACTIVATE);
    UpdateWindow(hw);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_outReady.store(false);
    g_outHwnd.store(nullptr);
}

bool StartProgramOutput() {
    if (g_outRun.load() && g_outHwnd.load()) return true;
    if (g_outThread.joinable()) g_outThread.join();
    g_outReady.store(false);
    g_outFailed.store(false);
    g_outRun.store(true);
    g_outThread = std::thread(ProgramOutWorker);
    for (int i = 0; i < 160; ++i) {
        if (g_outReady.load() || g_outFailed.load()) break;
        if (!g_outRun.load()) break;
        Sleep(10);
    }
    if (g_outFailed.load() || !g_outHwnd.load()) {
        g_outRun.store(false);
        if (g_outThread.joinable()) g_outThread.join();
        return false;
    }
    if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
    return true;
}

void StopProgramOutput() {
    if (g_outThread.joinable()) {
        g_outRun.store(false);
        HWND hw = g_outHwnd.load();
        if (hw && IsWindow(hw)) PostMessageW(hw, WM_CLOSE, 0, 0);
        g_outThread.join();
    }
    g_outHwnd.store(nullptr);
    {
        std::lock_guard<std::mutex> lk(g_outInfoMu);
        g_outDisplayText.clear();
    }
    if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
}

std::wstring GetProgramOutputStatus() {
    if (!g_outHwnd.load()) return LStr(L"未开启（点击「开始播出」后在副屏显示节目画面）",
                                        L"Off (click Start Playout to show the program on the secondary display)");
    std::lock_guard<std::mutex> lk(g_outInfoMu);
    return g_outDisplayText;
}

// ---------------------------------------------------------------- 窗口列表

struct WinEnt {
    HWND hwnd = nullptr;
    std::wstring title;
};
std::vector<WinEnt> g_wins;

BOOL CALLBACK EnumCandidates(HWND h, LPARAM) {
    if (!IsWindowVisible(h) || IsIconic(h)) return TRUE;
    if (GetParent(h)) return TRUE;
    wchar_t title[256] = {};
    GetWindowTextW(h, title, 256);
    if (!title[0]) return TRUE;
    wchar_t cls[128] = {};
    GetClassNameW(h, cls, 128);
    if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") ||
        !wcscmp(cls, L"Shell_TrayWnd") || !wcscmp(cls, L"ApplicationManager_DesktopShellWindow") ||
        !wcscmp(cls, L"WmCastWnd") || !wcscmp(cls, L"WmCastViewer") ||
        !wcscmp(cls, L"WmCastOut") || !wcscmp(cls, L"WmCastMirror") ||
        !wcscmp(cls, L"WmCapShortcutChip") ||
        !wcscmp(cls, L"WallMotionChrome") || !wcscmp(cls, L"DynamicWallpaperWnd")) return TRUE;
    LONG_PTR ex = GetWindowLongPtrW(h, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return TRUE;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return TRUE;
    RECT r = {};
    GetWindowRect(h, &r);
    const int w = r.right - r.left, hg = r.bottom - r.top;
    if (w < 160 || hg < 90) return TRUE;
    WinEnt e;
    e.hwnd = h;
    e.title = title;
    g_wins.push_back(e);
    return TRUE;
}

// ---------------------------------------------------------------- 选区 overlay

RECT g_pickRect = {};
bool g_pickHas = false;
bool g_picking = false;
POINT g_pickStart = {};
POINT g_pickEnd = {};
HWND g_pickHwnd = nullptr;

LRESULT CALLBACK PickProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_LBUTTONDOWN:
        g_picking = true;
        g_pickStart = g_pickEnd = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        SetCapture(hw);
        InvalidateRect(hw, nullptr, TRUE);
        return 0;
    case WM_MOUSEMOVE:
        if (g_picking) {
            g_pickEnd = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            InvalidateRect(hw, nullptr, TRUE);
        }
        return 0;
    case WM_LBUTTONUP:
        if (g_picking) {
            g_picking = false;
            g_pickEnd = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ReleaseCapture();
            RECT rc = {std::min(g_pickStart.x, g_pickEnd.x), std::min(g_pickStart.y, g_pickEnd.y),
                       std::max(g_pickStart.x, g_pickEnd.x), std::max(g_pickStart.y, g_pickEnd.y)};
            if (rc.right - rc.left >= 24 && rc.bottom - rc.top >= 24) {
                g_pickRect = rc;
                g_pickHas = true;
                DestroyWindow(hw);
            } else {
                InvalidateRect(hw, nullptr, TRUE);
            }
        }
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) DestroyWindow(hw);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(hw, &ps);
        RECT cr = {};
        GetClientRect(hw, &cr);
        HBRUSH bg = CreateSolidBrush(RGB(0, 0, 0));
        FillRect(dc, &cr, bg);
        DeleteObject(bg);
        HPEN pen = CreatePen(PS_SOLID, 3, RGB(255, 255, 255));
        HGDIOBJ op = SelectObject(dc, pen);
        HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        if (g_picking) {
            RECT rc = {std::min(g_pickStart.x, g_pickEnd.x), std::min(g_pickStart.y, g_pickEnd.y),
                       std::max(g_pickStart.x, g_pickEnd.x), std::max(g_pickStart.y, g_pickEnd.y)};
            Rectangle(dc, rc.left, rc.top, rc.right, rc.bottom);
        }
        SelectObject(dc, ob);
        SelectObject(dc, op);
        DeleteObject(pen);
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, RGB(255, 255, 255));
        HFONT f = CreateFontW(-22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                              OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                              DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        HGDIOBJ of = SelectObject(dc, f);
        RECT tr = {0, 40, cr.right, 100};
        DrawTextW(dc, LStr(L"拖动鼠标框选要投屏的区域，按 Esc 取消", L"Drag to select the area to cast. Press Esc to cancel"),
                  -1, &tr, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
        SelectObject(dc, of);
        DeleteObject(f);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_DESTROY:
        if (g_pickHwnd == hw) g_pickHwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

bool PickScreenRegion(HWND owner) {
    static bool reg = false;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    if (!reg) {
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = PickProc;
        wc.hInstance = hi;
        wc.hCursor = LoadCursorW(nullptr, IDC_CROSS);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"WmCastPickOverlay";
        RegisterClassExW(&wc);
        reg = true;
    }
    const int sw = GetSystemMetrics(SM_CXSCREEN);
    const int sh = GetSystemMetrics(SM_CYSCREEN);
    g_pickHas = false;
    g_picking = false;
    HWND ov = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_LAYERED, L"WmCastPickOverlay",
                              L"", WS_POPUP | WS_VISIBLE, 0, 0, sw, sh,
                              owner && IsWindow(owner) ? GetAncestor(owner, GA_ROOT) : nullptr,
                              nullptr, hi, nullptr);
    if (!ov) return false;
    SetLayeredWindowAttributes(ov, 0, 120, LWA_ALPHA);
    g_pickHwnd = ov;
    if (owner) EnableWindow(owner, FALSE);
    SetForegroundWindow(ov);
    SetFocus(ov);
    MSG msg = {};
    while (IsWindow(ov) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner && IsWindow(owner)) {
        EnableWindow(owner, TRUE);
        SetForegroundWindow(owner);
    }
    return g_pickHas;
}

// ---------------------------------------------------------------- 局域网 / 网线直连自动发现（UDP 广播）

std::string Utf8FromWide(const std::wstring& w) {
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return "";
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}

std::wstring WideFromUtf8(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return L"";
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::wstring LocalHostName() {
    wchar_t buf[256] = {};
    DWORD n = 256;
    if (!GetComputerNameW(buf, &n)) return L"3A播控台";
    return buf;
}

std::vector<in_addr> LocalBroadcastAddrs() {
    std::vector<in_addr> out;
    ULONG len = 16000;
    std::vector<BYTE> buf(len);
    IP_ADAPTER_ADDRESSES* addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
    ULONG r = GetAdaptersAddresses(AF_INET,
        GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
        nullptr, addrs, &len);
    if (r == ERROR_BUFFER_OVERFLOW) {
        buf.resize(len);
        addrs = (IP_ADAPTER_ADDRESSES*)buf.data();
        r = GetAdaptersAddresses(AF_INET,
            GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr, addrs, &len);
    }
    if (r == NO_ERROR) {
        for (IP_ADAPTER_ADDRESSES* a = addrs; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;
            if (IsVirtualNetAdapter(a->Description)) continue;
            for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                const sockaddr_in* sin = (const sockaddr_in*)u->Address.lpSockaddr;
                const uint32_t ip = ntohl(sin->sin_addr.s_addr);
                if ((ip >> 24) == 127) continue;
                ULONG pl = u->OnLinkPrefixLength;
                if (pl == 0 || pl > 32) pl = 24;
                const uint32_t mask = (pl >= 32) ? 0xFFFFFFFFu : (0xFFFFFFFFu << (32 - pl));
                in_addr ba = {};
                ba.s_addr = htonl(ip | ~mask);
                bool dup = false;
                for (auto& e : out) if (e.s_addr == ba.s_addr) { dup = true; break; }
                if (!dup) out.push_back(ba);
            }
        }
    }
    in_addr all = {};
    all.s_addr = htonl(0xFFFFFFFFu);
    out.push_back(all);
    return out;
}

std::atomic<bool> g_discRun{false};
std::atomic<bool> g_uiVisible{false};
std::thread g_discThread;

void DiscoveryResponder() {
    EnsureWinsock();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return;
    BOOL reuse = TRUE;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));
    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons((u_short)kDefaultPort);
    if (bind(s, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(s);
        return;
    }
    char buf[256];
    while (g_discRun.load()) {
        fd_set rf;
        FD_ZERO(&rf);
        FD_SET(s, &rf);
        timeval tv = {0, 180000};
        int sel = select(0, &rf, nullptr, nullptr, &tv);
        if (sel <= 0) continue;
        sockaddr_in from = {};
        int fl = sizeof(from);
        int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        if (strncmp(buf, "WSC_DISCOVER_V1", 15) != 0) continue;
        if (!g_uiVisible.load()) continue;
        int port = g_activeSendPort.load();
        const bool casting = (g_sendRun.load() && port > 0);
        if (port <= 0) port = kDefaultPort;
        const std::string host = Utf8FromWide(LocalHostName());
        char rep[512];
        snprintf(rep, sizeof(rep), "WSC_SENDER|%lu|%d|%d|%s",
                 (unsigned long)GetCurrentProcessId(), port, casting ? 1 : 0, host.c_str());
        sendto(s, rep, (int)strlen(rep), 0, (sockaddr*)&from, fl);
    }
    closesocket(s);
}

void StartDiscoveryResponder() {
    if (g_discThread.joinable()) return;
    g_discRun.store(true);
    g_discThread = std::thread(DiscoveryResponder);
}

void StopDiscoveryResponder() {
    g_discRun.store(false);
    if (g_discThread.joinable()) g_discThread.join();
}

// ---------------------------------------------------------------- 控制窗口 UI（自绘现代化界面）

const wchar_t* kCastClass = L"WmCastWnd";
bool g_standalone = false;
bool g_autoRestart = true;      // 每次播控台结束后自动重启软件（cast.ini: auto_restart，默认开启）
bool g_skipRestartOnce = false; // 本次退出不重启（“彻底退出”/系统关机）
HFONT g_uiEditFont = nullptr;
HBRUSH g_uiEditBrush = nullptr;
HWND g_editRecvIp = nullptr;
HWND g_editRecvPort = nullptr;

int g_tabSel = 0;           // 0 发送 / 1 接收
int g_srcMode = 3;          // 0 整屏 / 1 窗口 / 2 区域 / 3 文件投屏（默认）
int g_wiredMode = 0;        // 有线投屏单独记录内容模式，避免与文件投屏冲突
int g_fileSel = -1;         // 选中文件在 g_castFileStore->files 中的下标
int g_fileSlide = 0;        // 选中文件的页码（从 0 开始）
int g_fileScroll = 0;
int g_fileHover = -1;
int g_libTab = 0;           // 左侧资源页签：0 本地文件 / 1 输入源(视频) / 2 素材组合(PPT) / 3 特效(已调样式)
std::wstring g_fileSearch;  // 素材搜索关键字
HWND g_editSearch = nullptr;
static void ReadSearchEditText(wchar_t* buf, int cap) {
    if (cap <= 0) return;
    buf[0] = 0;
    if (g_editSearch && IsWindow(g_editSearch)) {
        SendMessageW(g_editSearch, WM_GETTEXT, (WPARAM)(cap - 1), (LPARAM)buf);
    }
}
int g_previewMode = 0;      // 0 实时 / 1 预编（预编只改本机画面，点“实时”上屏）
CastStyle g_prevStyle;      // 预编草稿样式
uint64_t g_prevFileId = 0;
int g_prevSlide = 0;
int g_presetGroup = 0;      // 当前预案组 0..3
std::vector<uint64_t> g_groupSlots[4];  // 预案组 1..3 的槽位ID表（组0与素材库同步）
uint64_t g_groupSelId[4] = {0, 0, 0, 0};
int g_groupSlide[4] = {0, 0, 0, 0};
int g_showGuides = 1;       // 画布参考线 / 变换框
// 画布素材拖动/缩放状态（变换框命中，仅在 UI 线程访问）
RectF g_lastStageRect;
RectF g_lastDrawBox;
bool g_lastDrawn = false;
struct CanvasDragState {
    int mode = 0;            // 0 无 / 1 移动 / 2 拖手柄缩放
    int handle = 0;          // 0..7：左上 上中 右上 左中 右中 左下 下中 右下
    float startMouseX = 0, startMouseY = 0;
    CastStyle startStyle;
    RectF startBox, startStage;
    float startUnit = 1.0f;
};
CanvasDragState g_canvasDrag;
// 底部预案槽拖动换位状态
int g_slotDragFrom = -1;
int g_slotDragTarget = -1;
bool g_slotDragging = false;
int g_slotDragX = 0, g_slotDragY = 0;
int g_slotDragStartX = 0, g_slotDragStartY = 0;
int g_playlistRows = 2;     // 预案面板行数：2=18格 / 1=9格
int g_propTab = 0;          // 右侧面板页签：0 参数设置 / 1 播放进度
uint64_t g_mainFileId = 0;  // 主画面（切换自动回位）
std::atomic<bool> g_sendUiOn{false};
HBRUSH g_uiDarkBrush = nullptr;

void StepCastSlide(int dir);
bool ReturnToMainScreen(HWND hw, bool activateFocus);
bool CurrentIsMainFile();

// 本机窗口内的文件预览播放器（只在 UI 线程访问）
struct LocalCastPreview {
    uint64_t fileId = 0, rev = 0;
    int slide = -1, state = -1;
    std::unique_ptr<VideoPlayer> video;
    std::vector<BYTE> img;
    int iw = 0, ih = 0;
    std::wstring msg;
    uint64_t tick = 0;
    CastStyle style;
    std::wstring videoPath;
    double lastPos = 0.0;
    HWND winHwnd = nullptr;
    void Reset() {
        video.reset();
        img.clear(); iw = ih = 0;
        msg.clear();
        fileId = 0; rev = 0; slide = -1; state = -1;
        tick = 0;
        style = CastStyle();
        videoPath.clear();
        lastPos = 0.0;
        winHwnd = nullptr;
    }
};
LocalCastPreview g_localPrev;

void LocalPreviewRelease() {
    g_localPrev.Reset();
}

void LocalPreviewEnsure() {
    uint64_t id = 0, rev = 0;
    int state = 0, slide = 0, total = 1;
    FileKind kind = FK_OTHER;
    std::wstring name, err;
    std::vector<std::wstring> slides;
    CastStyle style;
    HWND hwnd = nullptr;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        const auto& files = g_castFileStore->files;
        if (!files.empty()) {
            if (g_fileSel < 0 || g_fileSel >= (int)files.size()) g_fileSel = 0;
            const CastFile& f = files[(size_t)g_fileSel];
            id = f.id; rev = f.rev; state = f.state; kind = f.kind;
            name = f.name; err = f.error;
            slides = f.slides;
            hwnd = f.srcHwnd;
            total = std::max(1, FileTotalSlides(f));
            slide = std::max(0, std::min(g_fileSlide, total - 1));
            style = g_previewMode ? g_prevStyle : f.style;
        }
    }
    if (id == g_localPrev.fileId && rev == g_localPrev.rev && slide == g_localPrev.slide &&
        state == g_localPrev.state) {
        g_localPrev.style = style;
        return;
    }
    g_localPrev.Reset();
    g_localPrev.fileId = id;
    g_localPrev.rev = rev;
    g_localPrev.slide = slide;
    g_localPrev.state = state;
    g_localPrev.style = style;
    g_localPrev.tick = GetTickCount64();
    g_localPrev.winHwnd = (kind == FK_WINDOW) ? hwnd : nullptr;
    if (id == 0) return;
    if (state == 0) {
        g_localPrev.msg = LStr(L"正在准备文件画面…", L"Preparing file preview…");
        return;
    }
    if (state != 1) {
        g_localPrev.msg = err.empty() ? LStr(L"无法预览此文件", L"Cannot preview this file") : err;
        return;
    }
    if (kind == FK_WINDOW) {
        if (!hwnd || !IsWindow(hwnd))
            g_localPrev.msg = LStr(L"窗口已关闭，请在输入源重新选择窗口投屏",
                                   L"Window closed; pick another window in Input Sources");
        return;
    }
    if (kind == FK_VIDEO) {
        const std::wstring path = slides.empty() ? std::wstring() : slides[0];
        g_localPrev.videoPath = path;
        g_localPrev.video.reset(new VideoPlayer());
        // 本机预览也解码音频：未播出时由预览出声；一旦开始播出，预览静音、副屏节目输出出声
        g_localPrev.video->SetAudioEnabled(true);
        g_localPrev.video->SetAudioVolume(style.volume);
        if (path.empty() || !g_localPrev.video->Open(path) || !g_localPrev.video->HasFrame()) {
            std::wstring e = g_localPrev.video->Error();
            g_localPrev.video.reset();
            g_localPrev.msg = e.empty() ? LStr(L"无法播放此视频（缺少解码器或文件损坏）",
                                              L"Cannot play this video (codec missing or file corrupted)") : e;
        }
        return;
    }
    if (slides.empty()) {
        g_localPrev.msg = LStr(L"文件没有可显示的内容", L"No displayable content in this file");
        return;
    }
    const std::wstring& path = slides[(size_t)std::min(slide, (int)slides.size() - 1)];
    if (!LoadImageFitWIC(path, 960, 540, g_localPrev.img, g_localPrev.iw, g_localPrev.ih)) {
        g_localPrev.msg = LStr(L"无法读取文件画面", L"Cannot read this file's image");
    }
}

void LocalPreviewTick() {
    LocalPreviewEnsure();
    if (g_localPrev.winHwnd) {
        const ULONGLONG now = GetTickCount64();
        if (now - g_localPrev.tick < 40 && !g_localPrev.img.empty()) return;
        g_localPrev.tick = now;
        if (!IsWindow(g_localPrev.winHwnd)) {
            g_localPrev.img.clear(); g_localPrev.iw = g_localPrev.ih = 0;
            g_localPrev.msg = LStr(L"窗口已关闭，请在输入源重新选择窗口投屏",
                                   L"Window closed; pick another window in Input Sources");
            return;
        }
        CapturedFrame cap;
        std::wstring note;
        if (GrabSource(1, g_localPrev.winHwnd, RECT{}, cap, note) && cap.w > 0 && cap.h > 0) {
            g_localPrev.img = std::move(cap.bgra);
            g_localPrev.iw = cap.w;
            g_localPrev.ih = cap.h;
            g_localPrev.msg.clear();
        } else if (g_localPrev.img.empty()) {
            g_localPrev.msg = note.empty() ? LStr(L"无法抓取窗口画面", L"Cannot capture this window") : note;
        }
        return;
    }
    if (g_localPrev.video && g_localPrev.video->IsOpen())
        g_localPrev.video->SetAudioVolume(g_sendUiOn.load() ? 0 : g_localPrev.style.volume);
    if (!g_localPrev.video || !g_localPrev.video->IsOpen() || !g_localPrev.video->HasFrame()) return;
    const ULONGLONG now = GetTickCount64();
    double dt = (g_localPrev.tick && now > g_localPrev.tick) ? (double)(now - g_localPrev.tick) / 1000.0 : 0.0;
    g_localPrev.tick = now;
    if (dt > 0.0 && !g_progPaused.load()) {
        const CastStyle& st = g_localPrev.style;
        const double speed = std::max(25, std::min(200, st.speedPct)) / 100.0;
        g_localPrev.video->Advance(dt * speed);
        const double dur = g_localPrev.video->Duration();
        const double pos = g_localPrev.video->Position();
        if (dur > 0.05) {
            double trimEnd = dur;
            if (st.trimEnabled) trimEnd = dur * (double)std::max(10, std::min(100, st.trimEndPct)) / 100.0;
            const bool nearEnd = (pos >= trimEnd - 0.08) || (pos > trimEnd + 0.02);
            if (nearEnd && (st.trimEnabled || st.loopOnce || st.endAutoNext)) {
                if (st.endAutoNext) {
                    if (!CurrentIsMainFile() && ReturnToMainScreen(g_hwnd, true)) return;
                    StepCastSlide(1);
                    return;
                }
                if (st.trimEnabled) {
                    g_localPrev.Reset();   // 裁剪区间循环：回到片段起点
                    return;
                }
                if (st.loopOnce) {
                    g_progPaused.store(true);
                    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
                    return;
                }
            }
            if (g_localPrev.lastPos > dur * 0.5 && pos + 0.05 < g_localPrev.lastPos) {
                if (st.endAutoNext) {
                    g_localPrev.lastPos = 0.0;
                    if (!CurrentIsMainFile() && ReturnToMainScreen(g_hwnd, true)) return;
                    StepCastSlide(1);
                    return;
                }
                if (st.loopOnce) {
                    g_progPaused.store(true);
                    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
                }
            }
        }
        g_localPrev.lastPos = pos;
    }
}
int g_winSel = -1;          // 选中的窗口在 g_wins 中的下标
int g_winHover = -1;
int g_winScroll = 0;
int g_hot = 0;              // 鼠标悬停控件
int g_press = 0;            // 按下的控件
int g_devSel = -1;
int g_devHover = -1;
int g_devScroll = 0;
bool g_searching = false;
bool g_trackingMouse = false;
std::wstring g_localAddr;
std::wstring g_recvStatus;
DWORD g_copyFlashUntil = 0;
DWORD g_recvFlashUntil = 0;
RECT g_region = {};
bool g_regionSet = false;

struct DiscDev {
    std::wstring name;
    std::wstring ip;
    int port = kDefaultPort;
    bool casting = false;
    unsigned long pidTag = 0;
};
std::vector<DiscDev> g_devs;

// ---------------------------------------------------------------- 有线投屏（HDMI / Type-C / DP 直连电视、投影仪）
struct WiredMon {
    RECT rc = {};
    HMONITOR hmon = nullptr;
    std::wstring name;
    std::wstring device;
};
std::vector<WiredMon> g_mons;       // 仅列出外接显示器（扩展屏：电视 / 投影仪 / 外接屏）
int g_monSel = -1;
int g_monHover = -1;
int g_monScroll = 0;
bool g_wiredOn = false;
std::wstring g_wiredStatus;
std::wstring g_wiredMonName;

std::atomic<bool> g_wiredRun{false};
std::thread g_wiredThread;
std::mutex g_wiredSrcMu;
int g_wiredSrcType = 0;
HWND g_wiredSrcHwnd = nullptr;
RECT g_wiredSrcRegion = {};
std::mutex g_wiredFrameMu;
std::vector<BYTE> g_wiredFrame;
int g_wiredFW = 0, g_wiredFH = 0;
uint64_t g_wiredSeq = 0;

const wchar_t* kMirrorClass = L"WmCastMirror";
HWND g_mirrorHwnd = nullptr;
std::vector<BYTE> g_mirrorFront;
int g_mirrorW = 0, g_mirrorH = 0;
uint64_t g_mirrorSeenSeq = 0;
const UINT kMsgWiredStop = WM_APP + 77;

void RefreshMonitors();
void UpdateWiredSource();
bool StartWiredCast(HWND hw);
void StopWiredCast();

inline Gp::Color Clr(int a, int r, int g, int b) { return Gp::Color((BYTE)a, (BYTE)r, (BYTE)g, (BYTE)b); }

void RoundPath(Gp::GraphicsPath& path, float x, float y, float w, float h, float r) {
    if (r > w * 0.5f) r = w * 0.5f;
    if (r > h * 0.5f) r = h * 0.5f;
    if (r < 0.5f) r = 0.5f;
    const float d = r * 2.0f;
    path.AddArc(x, y, d, d, 180, 90);
    path.AddArc(x + w - d, y, d, d, 270, 90);
    path.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    path.AddArc(x, y + h - d, d, d, 90, 90);
    path.CloseFigure();
}

void FillRound(Gp::Graphics& g, float x, float y, float w, float h, float r, const Gp::Color& c) {
    Gp::GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    Gp::SolidBrush br(c);
    g.FillPath(&br, &p);
}

void StrokeRound(Gp::Graphics& g, float x, float y, float w, float h, float r, const Gp::Color& c, float width = 1.0f) {
    Gp::GraphicsPath p;
    RoundPath(p, x + width * 0.5f, y + width * 0.5f, w - width, h - width, r);
    Gp::Pen pen(c, width);
    g.DrawPath(&pen, &p);
}

void FillRoundGrad(Gp::Graphics& g, float x, float y, float w, float h, float r, Gp::Color c1, Gp::Color c2) {
    Gp::GraphicsPath p;
    RoundPath(p, x, y, w, h, r);
    Gp::LinearGradientBrush br(Gp::PointF(x, y), Gp::PointF(x + w, y + h), c1, c2);
    g.FillPath(&br, &p);
}

void UiText(Gp::Graphics& g, const std::wstring& s, float x, float y, float w, float h, float px,
            bool bold, const Gp::Color& c, int align = 0, bool middle = true) {
    if (s.empty()) return;
    Gp::Font f(L"Microsoft YaHei UI", px, bold ? Gp::FontStyleBold : Gp::FontStyleRegular, Gp::UnitPixel);
    Gp::StringFormat sf;
    sf.SetFormatFlags(Gp::StringFormatFlagsNoWrap);
    sf.SetAlignment(align == 0 ? Gp::StringAlignmentNear : (align == 1 ? Gp::StringAlignmentCenter : Gp::StringAlignmentFar));
    sf.SetLineAlignment(middle ? Gp::StringAlignmentCenter : Gp::StringAlignmentNear);
    sf.SetTrimming(Gp::StringTrimmingEllipsisCharacter);
    Gp::SolidBrush br(c);
    g.DrawString(s.c_str(), (int)s.size(), &f, RectF(x, y, w, h), &sf, &br);
}

void UiTextMulti(Gp::Graphics& g, const std::wstring& s, float x, float y, float w, float h, float px,
                 bool bold, const Gp::Color& c, int align = 1) {
    if (s.empty()) return;
    Gp::Font f(L"Microsoft YaHei UI", px, bold ? Gp::FontStyleBold : Gp::FontStyleRegular, Gp::UnitPixel);
    Gp::StringFormat sf;
    sf.SetAlignment(align == 0 ? Gp::StringAlignmentNear : (align == 1 ? Gp::StringAlignmentCenter : Gp::StringAlignmentFar));
    sf.SetLineAlignment(Gp::StringAlignmentCenter);
    Gp::SolidBrush br(c);
    g.DrawString(s.c_str(), (int)s.size(), &f, RectF(x, y, w, h), &sf, &br);
}

void DrawCastGlyph(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.6f, sz * 0.075f));
    pen.SetLineJoin(Gp::LineJoinRound);
    pen.SetStartCap(Gp::LineCapRound);
    pen.SetEndCap(Gp::LineCapRound);
    const float sw = sz * 0.82f, sh = sz * 0.56f;
    const float sx = cx - sw * 0.5f, sy = cy - sh * 0.56f;
    Gp::GraphicsPath p;
    RoundPath(p, sx, sy, sw, sh, sz * 0.09f);
    g.DrawPath(&pen, &p);
    g.DrawLine(&pen, cx - sw * 0.14f, sy + sh + sz * 0.14f, cx + sw * 0.14f, sy + sh + sz * 0.14f);
    g.DrawLine(&pen, cx, sy + sh, cx, sy + sh + sz * 0.14f);
    // 左下角投屏弧线
    const float ax = sx + sw * 0.18f, ay = sy + sh * 0.95f;
    Gp::SolidBrush b(c);
    g.FillEllipse(&b, ax - sz * 0.055f, ay - sz * 0.055f, sz * 0.11f, sz * 0.11f);
    Gp::Pen ap(c, std::max(1.3f, sz * 0.06f));
    ap.SetStartCap(Gp::LineCapRound);
    ap.SetEndCap(Gp::LineCapRound);
    g.DrawArc(&ap, ax - sz * 0.26f, ay - sz * 0.26f, sz * 0.52f, sz * 0.52f, 285, 72);
    g.DrawArc(&ap, ax - sz * 0.40f, ay - sz * 0.40f, sz * 0.80f, sz * 0.80f, 285, 55);
}

void DrawMonitorIcon(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.8f, sz * 0.06f));
    pen.SetLineJoin(Gp::LineJoinRound);
    Gp::GraphicsPath p;
    RoundPath(p, cx - sz * 0.42f, cy - sz * 0.34f, sz * 0.84f, sz * 0.56f, sz * 0.09f);
    g.DrawPath(&pen, &p);
    g.DrawLine(&pen, cx, cy + sz * 0.22f, cx, cy + sz * 0.37f);
    g.DrawLine(&pen, cx - sz * 0.2f, cy + sz * 0.37f, cx + sz * 0.2f, cy + sz * 0.37f);
}

void DrawWindowIcon(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.8f, sz * 0.06f));
    pen.SetLineJoin(Gp::LineJoinRound);
    Gp::GraphicsPath p;
    RoundPath(p, cx - sz * 0.40f, cy - sz * 0.34f, sz * 0.80f, sz * 0.68f, sz * 0.09f);
    g.DrawPath(&pen, &p);
    g.DrawLine(&pen, cx - sz * 0.40f, cy - sz * 0.14f, cx + sz * 0.40f, cy - sz * 0.14f);
    Gp::SolidBrush b(c);
    g.FillEllipse(&b, cx - sz * 0.32f, cy - sz * 0.28f, sz * 0.08f, sz * 0.08f);
    g.FillEllipse(&b, cx - sz * 0.20f, cy - sz * 0.28f, sz * 0.08f, sz * 0.08f);
}

void DrawCropIcon(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.8f, sz * 0.06f));
    pen.SetLineJoin(Gp::LineJoinRound);
    const float h = sz * 0.34f;
    g.DrawLine(&pen, cx - h, cy - h * 0.55f, cx - h, cy + h * 0.55f);
    g.DrawLine(&pen, cx - h, cy + h * 0.55f, cx + h * 0.4f, cy + h * 0.55f);
    g.DrawLine(&pen, cx - h * 0.55f, cy - h, cx + h, cy - h);
    g.DrawLine(&pen, cx + h, cy - h, cx + h, cy + h * 0.4f);
    g.DrawLine(&pen, cx - h * 0.35f, cy, cx + h * 0.35f, cy);
}

void DrawFileKindIcon(Gp::Graphics& g, float cx, float cy, float sz, int kind, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.6f, sz * 0.075f));
    pen.SetLineJoin(Gp::LineJoinRound);
    pen.SetStartCap(Gp::LineCapRound);
    pen.SetEndCap(Gp::LineCapRound);
    Gp::SolidBrush br(c);
    if (kind == 5) {   // 窗口投屏：显示器
        const float mw = sz * 0.46f, mh = sz * 0.32f;
        Gp::GraphicsPath mon;
        RoundPath(mon, cx - mw, cy - mh - sz * 0.05f, mw * 2.0f, mh * 1.6f, sz * 0.08f);
        g.DrawPath(&pen, &mon);
        g.DrawLine(&pen, cx, cy + mh * 0.55f, cx, cy + mh * 0.92f);
        g.DrawLine(&pen, cx - mw * 0.48f, cy + mh * 0.95f, cx + mw * 0.48f, cy + mh * 0.95f);
        return;
    }
    const float hw = sz * 0.34f, hh = sz * 0.42f;
    Gp::GraphicsPath page;
    page.AddLine(cx - hw, cy - hh, cx + hw * 0.28f, cy - hh);
    page.AddLine(cx + hw * 0.28f, cy - hh, cx + hw, cy - hh * 0.42f);
    page.AddLine(cx + hw, cy - hh * 0.42f, cx + hw, cy + hh);
    page.AddLine(cx + hw, cy + hh, cx - hw, cy + hh);
    page.CloseFigure();
    g.DrawPath(&pen, &page);
    g.DrawLine(&pen, cx + hw * 0.28f, cy - hh, cx + hw * 0.28f, cy - hh * 0.42f);
    g.DrawLine(&pen, cx + hw * 0.28f, cy - hh * 0.42f, cx + hw, cy - hh * 0.42f);
    if (kind == 0) {   // 图片：小山 + 太阳
        g.DrawLine(&pen, cx - hw * 0.62f, cy + hh * 0.52f, cx - hw * 0.16f, cy + hh * 0.04f);
        g.DrawLine(&pen, cx - hw * 0.16f, cy + hh * 0.04f, cx + hw * 0.20f, cy + hh * 0.42f);
        g.DrawLine(&pen, cx + hw * 0.20f, cy + hh * 0.42f, cx + hw * 0.62f, cy + hh * 0.10f);
        g.FillEllipse(&br, cx + hw * 0.16f, cy - hh * 0.10f, sz * 0.11f, sz * 0.11f);
    } else if (kind == 1) {   // 视频：播放三角
        Gp::PointF tri[3] = {
            Gp::PointF(cx - hw * 0.22f, cy - hh * 0.34f),
            Gp::PointF(cx - hw * 0.22f, cy + hh * 0.34f),
            Gp::PointF(cx + hw * 0.40f, cy)
        };
        g.FillPolygon(&br, tri, 3);
    } else if (kind == 2) {   // PPT：柱状图
        const float bw = sz * 0.10f;
        g.FillRectangle(&br, cx - hw * 0.44f, cy + hh * 0.12f, bw, hh * 0.34f);
        g.FillRectangle(&br, cx - hw * 0.12f, cy - hh * 0.10f, bw, hh * 0.56f);
        g.FillRectangle(&br, cx + hw * 0.20f, cy - hh * 0.30f, bw, hh * 0.76f);
    } else {                  // 其它文档：文字线
        g.DrawLine(&pen, cx - hw * 0.56f, cy - hh * 0.02f, cx + hw * 0.56f, cy - hh * 0.02f);
        g.DrawLine(&pen, cx - hw * 0.56f, cy + hh * 0.30f, cx + hw * 0.30f, cy + hh * 0.30f);
    }
}

void DrawCopyIcon(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.5f, sz * 0.075f));
    pen.SetLineJoin(Gp::LineJoinRound);
    Gp::GraphicsPath p1, p2;
    RoundPath(p1, cx - sz * 0.36f, cy - sz * 0.34f, sz * 0.58f, sz * 0.66f, sz * 0.1f);
    RoundPath(p2, cx - sz * 0.10f, cy - sz * 0.16f, sz * 0.46f, sz * 0.52f, sz * 0.1f);
    g.DrawPath(&pen, &p1);
    g.DrawPath(&pen, &p2);
}

void DrawSearchIcon(Gp::Graphics& g, float cx, float cy, float sz, const Gp::Color& c) {
    Gp::Pen pen(c, std::max(1.7f, sz * 0.09f));
    pen.SetStartCap(Gp::LineCapRound);
    pen.SetEndCap(Gp::LineCapRound);
    g.DrawEllipse(&pen, cx - sz * 0.36f, cy - sz * 0.36f, sz * 0.6f, sz * 0.6f);
    g.DrawLine(&pen, cx + sz * 0.15f, cy + sz * 0.15f, cx + sz * 0.42f, cy + sz * 0.42f);
}

// ------------------------------------------------ 布局（纯函数，绘制与命中测试共用）

struct CastUiLayout {
    float W = 0, H = 0, pad = 22.0f;
};

CastUiLayout UiLay(int W, int H) {
    CastUiLayout l;
    l.W = (float)std::max(480, W);
    l.H = (float)std::max(420, H);
    return l;
}

RectF TabRect(int i, const CastUiLayout& l) {
    const float tw = 102.0f, th = 34.0f, gap = 8.0f;
    const float startX = l.W - l.pad - (tw * 3.0f + gap * 2.0f);
    return RectF(startX + i * (tw + gap), 18.0f, tw, th);
}

RectF ModeRect(int i, const CastUiLayout& l) {
    const float gap = 10.0f;
    const float total = l.W - l.pad * 2.0f;
    const float cw = (total - gap * 3.0f) / 4.0f;
    // 播控台布局：内容源切换压成紧凑一排，给下方节目画布/素材库/播放列表留出空间
    return RectF(l.pad + i * (cw + gap), 84.0f, cw, 58.0f);
}

const float kCastMenuH = 30.0f;
const float kCastToolH = 42.0f;
const float kCastStatusH = 24.0f;

float CastPlaylistH(const CastUiLayout& l) {
    if (g_playlistRows <= 1) return 132.0f;
    return std::max(176.0f, std::min(248.0f, l.H * 0.31f));
}
float CastWorkY(const CastUiLayout&) { return kCastMenuH + kCastToolH; }
float CastWorkH(const CastUiLayout& l) { return std::max(120.0f, l.H - CastWorkY(l) - kCastStatusH - CastPlaylistH(l)); }
float CastLeftW(const CastUiLayout& l) { return std::max(188.0f, std::min(256.0f, l.W * 0.215f)); }
float CastRightW(const CastUiLayout& l) { if (l.W < 820.0f) return 0.0f; return std::max(210.0f, std::min(280.0f, l.W * 0.235f)); }

RectF ToolbarRect(const CastUiLayout& l) { return RectF(0.0f, kCastMenuH, l.W, kCastToolH); }
RectF SendPanelRect(const CastUiLayout& l) { return RectF(0.0f, CastWorkY(l), l.W, CastWorkH(l)); }
RectF LeftPanelRect(const CastUiLayout& l) { return RectF(0.0f, CastWorkY(l), CastLeftW(l), CastWorkH(l)); }
RectF RightPanelRect(const CastUiLayout& l) { const float w = CastRightW(l); return RectF(l.W - w, CastWorkY(l), w, CastWorkH(l)); }
RectF CenterPanelRect(const CastUiLayout& l) {
    const float lw = CastLeftW(l), rw = CastRightW(l);
    return RectF(lw, CastWorkY(l), std::max(160.0f, l.W - lw - rw), CastWorkH(l));
}
RectF PlaylistPanelRect(const CastUiLayout& l) {
    const float h = CastPlaylistH(l);
    return RectF(0.0f, l.H - kCastStatusH - h, l.W, h);
}
RectF StatusBarRect(const CastUiLayout& l) { return RectF(0.0f, l.H - kCastStatusH, l.W, kCastStatusH); }

RectF SendBtnRect(const CastUiLayout& l) {
    return RectF(l.W - 12.0f - 142.0f, kCastMenuH + 7.0f, 142.0f, 28.0f);
}
RectF ConnCardRect(const CastUiLayout& l) { return RectF(l.pad, l.H - 76.0f, 10.0f, 10.0f); }
RectF CopyBtnRect(const CastUiLayout& l) {
    return RectF(l.W - 8.0f - 54.0f, l.H - kCastStatusH + 3.0f, 48.0f, 18.0f);
}
RectF RefreshBtnRect(const CastUiLayout& l) { return RectF(l.W - 110.0f, 36.0f, 96.0f, 28.0f); }
RectF WinListRect(const CastUiLayout& l) { const RectF p = SendPanelRect(l); return RectF(p.X + 12.0f, p.Y + 46.0f, std::min(p.Width - 24.0f, 400.0f), p.Height - 90.0f); }
RectF RegionPickBtnRect(const CastUiLayout& l) { const RectF p = SendPanelRect(l); return RectF(p.X + p.Width * 0.5f - 72.0f, p.Y + p.Height - 96.0f, 144.0f, 36.0f); }
RectF FileAddBtnRect(const CastUiLayout& l) { return RectF(12.0f, kCastMenuH + 7.0f, 100.0f, 28.0f); }
RectF FileClearBtnRect(const CastUiLayout& l) { return RectF(118.0f, kCastMenuH + 7.0f, 62.0f, 28.0f); }
RectF BinPlusRect(const CastUiLayout& l) {
    const float lw = CastLeftW(l);
    return RectF(lw - 34.0f, CastWorkY(l) + 64.0f, 26.0f, 26.0f);
}
RectF FileListRect(const CastUiLayout& l) {
    const float lw = CastLeftW(l);
    const float y = CastWorkY(l) + 100.0f;
    return RectF(6.0f, y, lw - 12.0f, std::max(30.0f, CastWorkH(l) - 100.0f - 6.0f));
}
RectF FileInspectorRect(const CastUiLayout& l) { return RightPanelRect(l); }
RectF FilePreviewRect(const CastUiLayout& l) {
    const RectF c = CenterPanelRect(l);
    return RectF(c.X, c.Y + 30.0f, c.Width, std::max(60.0f, c.Height - 30.0f - 42.0f));
}
RectF FileTimelineRect(const CastUiLayout& l) { return PlaylistPanelRect(l); }
RectF TransportRect(const CastUiLayout& l) {
    const RectF c = CenterPanelRect(l);
    return RectF(c.X, c.Y + c.Height - 42.0f, c.Width, 42.0f);
}
RectF PlayBtnRect(const CastUiLayout& l) {
    const RectF t = TransportRect(l);
    const float gx = t.X + t.Width * 0.5f;
    return RectF(gx - 26.0f, t.Y + 7.0f, 36.0f, 28.0f);
}
RectF FilePrevBtnRect(const CastUiLayout& l) {
    const RectF p = PlayBtnRect(l);
    return RectF(p.X - 38.0f, p.Y, 30.0f, 28.0f);
}
RectF FileNextBtnRect(const CastUiLayout& l) {
    const RectF p = PlayBtnRect(l);
    return RectF(p.X + p.Width + 4.0f, p.Y, 30.0f, 28.0f);
}
RectF SlotRect(int i, const CastUiLayout& l) {
    const RectF pl = PlaylistPanelRect(l);
    const float gx = pl.X + 8.0f, gy = pl.Y + 38.0f;
    const float gw = pl.Width - 16.0f, gh = pl.Height - 38.0f - 8.0f;
    const int cols = 9, rows = std::max(1, g_playlistRows);
    const float gap = 4.0f;
    const float cw = (gw - gap * (cols - 1)) / cols;
    const float ch = (gh - gap * (rows - 1)) / rows;
    const int col = i % cols, row = i / cols;
    return RectF(gx + col * (cw + gap), gy + row * (ch + gap), cw, ch);
}
// 预案槽右上角“删除素材”按钮区域
RectF SlotDeleteRect(int i, const CastUiLayout& l) {
    const RectF sr = SlotRect(i, l);
    const float sz = std::min(18.0f, std::max(13.0f, sr.Width * 0.2f));
    return RectF(sr.X + sr.Width - sz - 3.0f, sr.Y + 3.0f, sz, sz);
}
RectF MenuBtnRect(int i, const CastUiLayout&) { return RectF(150.0f + i * 48.0f, 0.0f, 46.0f, kCastMenuH); }
RectF LibTabRect(int i, const CastUiLayout& l) {
    const RectF lp = LeftPanelRect(l);
    const float tw = lp.Width / 4.0f;
    return RectF(lp.X + i * tw, lp.Y + 32.0f, tw, 25.0f);
}
RectF SearchBoxRect(const CastUiLayout& l) {
    const RectF lp = LeftPanelRect(l);
    return RectF(lp.X + 8.0f, lp.Y + 65.0f, lp.Width - 44.0f, 25.0f);
}
RectF PlaylistGridBtnRect(const CastUiLayout& l) {
    const RectF pl = PlaylistPanelRect(l);
    return RectF(pl.X + 4.0f, pl.Y + 2.0f, 28.0f, 30.0f);
}
RectF PlaylistPlusBtnRect(const CastUiLayout& l) {
    const RectF pl = PlaylistPanelRect(l);
    return RectF(pl.X + 30.0f, pl.Y + 2.0f, 24.0f, 30.0f);
}
RectF PresetTabRect(int g, const CastUiLayout& l) {
    const RectF pl = PlaylistPanelRect(l);
    const float atx = pl.X + 58.0f;
    if (g == 0) return RectF(atx, pl.Y + 3.0f, 104.0f, 31.0f);
    return RectF(atx + 104.0f + (g - 1) * 94.0f, pl.Y + 1.0f, 90.0f, 33.0f);
}
RectF LiveTabRect(const CastUiLayout& l) {
    const RectF cp = CenterPanelRect(l);
    return RectF(cp.X + 2.0f, cp.Y, 62.0f, 30.0f);
}
RectF PreviewTabRect(const CastUiLayout& l) {
    const RectF cp = CenterPanelRect(l);
    return RectF(cp.X + 64.0f, cp.Y, 62.0f, 30.0f);
}
RectF TransportMonBtnRect(const CastUiLayout& l) {
    const RectF tr = TransportRect(l);
    return RectF(tr.X + 4.0f, tr.Y + 5.0f, 34.0f, 30.0f);
}
RectF TransportPptBtnRect(const CastUiLayout& l) {
    const RectF tr = TransportRect(l);
    return RectF(tr.X + tr.Width - 8.0f - 44.0f - 4.0f - 38.0f, tr.Y + 9.0f, 38.0f, 24.0f);
}
RectF TransportSpdBtnRect(const CastUiLayout& l) {
    const RectF tr = TransportRect(l);
    return RectF(tr.X + tr.Width - 8.0f - 44.0f, tr.Y + 9.0f, 44.0f, 24.0f);
}
RectF PropTabRect(int i, const CastUiLayout& l) {
    const RectF ip = RightPanelRect(l);
    const float halfW = ip.Width * 0.5f;
    return RectF(ip.X + i * halfW, ip.Y + 32.0f, halfW, 24.0f);
}
RectF RecvPanelRect(const CastUiLayout& l) {
    return RectF(l.pad, 74.0f, l.W - l.pad * 2.0f, l.H - 74.0f - 18.0f);
}

RectF SearchBtnRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    return RectF(p.X + p.Width - 138.0f, p.Y + 14.0f, 122.0f, 38.0f);
}

RectF DevListRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    return RectF(p.X + 16.0f, p.Y + 104.0f, p.Width - 32.0f, p.Height - 104.0f - 160.0f);
}

RectF RecvIpFieldRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    return RectF(p.X + 96.0f, p.Y + p.Height - 124.0f, 192.0f, 36.0f);
}

RectF RecvPortFieldRect(const CastUiLayout& l) {
    const RectF ip = RecvIpFieldRect(l);
    return RectF(ip.X + ip.Width + 24.0f, ip.Y, 82.0f, 36.0f);
}

RectF RecvConnectBtnRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    return RectF(p.X + p.Width - 18.0f - 172.0f, p.Y + p.Height - 68.0f, 172.0f, 44.0f);
}

RectF WiredRefreshBtnRect(const CastUiLayout& l) {
    return SearchBtnRect(l);
}

RectF WiredExtendBtnRect(const CastUiLayout& l) {
    const RectF r = SearchBtnRect(l);
    return RectF(r.X - 10.0f - 112.0f, r.Y, 112.0f, r.Height);
}

RectF MonListRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    const float h = std::max(92.0f, std::min(150.0f, p.Height * 0.235f));
    return RectF(p.X + 16.0f, p.Y + 78.0f, p.Width - 32.0f, h);
}

int MonListVisibleRows(const CastUiLayout& l) {
    const RectF r = MonListRect(l);
    return std::max(1, (int)((r.Height - 4.0f) / 46.0f));
}

RectF WiredModeRect(int i, const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    const float gap = 12.0f;
    const float cw = (p.Width - 32.0f - gap * 2.0f) / 3.0f;
    const RectF ml = MonListRect(l);
    return RectF(p.X + 16.0f + i * (cw + gap), ml.Y + ml.Height + 32.0f, cw, 62.0f);
}

RectF WiredDetailRect(const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    const RectF m = WiredModeRect(0, l);
    const float top = m.Y + m.Height + 10.0f;
    const float bottom = p.Y + p.Height - 68.0f;
    return RectF(p.X + 16.0f, top, p.Width - 32.0f, std::max(40.0f, bottom - top));
}

RectF WiredWinRefreshRect(const CastUiLayout& l) {
    const RectF d = WiredDetailRect(l);
    return RectF(d.X + d.Width - 90.0f, d.Y + 1.0f, 90.0f, 28.0f);
}

RectF WiredWinListRect(const CastUiLayout& l) {
    const RectF d = WiredDetailRect(l);
    return RectF(d.X, d.Y + 34.0f, d.Width, std::max(20.0f, d.Height - 34.0f));
}

int WiredWinVisibleRows(const CastUiLayout& l) {
    const RectF r = WiredWinListRect(l);
    return std::max(1, (int)((r.Height - 4.0f) / 38.0f));
}

RectF WiredRegionPickBtnRect(const CastUiLayout& l) {
    const RectF d = WiredDetailRect(l);
    return RectF(d.X + d.Width * 0.5f - 72.0f, d.Y + d.Height - 42.0f, 144.0f, 34.0f);
}

RectF WiredStartBtnRect(const CastUiLayout& l) {
    return RecvConnectBtnRect(l);
}

bool FRHit(const RectF& r, int x, int y) {
    return x >= r.X && x < r.X + r.Width && y >= r.Y && y < r.Y + r.Height;
}

// 右侧属性面板可交互控件位置（与 DrawSendPage 的行距保持一致）
struct CastPropsCtrl {
    bool layerVis = false; RectF layerBtn[4];
    bool mainVis = false, playStartVis = false, trimCbVis = false, playModeVis = false, endModeVis = false;
    bool speedVis = false, volumeVis = false, posVis = false, sizeVis = false, rotateVis = false;
    bool opacityVis = false, blendVis = false, keepVis = false, alphaCbVis = false;
    RectF mainArea, playStartArea, trimCbArea, playModeBox, endModeBox;
    RectF speedTrack, volumeTrack, posXBox, posYBox, sizeWBox, sizeHBox;
    RectF rotateBox, rotateReset, opacityTrack, blendBox, keepArea, alphaCbArea;
    bool moreVis[6] = {}; RectF moreRow[6]; int moreCount = 0;
    bool trimTrackVis = false; RectF trimTrack;   // “播放进度”页的时间裁剪滑轨
};

CastPropsCtrl GetCastPropsCtrl(const CastUiLayout& l) {
    CastPropsCtrl c;
    if (CastRightW(l) < 60.0f) return c;
    const RectF ip = RightPanelRect(l);
    const float px = ip.X + 10.0f;
    const float pw = ip.Width - 20.0f;
    const float bottom = ip.Y + ip.Height - 6.0f;
    float y = ip.Y + 65.0f;
    y += 20.0f;                       // 媒体名称
    const float layerY = y;
    if (layerY + 18.0f <= bottom) {
        c.layerVis = true;
        for (int i = 0; i < 4; ++i) c.layerBtn[i] = RectF(px + 62.0f + i * 19.0f, layerY, 17.0f, 18.0f);
    }
    y += 18.0f;
    y += 2.0f;                        // 分隔线
    if (y + 19.0f > bottom) return c; // “基础”分组未显示
    y += 17.0f;                       // 基础标题
    const float mainY = y; y += 17.0f;
    const float playStartY = y; y += 17.0f;
    const float trimCbY = y; y += 17.0f;
    const float playModeY = y; y += 21.0f;
    const float endModeY = y; y += 21.0f;
    const float speedY = y; y += 21.0f;
    const float volumeY = y; y += 21.0f;
    const float posY = y; y += 20.0f;
    const float sizeY = y; y += 20.0f;
    const float rotY = y; y += 20.0f;
    const float opacityY = y; y += 21.0f;
    const float blendY = y; y += 21.0f;
    const float keepY = y; y += 17.0f;
    const float alphaY = y; y += 17.0f;
    const float sx = px + 62.0f;
    const float sw = std::max(26.0f, pw - 62.0f - 42.0f);
    const float fw2 = (pw - 62.0f - 4.0f) * 0.5f;
    if (mainY + 17.0f <= bottom) { c.mainVis = true; c.mainArea = RectF(px, mainY, pw, 17.0f); }
    if (playStartY + 17.0f <= bottom) { c.playStartVis = true; c.playStartArea = RectF(px, playStartY, pw, 17.0f); }
    if (trimCbY + 17.0f <= bottom) { c.trimCbVis = true; c.trimCbArea = RectF(px, trimCbY, pw, 17.0f); }
    if (playModeY + 21.0f <= bottom) { c.playModeVis = true; c.playModeBox = RectF(px + 68.0f, playModeY, pw - 68.0f, 21.0f); }
    if (endModeY + 21.0f <= bottom) { c.endModeVis = true; c.endModeBox = RectF(px + 68.0f, endModeY, pw - 68.0f, 21.0f); }
    if (speedY + 21.0f <= bottom) { c.speedVis = true; c.speedTrack = RectF(sx, speedY, sw, 21.0f); }
    if (volumeY + 21.0f <= bottom) { c.volumeVis = true; c.volumeTrack = RectF(sx, volumeY, sw, 21.0f); }
    if (posY + 20.0f <= bottom) {
        c.posVis = true;
        c.posXBox = RectF(sx, posY, fw2, 20.0f);
        c.posYBox = RectF(sx + fw2 + 4.0f, posY, fw2, 20.0f);
    }
    if (sizeY + 20.0f <= bottom) {
        c.sizeVis = true;
        c.sizeWBox = RectF(sx, sizeY, fw2, 20.0f);
        c.sizeHBox = RectF(sx + fw2 + 4.0f, sizeY, fw2, 20.0f);
    }
    if (rotY + 20.0f <= bottom) {
        c.rotateVis = true;
        c.rotateBox = RectF(px + 62.0f, rotY, 74.0f, 20.0f);
        c.rotateReset = RectF(px + pw - 24.0f, rotY, 24.0f, 20.0f);
    }
    if (opacityY + 21.0f <= bottom) { c.opacityVis = true; c.opacityTrack = RectF(sx, opacityY, sw, 21.0f); }
    if (blendY + 21.0f <= bottom) { c.blendVis = true; c.blendBox = RectF(px + 68.0f, blendY, pw - 68.0f, 21.0f); }
    if (keepY + 17.0f <= bottom) { c.keepVis = true; c.keepArea = RectF(px, keepY, pw, 17.0f); }
    if (alphaY + 17.0f <= bottom) { c.alphaCbVis = true; c.alphaCbArea = RectF(px, alphaY, pw, 17.0f); }
    if (g_propTab == 0) {
        const float gGap = 3.0f, gH = 17.0f;
        const float gW = (pw - gGap * 2.0f) / 3.0f;
        const float gY = bottom - gH * 2.0f - gGap;
        if (gY >= alphaY + 19.0f) {
            for (int i = 0; i < 6; ++i) {
                const int col = i % 3, row = i / 3;
                c.moreVis[i] = true;
                c.moreRow[i] = RectF(px + col * (gW + gGap), gY + row * (gH + gGap), gW, gH);
                c.moreCount = i + 1;
            }
        }
    }
    if (g_propTab == 1 && ip.Height > 190.0f) {
        c.trimTrackVis = true;
        c.trimTrack = RectF(ip.X + 16.0f, ip.Y + ip.Height - 58.0f, ip.Width - 32.0f, 20.0f);
    }
    return c;
}

int WinListVisibleRows(const CastUiLayout& l) {
    const RectF r = WinListRect(l);
    return std::max(1, (int)((r.Height - 4.0f) / 40.0f));
}

int DevListVisibleRows(const CastUiLayout& l) {
    const RectF r = DevListRect(l);
    return std::max(1, (int)((r.Height - 4.0f) / 52.0f));
}

void ClampWinScroll(const CastUiLayout& l) {
    const int vis = WinListVisibleRows(l);
    const int maxSc = std::max(0, (int)g_wins.size() - vis);
    if (g_winScroll > maxSc) g_winScroll = maxSc;
    if (g_winScroll < 0) g_winScroll = 0;
}

void ClampDevScroll(const CastUiLayout& l) {
    const int vis = DevListVisibleRows(l);
    const int maxSc = std::max(0, (int)g_devs.size() - vis);
    if (g_devScroll > maxSc) g_devScroll = maxSc;
    if (g_devScroll < 0) g_devScroll = 0;
}

void ClampMonScroll(const CastUiLayout& l) {
    const int vis = MonListVisibleRows(l);
    const int maxSc = std::max(0, (int)g_mons.size() - vis);
    if (g_monScroll > maxSc) g_monScroll = maxSc;
    if (g_monScroll < 0) g_monScroll = 0;
}

int CastFileCount() {
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    return (int)g_castFileStore->files.size();
}

// 左侧资源库筛选：页签分类 + 搜索关键字
bool FileMatchesLibraryLocked(const CastFile& f, int libTab, const std::wstring& q) {
    if (libTab == 1 && f.kind != FK_VIDEO) return false;
    if (libTab == 2 && !IsSlideDocKind(f.kind)) return false;
    if (libTab == 3) {
        const CastStyle def;
        if (!(f.style != def)) return false;
    }
    if (!q.empty()) {
        const std::wstring lowName = LowerStr(f.name);
        const std::wstring lowQ = LowerStr(q);
        if (lowName.find(lowQ) == std::wstring::npos) return false;
    }
    return true;
}
std::vector<int> GetVisibleFileRows() {
    std::vector<int> out;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    const auto& files = g_castFileStore->files;
    for (int i = 0; i < (int)files.size(); ++i)
        if (FileMatchesLibraryLocked(files[(size_t)i], g_libTab, g_fileSearch)) out.push_back(i);
    return out;
}
// 输入源页：可选窗口列表（按搜索关键字过滤）
std::vector<int> GetVisibleWindowRows() {
    std::vector<int> out;
    const std::wstring q = LowerStr(g_fileSearch);
    for (int i = 0; i < (int)g_wins.size(); ++i) {
        if (!q.empty() && LowerStr(g_wins[(size_t)i].title).find(q) == std::wstring::npos) continue;
        out.push_back(i);
    }
    return out;
}
int FileIndexById(uint64_t id) {
    if (id == 0) return -1;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    const auto& files = g_castFileStore->files;
    for (int i = 0; i < (int)files.size(); ++i) if (files[(size_t)i].id == id) return i;
    return -1;
}
// 当前预案组槽位（返回素材库下标，最多 18 格）
std::vector<int> GetGroupRowSlots(int group) {
    std::vector<int> out;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    const auto& files = g_castFileStore->files;
    if (group <= 0) {
        for (int i = 0; i < (int)files.size() && i < 18; ++i) out.push_back(i);
        return out;
    }
    for (uint64_t id : g_groupSlots[group]) {
        for (int i = 0; i < (int)files.size(); ++i) {
            if (files[(size_t)i].id == id) { out.push_back(i); break; }
        }
        if (out.size() >= 18) break;
    }
    return out;
}
void AddIdToActiveGroupLocked(uint64_t id) {
    if (g_presetGroup <= 0 || id == 0) return;
    g_groupSlots[g_presetGroup].push_back(id);
}

int FileListVisibleRows(const CastUiLayout& l) {
    const RectF r = FileListRect(l);
    return std::max(1, (int)((r.Height - 4.0f) / 50.0f));
}

void ClampFileScroll(const CastUiLayout& l) {
    const int vis = FileListVisibleRows(l);
    const int totalRows = (g_libTab == 1) ? (int)GetVisibleWindowRows().size()
                                          : (int)GetVisibleFileRows().size();
    const int maxSc = std::max(0, totalRows - vis);
    if (g_fileScroll > maxSc) g_fileScroll = maxSc;
    if (g_fileScroll < 0) g_fileScroll = 0;
}

void ClampWiredWinScroll(const CastUiLayout& l) {
    const int vis = WiredWinVisibleRows(l);
    const int maxSc = std::max(0, (int)g_wins.size() - vis);
    if (g_winScroll > maxSc) g_winScroll = maxSc;
    if (g_winScroll < 0) g_winScroll = 0;
}

// 播控台命中编码：22 复制输出地址 / 23 开始-停止播出 / 24 导入素材 / 25 清空素材 /
//                26 上一条 / 27 下一条 / 600+r 素材行
int SlotAt(const CastUiLayout& l, int x, int y) {
    const int maxSlots = 9 * std::max(1, g_playlistRows);
    for (int i = 0; i < maxSlots && i < 18; ++i) {
        if (FRHit(SlotRect(i, l), x, y)) return i;
    }
    return -1;
}

int CastHitKey(const CastUiLayout& l, int x, int y, bool withRows) {
    const int count = CastFileCount();
    for (int i = 0; i < 11; ++i) if (FRHit(MenuBtnRect(i, l), x, y)) return 700 + i;
    for (int i = 0; i < 4; ++i) if (FRHit(LibTabRect(i, l), x, y)) return 59 + i;
    if (FRHit(PlaylistGridBtnRect(l), x, y)) return 63;
    if (FRHit(PlaylistPlusBtnRect(l), x, y)) return 64;
    for (int i = 0; i < 4; ++i) if (FRHit(PresetTabRect(i, l), x, y)) return 65 + i;
    if (FRHit(LiveTabRect(l), x, y)) return 57;
    if (FRHit(PreviewTabRect(l), x, y)) return 58;
    {
        const RectF cp = CenterPanelRect(l);
        if (FRHit(RectF(cp.X + cp.Width - 180.0f, cp.Y, 176.0f, 30.0f), x, y)) return 69;
    }
    if (FRHit(TransportMonBtnRect(l), x, y)) return 54;
    if (FRHit(TransportPptBtnRect(l), x, y)) return 55;
    if (FRHit(TransportSpdBtnRect(l), x, y)) return 56;
    if (FRHit(SendBtnRect(l), x, y)) return 23;
    if (FRHit(PlayBtnRect(l), x, y)) return 28;
    if (FRHit(PropTabRect(0, l), x, y)) return 711;
    if (FRHit(PropTabRect(1, l), x, y)) return 712;
    {
        const CastPropsCtrl pc = GetCastPropsCtrl(l);
        if (g_propTab == 1) {
            if (pc.trimTrackVis && FRHit(pc.trimTrack, x, y)) return 36;
        } else {
            for (int i = 0; i < 4; ++i) if (pc.layerVis && FRHit(pc.layerBtn[i], x, y)) return 38 + i;
            if (pc.mainVis && FRHit(pc.mainArea, x, y)) return 42;
            if (pc.playStartVis && FRHit(pc.playStartArea, x, y)) return 43;
            if (pc.trimCbVis && FRHit(pc.trimCbArea, x, y)) return 44;
            if (pc.playModeVis && FRHit(pc.playModeBox, x, y)) return 45;
            if (pc.endModeVis && FRHit(pc.endModeBox, x, y)) return 46;
            if (pc.speedVis && FRHit(pc.speedTrack, x, y)) return 30;
            if (pc.volumeVis && FRHit(pc.volumeTrack, x, y)) return 35;
            if (pc.posVis && FRHit(pc.posXBox, x, y)) return 49;
            if (pc.posVis && FRHit(pc.posYBox, x, y)) return 50;
            if (pc.sizeVis && FRHit(pc.sizeWBox, x, y)) return 51;
            if (pc.sizeVis && FRHit(pc.sizeHBox, x, y)) return 52;
            if (pc.rotateVis && FRHit(pc.rotateBox, x, y)) return 33;
            if (pc.rotateVis && FRHit(pc.rotateReset, x, y)) return 34;
            if (pc.opacityVis && FRHit(pc.opacityTrack, x, y)) return 31;
            if (pc.blendVis && FRHit(pc.blendBox, x, y)) return 47;
            if (pc.keepVis && FRHit(pc.keepArea, x, y)) return 32;
            if (pc.alphaCbVis && FRHit(pc.alphaCbArea, x, y)) return 48;
            for (int i = 0; i < pc.moreCount; ++i) {
                if (FRHit(pc.moreRow[i], x, y)) return 80 + i;
            }
        }
    }
    if (FRHit(CopyBtnRect(l), x, y)) return 22;
    if (FRHit(FileAddBtnRect(l), x, y)) return 24;
    if (FRHit(BinPlusRect(l), x, y)) return g_libTab == 1 ? 29 : 24;
    if (count > 0 && FRHit(FileClearBtnRect(l), x, y)) return 25;
    if (count > 0 && FRHit(FilePrevBtnRect(l), x, y)) return 26;
    if (count > 0 && FRHit(FileNextBtnRect(l), x, y)) return 27;
    const int si = SlotAt(l, x, y);
    if (si >= 0) {
        const int slotCount = (int)GetGroupRowSlots(g_presetGroup).size();
        if (si < slotCount) {
            if (FRHit(SlotDeleteRect(si, l), x, y)) return 640 + si;
            return 610 + si;
        }
        if (si == slotCount && slotCount < 18) return 24;
    }
    if (withRows) {
        const RectF lr = FileListRect(l);
        if (FRHit(lr, x, y)) {
            if (g_libTab == 1) {
                const int vcount = (int)GetVisibleWindowRows().size();
                if (vcount == 0) return 29;
                const int r = (int)((y - lr.Y - 2.0f) / 50.0f);
                const int row = g_fileScroll + r;
                if (r >= 0 && y >= lr.Y + 2.0f && r < FileListVisibleRows(l) && row >= 0 && row < vcount) return 600 + r;
                return 0;
            }
            const int vcount = (int)GetVisibleFileRows().size();
            if (count == 0) return 24;
            if (vcount == 0) return 0;
            const int r = (int)((y - lr.Y - 2.0f) / 50.0f);
            const int row = g_fileScroll + r;
            if (r >= 0 && y >= lr.Y + 2.0f && r < FileListVisibleRows(l) && row >= 0 && row < vcount) return 600 + r;
        }
    }
    return 0;
}
bool IsHandKey(int key) {
    if (key <= 0) return false;
    return true;
}

// ------------------------------------------------ 状态 & 操作

void SetSendButton(bool on) {
    g_sendUiOn.store(on);
    if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void UpdateSendStatusLabel() {
    if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void PushSourceToWorker() {
    HWND hw = nullptr;
    if (g_srcMode == 1 && g_winSel >= 0 && g_winSel < (int)g_wins.size()) hw = g_wins[g_winSel].hwnd;
    uint64_t fileId = 0;
    int slide = 0;
    if (g_srcMode == 3) {
        std::lock_guard<std::mutex> flk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (!files.empty()) {
            if (g_fileSel < 0) g_fileSel = 0;
            if (g_fileSel >= (int)files.size()) g_fileSel = (int)files.size() - 1;
            const CastFile& f = files[(size_t)g_fileSel];
            const int total = FileTotalSlides(f);
            if (g_fileSlide < 0) g_fileSlide = 0;
            if (g_fileSlide >= total) g_fileSlide = total - 1;
            fileId = f.id;
            slide = g_fileSlide;
        } else {
            g_fileSel = -1;
            g_fileSlide = 0;
        }
    }
    std::lock_guard<std::mutex> lk(g_srcMu);
    g_sendSource = g_srcMode;
    g_sendHwnd = hw;
    g_sendRegion = g_region;
    g_sendFileId = fileId;
    g_sendSlide = slide;
}

std::wstring SourceDisplayName(int modeOverride = -1) {
    const int mode = (modeOverride >= 0) ? modeOverride : g_srcMode;
    if (mode == 0) return LStr(L"整个主屏幕", L"Entire screen");
    if (mode == 1) {
        if (g_winSel >= 0 && g_winSel < (int)g_wins.size()) return LStr(L"窗口「", L"Window “") + g_wins[g_winSel].title + LStr(L"」", L"”");
        return LStr(L"指定窗口（未选择）", L"Window (none)");
    }
    if (mode == 3) {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        const auto& files = g_castFileStore->files;
        if (files.empty()) return LStr(L"文件投屏（等待拖入文件）", L"File cast (waiting for files)");
        int idx = g_fileSel;
        if (idx < 0 || idx >= (int)files.size()) idx = 0;
        const CastFile& f = files[(size_t)idx];
        const int total = FileTotalSlides(f);
        if (total > 1) {
            int sl = std::max(0, std::min(g_fileSlide, total - 1));
            return Fmt(LStr(L"文件「%ls」（第 %d/%d 页）", L"File “%ls” (slide %d/%d)"),
                       f.name.c_str(), sl + 1, total);
        }
        return LStr(L"文件「", L"File “") + f.name + LStr(L"」", L"”");
    }
    if (g_regionSet) return Fmt(LStr(L"区域 %d × %d", L"Region %d × %d"),
                                (int)(g_region.right - g_region.left), (int)(g_region.bottom - g_region.top));
    return LStr(L"自定义区域（未框选）", L"Region (not selected)");
}

void ApplySourceLive();
void StopSending();

void ClampFileSelectionAndPush() {
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (files.empty()) {
            g_fileSel = -1;
            g_fileSlide = 0;
        } else {
            if (g_fileSel < 0 || g_fileSel >= (int)files.size()) g_fileSel = 0;
            const int total = FileTotalSlides(files[(size_t)g_fileSel]);
            if (g_fileSlide < 0) g_fileSlide = 0;
            if (g_fileSlide >= total) g_fileSlide = total - 1;
        }
    }
    PushSourceToWorker();
}

// ---------------- 原生 PPT 放映与焦点管控：点击 PPT 用本机 PPT 软件打开放映；点击其它素材切回播控台 / 副屏输出

struct PptNativeEntry {
    std::wstring path;
    HWND frameWnd = nullptr;
    HWND showWnd = nullptr;
};
std::vector<PptNativeEntry> g_pptNative;
std::wstring g_pptPendingPath;
std::wstring g_pptPendingName;   // 小写文件名（含扩展名），用于匹配窗口标题
DWORD g_pptPhase = 0;            // 0 空闲 / 1 等待演示软件主窗 / 11 准备 F5 / 2 等待放映窗口
DWORD g_pptPhaseTick = 0;
DWORD g_pptPhaseStart = 0;       // 本次切换焦点开始时间（大文件加载较慢，用独立超时）
int g_pptF5Tries = 0;            // 已尝试发送 F5 的次数（软件未加载完时 F5 会被忽略，需要重试）
HWND g_pptPendingFrame = nullptr;
// 已取消但演示软件还在启动中的文件：等它的窗口出现后自动最小化主窗并隐藏放映窗，避免延迟抢焦点
struct PptCancelWatch { std::wstring nameLower; DWORD until; };
std::vector<PptCancelWatch> g_pptCancelWatch;
void WatchCancelledPpt(const std::wstring& nameLower, DWORD keepMs = 16000) {
    if (nameLower.empty()) return;
    for (const auto& w : g_pptCancelWatch) if (w.nameLower == nameLower) return;
    g_pptCancelWatch.push_back({ nameLower, GetTickCount() + keepMs });
}

std::wstring LowerWide(std::wstring s) {
    for (auto& c : s) c = (wchar_t)towlower(c);
    return s;
}

std::wstring PathFileNameLower(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    return LowerWide(pos == std::wstring::npos ? path : path.substr(pos + 1));
}

std::wstring WindowProcessExeLower(HWND h) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid) return L"";
    HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hp) return L"";
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD sz = _countof(buf);
    std::wstring out;
    if (QueryFullProcessImageNameW(hp, 0, buf, &sz)) {
        std::wstring full = buf;
        const size_t pos = full.find_last_of(L"\\/");
        out = LowerWide(pos == std::wstring::npos ? full : full.substr(pos + 1));
    }
    CloseHandle(hp);
    return out;
}

bool IsPptProcessName(const std::wstring& exe) {
    return exe == L"wpp.exe" || exe == L"wps.exe" || exe == L"powerpnt.exe" || exe == L"wpsoffice.exe";
}

bool TitleHasSlideShow(const std::wstring& titleLower) {
    return titleLower.find(L"slide show") != std::wstring::npos ||
           titleLower.find(L"幻灯片放映") != std::wstring::npos ||
           titleLower.find(L"放映") != std::wstring::npos;
}

struct PptWindowSearch {
    std::wstring nameLower;
    bool wantShow = false;
    HWND skip = nullptr;
    HWND found = nullptr;
};

BOOL CALLBACK EnumPptWindowsProc(HWND h, LPARAM lp) {
    auto* ctx = (PptWindowSearch*)lp;
    if (ctx->found) return FALSE;
    if (h == ctx->skip || !IsWindowVisible(h) || GetParent(h)) return TRUE;
    if (IsIconic(h)) return TRUE;
    RECT r = {};
    if (!GetWindowRect(h, &r) || (r.right - r.left) < 120 || (r.bottom - r.top) < 80) return TRUE;
    wchar_t title[512] = {};
    GetWindowTextW(h, title, _countof(title));
    if (!title[0]) return TRUE;
    const std::wstring tl = LowerWide(title);
    if (tl.find(ctx->nameLower) == std::wstring::npos) return TRUE;
    wchar_t cls[128] = {};
    GetClassNameW(h, cls, _countof(cls));
    const bool screenCls = !wcscmp(cls, L"screenClass");
    const bool ppFrameCls = !wcscmp(cls, L"PP12FrameClass");
    const std::wstring exe = WindowProcessExeLower(h);
    const bool pptProc = IsPptProcessName(exe) || ppFrameCls || screenCls;
    if (!pptProc) return TRUE;
    const bool isShow = screenCls || TitleHasSlideShow(tl);
    if (ctx->wantShow) {
        if (isShow) { ctx->found = h; return FALSE; }
    } else {
        if (!isShow && (IsPptProcessName(exe) || ppFrameCls)) { ctx->found = h; return FALSE; }
    }
    return TRUE;
}

HWND FindNativePptWindow(const std::wstring& nameLower, bool showWindow, HWND skip = nullptr) {
    PptWindowSearch ctx;
    ctx.nameLower = nameLower;
    ctx.wantShow = showWindow;
    ctx.skip = skip;
    EnumWindows(EnumPptWindowsProc, (LPARAM)&ctx);
    return ctx.found;
}

void PollCancelledPpt() {
    if (g_pptCancelWatch.empty()) return;
    const DWORD now = GetTickCount();
    for (size_t i = 0; i < g_pptCancelWatch.size();) {
        const std::wstring name = g_pptCancelWatch[i].nameLower;
        HWND show = FindNativePptWindow(name, true, nullptr);
        if (show && IsWindow(show)) ShowWindow(show, SW_HIDE);
        HWND frame = FindNativePptWindow(name, false, nullptr);
        if (frame && IsWindow(frame)) {
            if (IsWindowVisible(frame) && !IsIconic(frame)) ShowWindow(frame, SW_MINIMIZE);
            g_pptCancelWatch.erase(g_pptCancelWatch.begin() + (ptrdiff_t)i);
            continue;
        }
        if ((int)(now - g_pptCancelWatch[i].until) > 0)
            g_pptCancelWatch.erase(g_pptCancelWatch.begin() + (ptrdiff_t)i);
        else
            ++i;
    }
}

PptNativeEntry* FindPptEntry(const std::wstring& path, bool create) {
    const std::wstring key = LowerWide(path);
    for (auto& e : g_pptNative) {
        if (LowerWide(e.path) == key) return &e;
    }
    if (!create) return nullptr;
    PptNativeEntry e;
    e.path = path;
    g_pptNative.push_back(e);
    return &g_pptNative.back();
}

void HideProgramOutputForPpt() {
    HWND oh = g_outHwnd.load();
    if (oh && IsWindow(oh) && IsWindowVisible(oh)) ShowWindow(oh, SW_HIDE);
}

void ShowProgramOutputForNonPpt() {
    // 切走 PPT 焦点：隐藏原生放映窗口，最小化其编辑窗，把副屏交还给节目输出
    for (auto& e : g_pptNative) {
        if (e.showWnd && IsWindow(e.showWnd) && IsWindowVisible(e.showWnd)) ShowWindow(e.showWnd, SW_HIDE);
        if (e.frameWnd && IsWindow(e.frameWnd) && IsWindowVisible(e.frameWnd) && !IsIconic(e.frameWnd))
            ShowWindow(e.frameWnd, SW_MINIMIZE);
    }
    if (g_pptPhase == 1 || g_pptPhase == 2 || g_pptPhase == 11) {
        // 正在打开 PPT 时又点了其它素材：取消本次待切入焦点；若软件还没启动完，登记观察窗口避免稍后弹出来抢焦点
        if (g_pptPhase == 1 || g_pptPhase == 2) WatchCancelledPpt(g_pptPendingName);
        g_pptPhase = 0;
        g_pptPendingFrame = nullptr;
    }
    HWND oh = g_outHwnd.load();
    if (g_sendUiOn.load() && oh && IsWindow(oh)) {
        ShowWindow(oh, SW_SHOWNOACTIVATE);
        SetWindowPos(oh, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    if (g_hwnd && IsWindow(g_hwnd)) {
        SetForegroundWindow(g_hwnd);
        InvalidateRect(g_hwnd, nullptr, FALSE);
    }
}

void PositionNativePptShow(HWND sw) {
    if (!sw || !IsWindow(sw)) return;
    RECT monRc = {};
    std::wstring label;
    bool secondary = false, primaryWork = false;
    if (PickProgramMonitor(monRc, label, secondary, primaryWork) && secondary) {
        const int w = std::max(320, (int)(monRc.right - monRc.left));
        const int h = std::max(180, (int)(monRc.bottom - monRc.top));
        ShowWindow(sw, SW_SHOW);
        SetWindowPos(sw, HWND_TOPMOST, monRc.left, monRc.top, w, h, SWP_SHOWWINDOW);
    } else {
        ShowWindow(sw, SW_SHOW);
    }
    SetForegroundWindow(sw);
    BringWindowToTop(sw);
}

void SendPptF5(HWND frame) {
    if (!frame || !IsWindow(frame)) return;
    AllowSetForegroundWindow(ASFW_ANY);
    ShowWindow(frame, SW_RESTORE);
    SetForegroundWindow(frame);
    BringWindowToTop(frame);
    Sleep(90);
    if (GetForegroundWindow() != frame) {
        DWORD pid = 0;
        const DWORD tid = GetWindowThreadProcessId(frame, &pid);
        const DWORD cur = GetCurrentThreadId();
        AttachThreadInput(cur, tid, TRUE);
        SetForegroundWindow(frame);
        SetFocus(frame);
        AttachThreadInput(cur, tid, FALSE);
        Sleep(60);
    }
    keybd_event(VK_F5, 0, 0, 0);
    Sleep(35);
    keybd_event(VK_F5, 0, KEYEVENTF_KEYUP, 0);
}

void FocusPptPath(const std::wstring& path) {
    if (path.empty()) return;
    const std::wstring nameLower = PathFileNameLower(path);
    if ((g_pptPhase == 1 || g_pptPhase == 2) && !g_pptPendingName.empty() && g_pptPendingName != nameLower)
        WatchCancelledPpt(g_pptPendingName);
    for (auto& e : g_pptNative) {
        if (LowerWide(e.path) != LowerWide(path)) continue;
        if (e.showWnd && IsWindow(e.showWnd)) {
            HideProgramOutputForPpt();
            PositionNativePptShow(e.showWnd);
            return;
        }
        if (e.frameWnd && IsWindow(e.frameWnd)) {
            HideProgramOutputForPpt();
            g_pptPendingPath = path;
            g_pptPendingName = nameLower;
            g_pptPendingFrame = e.frameWnd;
            ShowWindow(e.frameWnd, SW_RESTORE);
            SetForegroundWindow(e.frameWnd);
            BringWindowToTop(e.frameWnd);
            g_pptPhase = 11;
            g_pptPhaseTick = GetTickCount();
            g_pptPhaseStart = g_pptPhaseTick;
            g_pptF5Tries = 0;
            return;
        }
        e.frameWnd = nullptr;
        e.showWnd = nullptr;
    }
    HideProgramOutputForPpt();
    g_pptPendingPath = path;
    g_pptPendingName = nameLower;
    g_pptPendingFrame = nullptr;
    g_pptPhase = 1;
    g_pptPhaseTick = GetTickCount();
    g_pptPhaseStart = g_pptPhaseTick;
    g_pptF5Tries = 0;
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = path.c_str();
    sei.nShow = SW_SHOWNORMAL;
    AllowSetForegroundWindow(ASFW_ANY);
    if (ShellExecuteExW(&sei)) {
        if (sei.hProcess) CloseHandle(sei.hProcess);
    } else {
        g_pptPhase = 0;
    }
}

void PptFocusTick() {
    if (!g_pptCancelWatch.empty()) PollCancelledPpt();
    if (g_pptPhase == 0) return;
    const DWORD now = GetTickCount();
    if (g_pptPhase == 1) {
        HWND frame = FindNativePptWindow(g_pptPendingName, false);
        if (frame) {
            g_pptPendingFrame = frame;
            PptNativeEntry* e = FindPptEntry(g_pptPendingPath, true);
            if (e) e->frameWnd = frame;
            ShowWindow(frame, SW_RESTORE);
            SetForegroundWindow(frame);
            BringWindowToTop(frame);
            g_pptPhase = 11;
            g_pptPhaseTick = now;
            g_pptPhaseStart = now;
            g_pptF5Tries = 0;
        } else if (now - g_pptPhaseStart > 25000) {
            g_pptPhase = 0;
            g_pptF5Tries = 0;
            HWND oh = g_outHwnd.load();
            if (g_sendUiOn.load() && oh && IsWindow(oh)) ShowWindow(oh, SW_SHOWNOACTIVATE);
        }
        return;
    }
    if (g_pptPhase == 11) {
        const DWORD waitMs = (g_pptF5Tries == 0) ? 900 : 1500;
        if (now - g_pptPhaseTick >= waitMs) {
            SendPptF5(g_pptPendingFrame);
            ++g_pptF5Tries;
            g_pptPhase = 2;
            g_pptPhaseTick = now;
        }
        return;
    }
    if (g_pptPhase == 2) {
        HWND show = FindNativePptWindow(g_pptPendingName, true, g_pptPendingFrame);
        if (!show && g_pptPendingFrame && !IsWindow(g_pptPendingFrame)) {
            // 演示软件进程重启后窗口句柄失效，重新查找主窗口
            g_pptPhase = 1;
            g_pptPhaseTick = now;
            g_pptPendingFrame = nullptr;
            return;
        }
        if (show) {
            PptNativeEntry* e = FindPptEntry(g_pptPendingPath, true);
            if (e) {
                e->frameWnd = g_pptPendingFrame;
                e->showWnd = show;
            }
            if (g_pptPendingFrame && IsWindow(g_pptPendingFrame))
                ShowWindow(g_pptPendingFrame, SW_MINIMIZE);
            HideProgramOutputForPpt();
            PositionNativePptShow(show);
            g_pptPhase = 0;
            g_pptF5Tries = 0;
            g_pptPendingFrame = nullptr;
            if (g_hwnd && IsWindow(g_hwnd)) InvalidateRect(g_hwnd, nullptr, FALSE);
        } else if (g_pptF5Tries < 6 && now - g_pptPhaseTick >= 1800 && now - g_pptPhaseStart < 18000 &&
                   g_pptPendingFrame && IsWindow(g_pptPendingFrame)) {
            // 大文件刚打开时 F5 可能被忽略：间隔重试直到进入放映
            SendPptF5(g_pptPendingFrame);
            ++g_pptF5Tries;
            g_pptPhaseTick = now;
        } else if (now - g_pptPhaseStart > 20000) {
            // 放映窗口没等到：把演示软件恢复出来，保持焦点仍在该素材上
            g_pptPhase = 0;
            g_pptF5Tries = 0;
            if (g_pptPendingFrame && IsWindow(g_pptPendingFrame)) {
                ShowWindow(g_pptPendingFrame, SW_RESTORE);
                SetForegroundWindow(g_pptPendingFrame);
            }
            g_pptPendingFrame = nullptr;
        }
        return;
    }
}

uint64_t g_pptShownFileId = 0;

// PPT 原生放映结束（Esc / 关闭放映窗口）后自动回到主画面
void CheckPptAutoReturnMain() {
    if (g_mainFileId == 0 || !g_sendUiOn.load() || g_previewMode) return;
    uint64_t curId = 0;
    FileKind kind = FK_OTHER;
    std::wstring path;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            curId = files[(size_t)g_fileSel].id;
            kind = files[(size_t)g_fileSel].kind;
            path = files[(size_t)g_fileSel].path;
        }
    }
    if (curId == 0 || kind != FK_PPT || curId == g_mainFileId) return;
    if (g_pptPhase != 0) return;   // 正在打开放映，不抢回
    bool visible = false;
    const std::wstring key = LowerWide(path);
    for (const auto& e : g_pptNative) {
        if (LowerWide(e.path) != key) continue;
        if (e.showWnd && IsWindow(e.showWnd) && IsWindowVisible(e.showWnd)) { visible = true; break; }
    }
    if (visible) {
        g_pptShownFileId = curId;
        return;
    }
    if (g_pptShownFileId == curId) {
        g_pptShownFileId = 0;
        ReturnToMainScreen(g_hwnd, true);
    }
}

void HideAllNativePptShows() {
    for (auto& e : g_pptNative) {
        if (e.showWnd && IsWindow(e.showWnd) && IsWindowVisible(e.showWnd)) ShowWindow(e.showWnd, SW_HIDE);
    }
}

void ExitAllNativePptShows() {
    for (auto& e : g_pptNative) {
        if (e.showWnd && IsWindow(e.showWnd)) {
            PostMessageW(e.showWnd, WM_KEYDOWN, VK_ESCAPE, 0);
            PostMessageW(e.showWnd, WM_KEYUP, VK_ESCAPE, 0);
            ShowWindow(e.showWnd, SW_HIDE);
        }
    }
    g_pptNative.clear();
    g_pptCancelWatch.clear();
    g_pptPhase = 0;
    g_pptF5Tries = 0;
    g_pptPendingFrame = nullptr;
}

void CloseNativePptForPath(const std::wstring& path) {
    const std::wstring key = LowerWide(path);
    for (size_t i = 0; i < g_pptNative.size(); ++i) {
        if (LowerWide(g_pptNative[i].path) != key) continue;
        HWND sw = g_pptNative[i].showWnd;
        if (sw && IsWindow(sw)) {
            PostMessageW(sw, WM_KEYDOWN, VK_ESCAPE, 0);
            PostMessageW(sw, WM_KEYUP, VK_ESCAPE, 0);
            ShowWindow(sw, SW_HIDE);
        }
        HWND fw = g_pptNative[i].frameWnd;
        if (fw && IsWindow(fw) && IsWindowVisible(fw) && !IsIconic(fw)) ShowWindow(fw, SW_MINIMIZE);
        g_pptNative.erase(g_pptNative.begin() + i);
        break;
    }
    if (LowerWide(g_pptPendingPath) == key) {
        if (g_pptPhase == 1 || g_pptPhase == 2) WatchCancelledPpt(g_pptPendingName);
        g_pptPhase = 0;
        g_pptPendingFrame = nullptr;
    }
}

// 用户点击 / 切换到某素材后：PPT 交给本机 PPT 软件打开并放映；其它素材切回播控台副屏节目输出
void ActivateSelectedMaterialFocus() {
    if (g_previewMode) return;   // 预编只改本机预览，不切换播出焦点
    uint64_t id = 0;
    FileKind kind = FK_OTHER;
    std::wstring path;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            id = files[(size_t)g_fileSel].id;
            kind = files[(size_t)g_fileSel].kind;
            path = files[(size_t)g_fileSel].path;
        }
    }
    (void)id;
    if (kind == FK_PPT && !path.empty()) {
        FocusPptPath(path);
    } else {
        ShowProgramOutputForNonPpt();
    }
}

bool NativePptStep(int dir) {
    for (auto& e : g_pptNative) {
        if (e.showWnd && IsWindow(e.showWnd) && IsWindowVisible(e.showWnd)) {
            PostMessageW(e.showWnd, WM_KEYDOWN, dir >= 0 ? VK_NEXT : VK_PRIOR, 0);
            PostMessageW(e.showWnd, WM_KEYUP, dir >= 0 ? VK_NEXT : VK_PRIOR, 0);
            return true;
        }
    }
    return false;
}

void SelectCastFile(int idx) {
    CastStyle draft;
    uint64_t newId = 0;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        const int count = (int)files.size();
        if (idx < 0 || idx >= count) return;
        if (g_fileSel >= 0 && g_fileSel < count)
            files[(size_t)g_fileSel].lastSlide = g_fileSlide;
        const CastFile& nf = files[(size_t)idx];
        if (g_presetGroup > 0) {
            auto& gs = g_groupSlots[g_presetGroup];
            if (std::find(gs.begin(), gs.end(), nf.id) == gs.end()) gs.push_back(nf.id);
        }
        const int total = FileTotalSlides(nf);
        int sl = 0;
        if (!nf.style.playFromStart && total > 1) sl = std::max(0, std::min(nf.lastSlide, total - 1));
        g_fileSel = idx;
        g_fileSlide = sl;
        newId = nf.id;
        draft = nf.style;
        g_groupSelId[g_presetGroup] = nf.id;
        g_groupSlide[g_presetGroup] = sl;
    }
    if (g_previewMode) {
        g_prevStyle = draft;
        g_prevFileId = newId;
        g_prevSlide = g_fileSlide;
    }
    g_progPaused.store(false);
    ApplySourceLive();
    ActivateSelectedMaterialFocus();
}

CastStyle SelectedCastStyle() {
    if (g_previewMode) return g_prevStyle;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    const auto& files = g_castFileStore->files;
    if (g_fileSel >= 0 && g_fileSel < (int)files.size()) return files[(size_t)g_fileSel].style;
    return CastStyle();
}

// 修改选中素材的播控属性（预编模式下写入草稿样式，不立即上屏）
void MutateSelectedStyle(int field, int value) {
    bool changed = false;
    if (g_previewMode) {
        CastStyle before = g_prevStyle;
        CastStyle& st = g_prevStyle;
        if (field == 0) st.keepAspect = value ? 1 : 0;
        else if (field == 1) st.opacity = std::max(0, std::min(100, value));
        else if (field == 2) { st.rotation = ((value % 360) + 360) % 360; st.rotation = (st.rotation / 90) * 90; }
        else if (field == 3) st.speedPct = std::max(25, std::min(200, value));
        else if (field == 4) st.volume = std::max(0, std::min(100, value));
        else if (field == 5) st.posX = std::max(-1200, std::min(1200, value));
        else if (field == 6) st.posY = std::max(-800, std::min(800, value));
        else if (field == 7) st.scalePct = std::max(10, std::min(300, value));
        else if (field == 8) st.playFromStart = value ? 1 : 0;
        else if (field == 9) st.loopOnce = value ? 1 : 0;
        else if (field == 10) st.endAutoNext = value ? 1 : 0;
        else if (field == 11) st.trimEnabled = value ? 1 : 0;
        else if (field == 12) st.trimEndPct = std::max(10, std::min(100, value));
        else if (field == 13) st.blendMode = ((value % 2) + 2) % 2;
        else if (field == 14) st.useAlpha = value ? 1 : 0;
        else if (field == 15) st.mirror = value ? 1 : 0;
        else if (field == 16) st.fitCover = value ? 1 : 0;
        else if (field == 17) st.showTimecode = value ? 1 : 0;
        else if (field == 18) st.border = value ? 1 : 0;
        else if (field == 19) st.colorBoost = ((value % 3) + 3) % 3;
        else if (field == 20) st.rgbCorrect = value ? 1 : 0;
        changed = (before != st);
        if (changed && g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel < 0 || g_fileSel >= (int)files.size()) return;
        CastStyle& st = files[(size_t)g_fileSel].style;
        CastStyle before = st;
        if (field == 0) st.keepAspect = value ? 1 : 0;
        else if (field == 1) st.opacity = std::max(0, std::min(100, value));
        else if (field == 2) { st.rotation = ((value % 360) + 360) % 360; st.rotation = (st.rotation / 90) * 90; }
        else if (field == 3) st.speedPct = std::max(25, std::min(200, value));
        else if (field == 4) st.volume = std::max(0, std::min(100, value));
        else if (field == 5) st.posX = std::max(-1200, std::min(1200, value));
        else if (field == 6) st.posY = std::max(-800, std::min(800, value));
        else if (field == 7) st.scalePct = std::max(10, std::min(300, value));
        else if (field == 8) st.playFromStart = value ? 1 : 0;
        else if (field == 9) st.loopOnce = value ? 1 : 0;
        else if (field == 10) st.endAutoNext = value ? 1 : 0;
        else if (field == 11) st.trimEnabled = value ? 1 : 0;
        else if (field == 12) st.trimEndPct = std::max(10, std::min(100, value));
        else if (field == 13) st.blendMode = ((value % 2) + 2) % 2;
        else if (field == 14) st.useAlpha = value ? 1 : 0;
        else if (field == 15) st.mirror = value ? 1 : 0;
        else if (field == 16) st.fitCover = value ? 1 : 0;
        else if (field == 17) st.showTimecode = value ? 1 : 0;
        else if (field == 18) st.border = value ? 1 : 0;
        else if (field == 19) st.colorBoost = ((value % 3) + 3) % 3;
        else if (field == 20) st.rgbCorrect = value ? 1 : 0;
        changed = (before != st);
    }
    if (changed && g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

// 整体写入选中素材样式（画布拖拽移动 / 拖手柄缩放）
void SetSelectedStyle(const CastStyle& ns) {
    if (g_previewMode) {
        if (g_prevStyle == ns) return;
        g_prevStyle = ns;
    } else {
        bool changed = false;
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            auto& files = g_castFileStore->files;
            if (g_fileSel < 0 || g_fileSel >= (int)files.size()) return;
            CastStyle& st = files[(size_t)g_fileSel].style;
            if (st != ns) { st = ns; changed = true; }
        }
        if (!changed) return;
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void ApplyCastSliderFromX(HWND hw, int key, int x) {
    RECT cr = {};
    GetClientRect(hw, &cr);
    const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
    const CastPropsCtrl pc = GetCastPropsCtrl(l);
    RectF tr;
    if (key == 30) tr = pc.speedTrack;
    else if (key == 31) tr = pc.opacityTrack;
    else if (key == 35) tr = pc.volumeTrack;
    else if (key == 36 || key == 37) tr = pc.trimTrack;
    else if (key == 49) tr = pc.posXBox;
    else if (key == 50) tr = pc.posYBox;
    else if (key == 51) tr = pc.sizeWBox;
    else if (key == 52) tr = pc.sizeHBox;
    else return;
    if (tr.Width <= 1.0f) return;
    const float t = std::min(1.0f, std::max(0.0f, (x - tr.X) / tr.Width));
    if (key == 30) {
        const int spd = (int)std::lround((25.0f + t * 175.0f) / 5.0f) * 5;
        MutateSelectedStyle(3, spd);
    } else if (key == 31) {
        MutateSelectedStyle(1, (int)std::lround(t * 100.0f));
    } else if (key == 35) {
        MutateSelectedStyle(4, (int)std::lround(t * 100.0f));
    } else if (key == 36 || key == 37) {
        MutateSelectedStyle(12, (int)std::lround(10.0f + t * 90.0f));
        if (!SelectedCastStyle().trimEnabled) MutateSelectedStyle(11, 1);
    } else if (key == 49) {
        MutateSelectedStyle(5, (int)std::lround(-640.0f + t * 1280.0f));
    } else if (key == 50) {
        MutateSelectedStyle(6, (int)std::lround(-360.0f + t * 720.0f));
    } else if (key == 51 || key == 52) {
        MutateSelectedStyle(7, (int)std::lround(10.0f + t * 290.0f));
    }
}

void StepCastSlide(int dir) {
    int newSel = g_fileSel, newSlide = g_fileSlide;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        const auto& files = g_castFileStore->files;
        const int count = (int)files.size();
        if (count == 0) return;
        if (newSel < 0 || newSel >= count) { newSel = 0; newSlide = 0; changed = true; }
        const int total = FileTotalSlides(files[(size_t)newSel]);
        if (newSlide < 0 || newSlide >= total) { newSlide = std::max(0, std::min(newSlide, total - 1)); changed = true; }
        if (dir > 0) {
            if (newSlide + 1 < total) { newSlide++; changed = true; }
            else if (newSel + 1 < count) {
                newSel++;
                newSlide = 0;
                changed = true;
            }
        } else if (dir < 0) {
            if (newSlide > 0) { newSlide--; changed = true; }
            else if (newSel > 0) {
                newSel--;
                newSlide = std::max(0, FileTotalSlides(files[(size_t)newSel]) - 1);
                changed = true;
            }
        }
    }
    if (!changed) return;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (newSel >= 0 && newSel < (int)files.size()) {
            files[(size_t)newSel].lastSlide = newSlide;
            g_groupSelId[g_presetGroup] = files[(size_t)newSel].id;
            g_groupSlide[g_presetGroup] = newSlide;
            if (g_previewMode) g_prevStyle = files[(size_t)newSel].style;
        }
    }
    g_fileSel = newSel;
    g_fileSlide = newSlide;
    if (g_previewMode) { g_prevSlide = newSlide; g_prevFileId = g_groupSelId[g_presetGroup]; }
    g_progPaused.store(false);
    ApplySourceLive();
}

void LayoutEditControls(HWND hw);

void AddCastFiles(HWND hw, const std::vector<std::wstring>& paths) {
    if (paths.empty()) return;
    std::vector<std::tuple<uint64_t, std::wstring, FileKind>> needPrep;
    uint64_t firstNewId = 0;
    size_t firstNewIdx = (size_t)-1;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        auto& files = store.files;
        firstNewIdx = files.size();
        for (const auto& raw : paths) {
            if (raw.empty()) continue;
            DWORD attr = GetFileAttributesW(raw.c_str());
            if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
            const std::wstring low = LowerStr(raw);
            bool dup = false;
            for (const auto& ex : files) {
                if (LowerStr(ex.path) == low) { dup = true; break; }
            }
            if (dup) continue;
            CastFile f;
            f.id = store.nextId++;
            f.path = raw;
            f.name = FileNameOf(raw);
            f.kind = KindOfFile(raw);
            if (f.kind == FK_PPT || f.kind == FK_OTHER || f.kind == FK_PDF) {
                f.state = 0;
            } else {
                f.state = 1;
                f.slides.push_back(raw);
                f.status = (f.kind == FK_IMAGE) ? LStr(L"图片", L"Image") : LStr(L"视频", L"Video");
            }
            if (firstNewId == 0) firstNewId = f.id;
            if (g_mainFileId == 0) g_mainFileId = f.id;
            AddIdToActiveGroupLocked(f.id);
            files.push_back(f);
            if (f.kind == FK_PPT || f.kind == FK_OTHER || f.kind == FK_PDF) {
                needPrep.emplace_back(f.id, f.path, f.kind);
            }
        }
        if (firstNewId != 0) ++store.rev;
        if (firstNewId != 0) {
            for (size_t i = 0; i < files.size(); ++i) {
                if (files[i].id == firstNewId) { firstNewIdx = i; break; }
            }
        }
    }
    if (firstNewId == 0) {
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    g_previewMode = 0;
    g_tabSel = 0;
    g_srcMode = 3;
    g_libTab = 0;
    g_fileSearch.clear();
    if (g_editSearch) SetWindowTextW(g_editSearch, L"");
    g_fileSel = (int)firstNewIdx;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            g_prevStyle = files[(size_t)g_fileSel].style;
            g_prevFileId = files[(size_t)g_fileSel].id;
            g_groupSelId[g_presetGroup] = files[(size_t)g_fileSel].id;
            g_groupSlide[g_presetGroup] = 0;
        }
    }
    g_fileSlide = 0;
    g_fileScroll = 0;
    LayoutEditControls(hw);
    for (const auto& job : needPrep) {
        const uint64_t id = std::get<0>(job);
        const std::wstring path = std::get<1>(job);
        const FileKind kind = std::get<2>(job);
        std::shared_ptr<FileCastStore> store = g_castFileStore;
        std::thread([store, id, path, kind]() { PrepareDocumentFile(store, id, path, kind); }).detach();
    }
    ApplySourceLive();
}

// 把一个真实窗口作为“窗口投屏”素材加入素材库；已存在同一窗口则直接选中
bool AddWindowCastFile(HWND hw, HWND target, const std::wstring& title) {
    if (!target || !IsWindow(target)) return false;
    int newIdx = -1;
    uint64_t newId = 0;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        auto& files = store.files;
        for (int i = 0; i < (int)files.size(); ++i) {
            if (files[(size_t)i].kind == FK_WINDOW && files[(size_t)i].srcHwnd == target) {
                newIdx = i;
                newId = files[(size_t)i].id;
                if (!title.empty()) files[(size_t)i].name = title;
                break;
            }
        }
        if (newIdx < 0) {
            CastFile f;
            f.id = store.nextId++;
            f.rev = 1;
            f.kind = FK_WINDOW;
            f.state = 1;
            f.srcHwnd = target;
            f.name = title.empty() ? LStr(L"窗口投屏", L"Window Cast") : title;
            f.status = LStr(L"窗口投屏", L"Window Cast");
            if (g_mainFileId == 0) g_mainFileId = f.id;
            AddIdToActiveGroupLocked(f.id);
            newId = f.id;
            newIdx = (int)files.size();
            files.push_back(f);
            ++store.rev;
        }
    }
    if (newIdx < 0 || newId == 0) return false;
    g_previewMode = 0;
    g_tabSel = 0;
    g_srcMode = 3;
    g_libTab = 0;
    g_fileSearch.clear();
    if (g_editSearch) SetWindowTextW(g_editSearch, L"");
    g_fileSel = newIdx;
    g_fileSlide = 0;
    g_fileScroll = std::max(0, newIdx - 2);
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            g_prevStyle = files[(size_t)g_fileSel].style;
            g_prevFileId = newId;
            g_groupSelId[g_presetGroup] = newId;
            g_groupSlide[g_presetGroup] = 0;
        }
    }
    g_progPaused.store(false);
    LayoutEditControls(hw);
    ApplySourceLive();
    ActivateSelectedMaterialFocus();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
    return true;
}

void ClearCastFiles(HWND hw) {
    std::vector<std::wstring> cacheDirs;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        for (const auto& f : store.files) {
            if (f.kind == FK_PPT || f.kind == FK_OTHER || f.kind == FK_PDF) {
                cacheDirs.push_back(FileCacheRoot() + L"\\doc_" + std::to_wstring(GetCurrentProcessId()) +
                                    L"_" + std::to_wstring(f.id));
            }
        }
        store.files.clear();
        ++store.rev;
    }
    for (const auto& d : cacheDirs) RemoveDirTree(d);
    g_fileSel = -1;
    g_fileSlide = 0;
    g_fileScroll = 0;
    g_fileHover = -1;
    g_mainFileId = 0;
    for (int i = 0; i < 4; ++i) { g_groupSlots[i].clear(); g_groupSelId[i] = 0; g_groupSlide[i] = 0; }
    g_progPaused.store(false);
    if (g_previewMode) { g_previewMode = 0; g_prevStyle = CastStyle(); }
    ApplySourceLive();
    ExitAllNativePptShows();
}

void OpenAddFileDialog(HWND hw) {
    std::vector<wchar_t> buf(65536, 0);
    std::wstring filter = LStr(L"图片 / 视频 / 演示文稿 / 文档", L"Images / Videos / Presentations / Documents");
    filter.push_back(L'\0');
    filter += L"*.png;*.jpg;*.jpeg;*.jfif;*.bmp;*.gif;*.tif;*.tiff;*.webp;*.ico;*.heic;*.avif;"
              L"*.mp4;*.mov;*.m4v;*.avi;*.wmv;*.mkv;*.webm;*.mpg;*.mpeg;*.ts;*.mts;*.3gp;"
              L"*.ppt;*.pptx;*.pps;*.ppsx;*.pptm;*.ppsm;*.dps;*.pdf;*.doc;*.docx;*.xls;*.xlsx;*.txt";
    filter.push_back(L'\0');
    filter += LStr(L"所有文件 (*.*)", L"All files (*.*)");
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hw;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrTitle = LStr(L"选择要投屏的文件（可多选）", L"Choose files to cast (multiple allowed)");
    ofn.Flags = OFN_ALLOWMULTISELECT | OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY;
    if (!GetOpenFileNameW(&ofn)) return;
    std::vector<std::wstring> paths;
    const wchar_t* p = buf.data();
    const std::wstring first = p;
    p += first.size() + 1;
    if (*p == L'\0') {
        paths.push_back(first);
    } else {
        std::wstring dir = first;
        if (!dir.empty() && dir.back() != L'\\' && dir.back() != L'/') dir.push_back(L'\\');
        while (*p) {
            std::wstring nm = p;
            paths.push_back(dir + nm);
            p += nm.size() + 1;
        }
    }
    AddCastFiles(hw, paths);
}

// ---------------------------------------------------------------- 播控台工程保存 / 打开
std::string CastProjEsc(const std::wstring& w) {
    const std::string u = Utf8FromWide(w);
    std::string o;
    o.reserve(u.size() + 8);
    for (char c : u) {
        if (c == '\\') o += "\\\\";
        else if (c == '\n') o += "\\n";
        else if (c == '\r') o += "\\r";
        else if (c == '\t') o += "\\t";
        else o += c;
    }
    return o;
}

std::wstring CastProjUnesc(const std::string& s) {
    std::string u;
    u.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            const char c = s[++i];
            if (c == 'n') u += '\n';
            else if (c == 'r') u += '\r';
            else if (c == 't') u += '\t';
            else if (c == '\\') u += '\\';
            else { u += '\\'; u += c; }
        } else {
            u += s[i];
        }
    }
    return WideFromUtf8(u);
}

bool CastProjWriteFile(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wr = 0;
    BOOL ok = data.empty() ? TRUE : WriteFile(h, data.data(), (DWORD)data.size(), &wr, nullptr);
    if (ok && wr != data.size()) ok = FALSE;
    if (ok) FlushFileBuffers(h);
    CloseHandle(h);
    return ok != FALSE;
}

bool CastProjReadFile(const std::wstring& path, std::string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz = {};
    bool ok = false;
    if (GetFileSizeEx(h, &sz) && sz.QuadPart >= 0 && sz.QuadPart <= 32ll * 1024 * 1024) {
        out.resize((size_t)sz.QuadPart);
        DWORD rd = 0;
        BOOL rok = out.empty() ? TRUE : ReadFile(h, &out[0], (DWORD)out.size(), &rd, nullptr);
        ok = (rok != FALSE && rd == out.size());
    }
    CloseHandle(h);
    return ok;
}

std::string CastProjStyleCsv(const CastStyle& s) {
    char buf[512] = {};
    snprintf(buf, sizeof(buf),
             "%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d,%d",
             s.keepAspect, s.opacity, s.rotation, s.speedPct, s.posX, s.posY, s.scalePct,
             s.volume, s.playFromStart, s.loopOnce, s.endAutoNext, s.trimEnabled, s.trimEndPct,
             s.blendMode, s.useAlpha, s.mirror, s.fitCover, s.showTimecode, s.border, s.colorBoost, s.rgbCorrect);
    return buf;
}

bool CastProjParseStyle(const std::string& v, CastStyle& s) {
    int a[21] = {};
    int n = 0;
    size_t pos = 0;
    while (pos <= v.size() && n < 21) {
        const size_t e = v.find(',', pos);
        const std::string tok = (e == std::string::npos) ? v.substr(pos) : v.substr(pos, e - pos);
        if (!tok.empty()) a[n] = (int)std::strtol(tok.c_str(), nullptr, 10);
        ++n;
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    if (n < 21) return false;
    CastStyle t;
    t.keepAspect = a[0] ? 1 : 0;
    t.opacity = std::max(0, std::min(100, a[1]));
    t.rotation = ((((a[2] % 360) + 360) % 360) / 90) * 90;
    t.speedPct = std::max(25, std::min(200, a[3]));
    t.posX = std::max(-1200, std::min(1200, a[4]));
    t.posY = std::max(-800, std::min(800, a[5]));
    t.scalePct = std::max(10, std::min(300, a[6]));
    t.volume = std::max(0, std::min(100, a[7]));
    t.playFromStart = a[8] ? 1 : 0;
    t.loopOnce = a[9] ? 1 : 0;
    t.endAutoNext = a[10] ? 1 : 0;
    t.trimEnabled = a[11] ? 1 : 0;
    t.trimEndPct = std::max(10, std::min(100, a[12]));
    t.blendMode = ((a[13] % 2) + 2) % 2;
    t.useAlpha = a[14] ? 1 : 0;
    t.mirror = a[15] ? 1 : 0;
    t.fitCover = a[16] ? 1 : 0;
    t.showTimecode = a[17] ? 1 : 0;
    t.border = a[18] ? 1 : 0;
    t.colorBoost = ((a[19] % 3) + 3) % 3;
    t.rgbCorrect = a[20] ? 1 : 0;
    s = t;
    return true;
}

bool SaveCastProjectFile(const std::wstring& path, std::wstring& err) {
    std::vector<CastFile> files;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        files = g_castFileStore->files;
    }
    if (g_previewMode && g_prevFileId != 0) {
        for (auto& f : files) if (f.id == g_prevFileId) { f.style = g_prevStyle; f.lastSlide = g_fileSlide; }
    }
    std::vector<int> oldToNew(files.size(), -1);
    int fileCount = 0;
    for (size_t i = 0; i < files.size(); ++i) {
        if (files[i].kind == FK_WINDOW) continue;   // 窗口句柄无法跨进程保存
        oldToNew[i] = fileCount++;
    }
    auto oldIndexById = [&](uint64_t id) -> int {
        if (id == 0) return -1;
        for (size_t i = 0; i < files.size(); ++i) if (files[i].id == id) return (int)i;
        return -1;
    };
    auto mapIdToNew = [&](uint64_t id) -> int {
        const int oi = oldIndexById(id);
        return (oi >= 0) ? oldToNew[(size_t)oi] : -1;
    };
    std::string out;
    out.reserve(4096);
    out += "3A-CAST-PROJECT 1\r\n";
    out += "preset_group=" + std::to_string(std::max(0, std::min(3, g_presetGroup))) + "\r\n";
    out += "playlist_rows=" + std::to_string(g_playlistRows == 1 ? 1 : 2) + "\r\n";
    out += "show_guides=" + std::to_string(g_showGuides ? 1 : 0) + "\r\n";
    out += "main=" + std::to_string(mapIdToNew(g_mainFileId)) + "\r\n";
    const int selOld = (g_fileSel >= 0 && g_fileSel < (int)files.size()) ? g_fileSel : -1;
    const int selNew = (selOld >= 0) ? oldToNew[(size_t)selOld] : -1;
    out += "selected=" + std::to_string(selNew) + "\r\n";
    out += "selected_slide=" + std::to_string(std::max(0, g_fileSlide)) + "\r\n";
    out += "file_count=" + std::to_string(fileCount) + "\r\n";
    for (size_t i = 0; i < files.size(); ++i) {
        const int idx = oldToNew[i];
        if (idx < 0) continue;
        const std::string pfx = "file." + std::to_string(idx) + ".";
        const CastFile& f = files[i];
        out += pfx + "path=" + CastProjEsc(f.path) + "\r\n";
        out += pfx + "kind=" + std::to_string((int)f.kind) + "\r\n";
        out += pfx + "style=" + CastProjStyleCsv(f.style) + "\r\n";
        out += pfx + "last_slide=" + std::to_string(std::max(0, f.lastSlide)) + "\r\n";
    }
    for (int g = 0; g < 4; ++g) {
        const std::string pfx = "group." + std::to_string(g) + ".";
        out += pfx + "sel=" + std::to_string(mapIdToNew(g_groupSelId[g])) + "\r\n";
        out += pfx + "slide=" + std::to_string(std::max(0, g_groupSlide[g])) + "\r\n";
    }
    for (int g = 1; g < 4; ++g) {
        std::vector<int> slots;
        for (uint64_t id : g_groupSlots[g]) {
            const int ni = mapIdToNew(id);
            if (ni < 0) continue;
            if (std::find(slots.begin(), slots.end(), ni) == slots.end()) slots.push_back(ni);
        }
        const std::string pfx = "group." + std::to_string(g) + ".";
        out += pfx + "count=" + std::to_string(slots.size()) + "\r\n";
        for (size_t k = 0; k < slots.size(); ++k)
            out += pfx + "slot." + std::to_string(k) + "=" + std::to_string(slots[k]) + "\r\n";
    }
    if (!CastProjWriteFile(path, out)) {
        err = LStr(L"无法写入工程文件，请检查保存路径是否可写。", L"Cannot write project file; check the save path.");
        return false;
    }
    return true;
}

bool LoadCastProjectFile(const std::wstring& path, std::wstring& err, int& outCount) {
    outCount = 0;
    std::string bytes;
    if (!CastProjReadFile(path, bytes)) {
        err = LStr(L"无法读取工程文件（文件不存在或没有权限）。", L"Cannot read project file (missing or no permission).");
        return false;
    }
    if (bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF &&
        (unsigned char)bytes[1] == 0xBB && (unsigned char)bytes[2] == 0xBF) {
        bytes.erase(0, 3);
    }
    std::map<std::string, std::string> kv;
    bool headerOk = false;
    size_t pos = 0;
    while (pos <= bytes.size()) {
        size_t e = bytes.find('\n', pos);
        std::string line = (e == std::string::npos) ? bytes.substr(pos) : bytes.substr(pos, e - pos);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!headerOk) {
            if (line.rfind("3A-CAST-PROJECT", 0) == 0) headerOk = true;
            else if (!line.empty()) {
                err = LStr(L"不是有效的 3A播控台工程文件。", L"Not a valid 3A Console project file.");
                return false;
            }
        } else if (!line.empty()) {
            const size_t eq = line.find('=');
            if (eq != std::string::npos) kv[line.substr(0, eq)] = line.substr(eq + 1);
        }
        if (e == std::string::npos) break;
        pos = e + 1;
    }
    if (!headerOk) {
        err = LStr(L"不是有效的 3A播控台工程文件。", L"Not a valid 3A Console project file.");
        return false;
    }
    auto getStr = [&](const std::string& k) -> std::string {
        auto it = kv.find(k);
        return (it == kv.end()) ? std::string() : it->second;
    };
    auto getInt = [&](const std::string& k, int def) -> int {
        auto it = kv.find(k);
        if (it == kv.end() || it->second.empty()) return def;
        return (int)std::strtol(it->second.c_str(), nullptr, 10);
    };
    const int fc = getInt("file_count", 0);
    if (fc < 0 || fc > 2000) {
        err = LStr(L"工程文件中的素材数量无效。", L"Invalid media count in project file.");
        return false;
    }
    std::vector<CastFile> nf;
    nf.reserve((size_t)fc);
    for (int i = 0; i < fc; ++i) {
        const std::string pfx = "file." + std::to_string(i) + ".";
        const std::wstring fp = CastProjUnesc(getStr(pfx + "path"));
        if (fp.empty()) continue;
        CastFile f;
        f.rev = 1;
        f.path = fp;
        f.name = FileNameOf(fp);
        const int k = getInt(pfx + "kind", -1);
        if (k >= 0 && k <= (int)FK_PDF) f.kind = (FileKind)k;
        else f.kind = KindOfFile(fp);
        if (f.kind == FK_WINDOW) continue;
        CastStyle st;
        if (CastProjParseStyle(getStr(pfx + "style"), st)) f.style = st;
        f.lastSlide = std::max(0, getInt(pfx + "last_slide", 0));
        const DWORD attr = GetFileAttributesW(fp.c_str());
        const bool exists = (attr != INVALID_FILE_ATTRIBUTES && !(attr & FILE_ATTRIBUTE_DIRECTORY));
        if (!exists) {
            f.state = 2;
            f.error = LStr(L"文件不存在（打开工程时未找到）", L"File missing (not found when opening project)");
            f.status = LStr(L"文件缺失", L"Missing");
        } else if (f.kind == FK_IMAGE || f.kind == FK_VIDEO) {
            f.state = 1;
            f.slides.push_back(fp);
            f.status = (f.kind == FK_IMAGE) ? LStr(L"图片", L"Image") : LStr(L"视频", L"Video");
        } else {
            f.state = 0;   // PPT / PDF / 其它文档：后台重新解析渲染
        }
        nf.push_back(std::move(f));
    }
    std::vector<std::wstring> oldDirs;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        for (const auto& f : g_castFileStore->files) {
            if (f.kind == FK_PPT || f.kind == FK_OTHER || f.kind == FK_PDF) {
                oldDirs.push_back(FileCacheRoot() + L"\\doc_" + std::to_wstring(GetCurrentProcessId()) +
                                  L"_" + std::to_wstring(f.id));
            }
        }
        for (auto& f : nf) f.id = g_castFileStore->nextId++;
        g_castFileStore->files = nf;
        ++g_castFileStore->rev;
    }
    if (g_sendUiOn.load()) StopSending();
    ExitAllNativePptShows();
    for (const auto& d : oldDirs) RemoveDirTree(d);

    auto oldIndexToId = [&](int idx) -> uint64_t {
        return (idx >= 0 && idx < (int)nf.size()) ? nf[(size_t)idx].id : 0;
    };
    const int mainIdx = getInt("main", -1);
    g_mainFileId = oldIndexToId(mainIdx);
    if (g_mainFileId == 0 && !nf.empty()) g_mainFileId = nf[0].id;
    const int selIdx = getInt("selected", -1);
    g_fileSel = (selIdx >= 0 && selIdx < (int)nf.size()) ? selIdx : (nf.empty() ? -1 : 0);
    g_fileSlide = std::max(0, getInt("selected_slide", 0));
    if (g_fileSel >= 0 && nf[(size_t)g_fileSel].slides.size() <= 1) g_fileSlide = 0;
    g_presetGroup = std::max(0, std::min(3, getInt("preset_group", 0)));
    g_playlistRows = (getInt("playlist_rows", 2) == 1) ? 1 : 2;
    g_showGuides = getInt("show_guides", 1) ? 1 : 0;
    for (int g = 0; g < 4; ++g) {
        const std::string pfx = "group." + std::to_string(g) + ".";
        g_groupSlots[g].clear();
        g_groupSelId[g] = oldIndexToId(getInt(pfx + "sel", -1));
        g_groupSlide[g] = std::max(0, getInt(pfx + "slide", 0));
        if (g > 0) {
            const int cnt = std::max(0, std::min(18, getInt(pfx + "count", 0)));
            for (int j = 0; j < cnt; ++j) {
                const uint64_t id = oldIndexToId(getInt(pfx + "slot." + std::to_string(j), -1));
                if (id != 0 && std::find(g_groupSlots[g].begin(), g_groupSlots[g].end(), id) == g_groupSlots[g].end())
                    g_groupSlots[g].push_back(id);
            }
        }
    }
    if (g_groupSelId[0] == 0 && g_fileSel >= 0 && g_fileSel < (int)nf.size())
        g_groupSelId[0] = nf[(size_t)g_fileSel].id;

    g_previewMode = 0;
    g_prevStyle = CastStyle();
    g_prevFileId = 0;
    g_prevSlide = 0;
    g_tabSel = 0;
    g_srcMode = 3;
    g_libTab = 0;
    g_fileSearch.clear();
    if (g_editSearch) SetWindowTextW(g_editSearch, L"");
    g_fileHover = -1;
    g_fileScroll = std::max(0, g_fileSel - 2);
    g_propTab = 0;
    g_progPaused.store(false);

    std::shared_ptr<FileCastStore> store = g_castFileStore;
    for (const auto& f : nf) {
        if (f.state == 0) {
            const uint64_t id = f.id;
            const std::wstring fp = f.path;
            const FileKind kind = f.kind;
            std::thread([store, id, fp, kind]() { PrepareDocumentFile(store, id, fp, kind); }).detach();
        }
    }
    LayoutEditControls(g_hwnd);
    ApplySourceLive();
    outCount = (int)nf.size();
    return true;
}

void SaveCastProject(HWND hw) {
    std::vector<wchar_t> buf(4096, 0);
    wcscpy_s(buf.data(), buf.size(), L"播控工程.3acast");
    std::wstring filter = LStr(L"3A播控台工程 (*.3acast)", L"3A Console Project (*.3acast)");
    filter.push_back(L'\0');
    filter += L"*.3acast";
    filter.push_back(L'\0');
    filter += LStr(L"所有文件 (*.*)", L"All files (*.*)");
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hw;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrDefExt = L"3acast";
    ofn.lpstrTitle = LStr(L"保存播控台工程", L"Save Console Project");
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return;
    std::wstring err;
    if (!SaveCastProjectFile(buf.data(), err)) {
        MessageBoxW(hw, err.c_str(), L"3A播控台 · 保存工程", MB_OK | MB_ICONERROR);
        return;
    }
    MessageBoxW(hw, L"工程已保存。", L"3A播控台 · 保存工程", MB_OK | MB_ICONINFORMATION);
    if (hw && IsWindow(hw)) InvalidateRect(hw, nullptr, FALSE);
    (void)hw;
}

void OpenCastProject(HWND hw) {
    std::vector<wchar_t> buf(4096, 0);
    std::wstring filter = LStr(L"3A播控台工程 (*.3acast)", L"3A Console Project (*.3acast)");
    filter.push_back(L'\0');
    filter += L"*.3acast";
    filter.push_back(L'\0');
    filter += LStr(L"所有文件 (*.*)", L"All files (*.*)");
    filter.push_back(L'\0');
    filter += L"*.*";
    filter.push_back(L'\0');
    filter.push_back(L'\0');
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = hw;
    ofn.lpstrFilter = filter.c_str();
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.lpstrDefExt = L"3acast";
    ofn.lpstrTitle = LStr(L"打开播控台工程", L"Open Console Project");
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_HIDEREADONLY | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return;
    std::wstring err;
    int count = 0;
    if (!LoadCastProjectFile(buf.data(), err, count)) {
        MessageBoxW(hw, err.c_str(), L"3A播控台 · 打开工程", MB_OK | MB_ICONERROR);
        return;
    }
    if (hw && IsWindow(hw)) InvalidateRect(hw, nullptr, FALSE);
}

bool SourceValidForStart() {
    if (g_srcMode == 0 || g_srcMode == 3) return true;
    if (g_srcMode == 1) return g_winSel >= 0 && g_winSel < (int)g_wins.size() && g_wins[g_winSel].hwnd && IsWindow(g_wins[g_winSel].hwnd);
    return g_regionSet && (g_region.right - g_region.left) >= 24 && (g_region.bottom - g_region.top) >= 24;
}

void StartSending(HWND hw) {
    if (g_sendUiOn.load()) return;
    if (!SourceValidForStart()) {
        SetSendStatus(g_srcMode == 1 ? LStr(L"请先从列表中选择要投屏的窗口", L"Select a window from the list first")
                                     : LStr(L"请先点击「框选区域…」选择要投屏的区域", L"Select a capture region first"));
        UpdateSendStatusLabel();
        return;
    }
    if (!g_previewMode) ReturnToMainScreen(hw, false);
    PushSourceToWorker();
    g_sendPort = kDefaultPort;
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(g_sendPort);
    StartSendThread();
    g_sendUiOn.store(true);
    StartProgramOutput();
    if (!g_previewMode) ActivateSelectedMaterialFocus();
    Sleep(50);
    UpdateSendStatusLabel();
}

void RefreshWindowList() {
    HWND prev = nullptr;
    if (g_winSel >= 0 && g_winSel < (int)g_wins.size()) prev = g_wins[g_winSel].hwnd;
    g_wins.clear();
    EnumWindows(EnumCandidates, 0);
    int cur = -1;
    if (prev) {
        for (size_t i = 0; i < g_wins.size(); ++i) if (g_wins[i].hwnd == prev) { cur = (int)i; break; }
    }
    if (cur < 0 && !g_wins.empty()) cur = 0;
    g_winSel = cur;
    g_winScroll = 0;
    PushSourceToWorker();
    if (g_hwnd && g_sendUiOn.load() && g_srcMode == 1) {
        bool c0 = false; int f0 = 0;
        GetSendStatus(c0, f0);
        if (c0) SetSendStatus(LStr(L"已切换投屏内容：", L"Switched cast content: ") + SourceDisplayName(), true, 0);
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

void ApplySourceLive() {
    if (g_previewMode) {
        if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    PushSourceToWorker();
    if (g_sendUiOn.load()) {
        // 投屏过程中切换内容立即生效，接收端下一帧即跟随（未连接时保持“等待连接”状态文字）
        bool c0 = false; int f0 = 0;
        GetSendStatus(c0, f0);
        if (c0) SetSendStatus(LStr(L"已切换投屏内容：", L"Switched cast content: ") + SourceDisplayName(), true, 0);
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

bool CurrentIsMainFile() {
    if (g_mainFileId == 0) return false;
    std::lock_guard<std::mutex> lk(g_castFileStore->mu);
    const auto& files = g_castFileStore->files;
    return g_fileSel >= 0 && g_fileSel < (int)files.size() &&
           files[(size_t)g_fileSel].id == g_mainFileId;
}

// 回到已设置的主画面（每次切换 / 素材播完 / PPT 放映结束自动调用）
bool ReturnToMainScreen(HWND hw, bool activateFocus) {
    if (g_mainFileId == 0) return false;
    int idx = -1;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        for (int i = 0; i < (int)files.size(); ++i) {
            if (files[(size_t)i].id == g_mainFileId) { idx = i; break; }
        }
        if (idx < 0) return false;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size())
            files[(size_t)g_fileSel].lastSlide = g_fileSlide;
        if (g_presetGroup > 0) {
            auto& gs = g_groupSlots[g_presetGroup];
            if (std::find(gs.begin(), gs.end(), g_mainFileId) == gs.end()) gs.push_back(g_mainFileId);
        }
        g_fileSel = idx;
        g_fileSlide = 0;
        g_groupSelId[g_presetGroup] = g_mainFileId;
        g_groupSlide[g_presetGroup] = 0;
        if (g_previewMode) {
            g_prevStyle = files[(size_t)idx].style;
            g_prevFileId = g_mainFileId;
            g_prevSlide = 0;
        }
    }
    g_progPaused.store(false);
    ApplySourceLive();
    if (activateFocus && !g_previewMode) ActivateSelectedMaterialFocus();
    if (hw && IsWindow(hw)) InvalidateRect(hw, nullptr, FALSE);
    return true;
}

void StopSending() {
    g_sendUiOn.store(false);
    StopProgramOutput();
    StopSendThread();
    g_activeSendPort.store(0);
    HideAllNativePptShows();
    UpdateSendStatusLabel();
}

void ToggleSending(HWND hw) {
    if (g_sendUiOn.load()) StopSending();
    else StartSending(hw);
}

void SaveRecvSettings(const std::wstring& ip, int port) {
    const std::wstring ini = UserCfgFile(L"cast.ini");
    WritePrivateProfileStringW(L"cast", L"ip", ip.c_str(), ini.c_str());
    wchar_t pb[32] = {};
    swprintf_s(pb, L"%d", port);
    WritePrivateProfileStringW(L"cast", L"port", pb, ini.c_str());
}

bool LaunchViewer(const std::wstring& ip, int port) {
    const std::wstring exe = SelfExePath();
    if (exe.empty()) return false;
    const std::wstring args = L"--cast-viewer \"" + ip + L"\" " + std::to_wstring(port);
    std::wstring dir;
    const size_t sl = exe.find_last_of(L"\\/");
    if (sl != std::wstring::npos) dir = exe.substr(0, sl);
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"open";
    sei.lpFile = exe.c_str();
    sei.lpParameters = args.c_str();
    sei.lpDirectory = dir.empty() ? nullptr : dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    AllowSetForegroundWindow(ASFW_ANY);
    if (!ShellExecuteExW(&sei)) return false;
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

std::wstring DefaultRecvStatusText() {
    return LStr(L"点「搜索设备」自动查找已打开 3A播控台 的电脑 · 支持网线直连",
                L"Click Search to find PCs with 3A Broadcast Console open · works over a direct Ethernet cable");
}

void SelectDevice(int idx, bool fillEdits) {
    if (idx < 0 || idx >= (int)g_devs.size()) return;
    g_devSel = idx;
    if (fillEdits) {
        if (g_editRecvIp) SetWindowTextW(g_editRecvIp, g_devs[idx].ip.c_str());
        if (g_editRecvPort) SetWindowTextW(g_editRecvPort, std::to_wstring(g_devs[idx].port).c_str());
    }
}

void SearchDevices(HWND hw) {
    if (g_searching) return;
    g_searching = true;
    g_recvStatus = LStr(L"正在搜索局域网 / 网线直连的发送端…", L"Searching for senders on LAN / direct cable…");
    InvalidateRect(hw, nullptr, FALSE);
    UpdateWindow(hw);
    EnsureWinsock();
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        g_searching = false;
        g_recvStatus = LStr(L"网络初始化失败", L"Network init failed");
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    BOOL on = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, (const char*)&on, sizeof(on));
    sockaddr_in bindAddr = {};
    bindAddr.sin_family = AF_INET;
    bindAddr.sin_addr.s_addr = INADDR_ANY;
    bindAddr.sin_port = 0;
    bind(s, (sockaddr*)&bindAddr, sizeof(bindAddr));
    DWORD rtv = 110;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char*)&rtv, sizeof(rtv));

    const std::vector<in_addr> bcasts = LocalBroadcastAddrs();
    const char* req = "WSC_DISCOVER_V1";
    const int reqLen = (int)strlen(req);
    std::vector<DiscDev> found;
    const DWORD start = GetTickCount();
    DWORD nextSend = 0;
    int sent = 0;
    while (GetTickCount() - start < 1500) {
        const DWORD now = GetTickCount();
        if (sent < 3 && now >= nextSend) {
            for (const auto& ba : bcasts) {
                sockaddr_in to = {};
                to.sin_family = AF_INET;
                to.sin_addr = ba;
                to.sin_port = htons((u_short)kDefaultPort);
                sendto(s, req, reqLen, 0, (sockaddr*)&to, sizeof(to));
            }
            ++sent;
            nextSend = now + 380;
        }
        sockaddr_in from = {};
        int fl = sizeof(from);
        char buf[512];
        int n = recvfrom(s, buf, sizeof(buf) - 1, 0, (sockaddr*)&from, &fl);
        if (n <= 0) continue;
        buf[n] = 0;
        if (strncmp(buf, "WSC_SENDER|", 11) != 0) continue;
        // WSC_SENDER|<pid>|<port>|<casting>|<hostname>
        std::string payload(buf + 11);
        std::vector<std::string> tok;
        size_t p = 0;
        while (true) {
            size_t q = payload.find('|', p);
            if (q == std::string::npos) { tok.push_back(payload.substr(p)); break; }
            tok.push_back(payload.substr(p, q - p));
            p = q + 1;
        }
        if (tok.size() < 4) continue;
        const unsigned long pid = strtoul(tok[0].c_str(), nullptr, 10);
        if (pid == (unsigned long)GetCurrentProcessId()) continue;
        const int port = ParsePort(WideFromUtf8(tok[1]), kDefaultPort);
        if (port <= 0) continue;
        char ipbuf[64] = {};
        if (!inet_ntop(AF_INET, &from.sin_addr, ipbuf, sizeof(ipbuf))) continue;
        std::wstring ip = WideFromUtf8(ipbuf);
        if (ip.empty() || ip == L"0.0.0.0") continue;
        DiscDev d;
        d.name = WideFromUtf8(tok[3]);
        if (d.name.empty()) d.name = L"3A播控台";
        d.ip = ip;
        d.port = port;
        d.casting = (tok[2] == "1");
        auto ipRank = [](const std::wstring& s) {
            // 网线直连的 169.254.x.x 链路本地地址优先，其次才是同一局域网/路由网络地址
            if (s.rfind(L"169.254.", 0) == 0) return 0;
            if (s.rfind(L"192.168.", 0) == 0) return 1;
            if (s.rfind(L"10.", 0) == 0) return 2;
            if (s.rfind(L"172.", 0) == 0) return 3;
            return 4;
        };
        // 同一发送端可能在多个网卡（含虚拟网卡 / 网线直连 169.254.x.x）上被多次应答：按进程去重，保留最优先的地址
        bool merged = false;
        for (auto& e : found) {
            if (e.port == d.port && e.name == d.name && e.pidTag == pid) {
                if (ipRank(d.ip) < ipRank(e.ip)) e.ip = d.ip;
                e.casting = d.casting;
                merged = true;
                break;
            }
        }
        if (merged) continue;
        d.pidTag = pid;
        found.push_back(d);
    }
    closesocket(s);
    std::sort(found.begin(), found.end(), [](const DiscDev& a, const DiscDev& b) { return a.ip < b.ip; });
    g_devs = found;
    g_devScroll = 0;
    g_devSel = g_devs.empty() ? -1 : 0;
    if (g_devSel >= 0) SelectDevice(g_devSel, true);
    g_searching = false;
    if (g_devs.empty()) {
        g_recvStatus = LStr(L"未发现发送端：请确认对方已打开 3A播控台，并用网线直连或连接同一局域网",
                            L"No sender found: make sure 3A Broadcast Console is open on the other PC and both are on a direct cable or the same LAN");
    } else {
        g_recvStatus = Fmt(LStr(L"发现 %d 台发送端，已选中第 1 台，点击「连接并投屏」即可全屏接收",
                                L"Found %d sender(s); first selected. Click Connect & Cast to receive full screen"),
                           (int)g_devs.size());
    }
    InvalidateRect(hw, nullptr, FALSE);
}

void HandleRecvConnect(HWND hw) {
    std::wstring ip = Trim(GetEditText(g_editRecvIp));
    if (ip.empty()) {
        g_recvStatus = LStr(L"请先搜索并选择发送端，或手动输入发送端 IP 地址", L"Search and select a sender first, or enter its IP address");
        g_recvFlashUntil = GetTickCount() + 2500;
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    const int port = ParsePort(GetEditText(g_editRecvPort), 0);
    if (port <= 0) {
        g_recvStatus = LStr(L"请输入有效端口（1–65535）", L"Enter a valid port (1–65535)");
        g_recvFlashUntil = GetTickCount() + 2500;
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    SaveRecvSettings(ip, port);
    if (LaunchViewer(ip, port)) {
        g_recvStatus = Fmt(LStr(L"已打开全屏接收窗口：%ls:%d · 按 Esc 退出", L"Full-screen receiver opened: %ls:%d · press Esc to exit"),
                           ip.c_str(), port);
    } else {
        g_recvStatus = LStr(L"打开接收窗口失败", L"Failed to open receiver window");
    }
    g_recvFlashUntil = GetTickCount() + 4000;
    InvalidateRect(hw, nullptr, FALSE);
}

// ------------------------------------------------ 有线投屏：显示器枚举 / 镜像窗口 / 采集线程

BOOL CALLBACK EnumMonProc(HMONITOR hm, HDC, LPRECT, LPARAM lp) {
    auto* vec = (std::vector<WiredMon>*)lp;
    MONITORINFOEXW mi = {};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(hm, &mi)) return TRUE;
    if (mi.dwFlags & MONITORINFOF_PRIMARY) return TRUE;   // 只列出外接电视 / 投影仪（扩展屏）
    WiredMon m;
    m.rc = mi.rcMonitor;
    m.hmon = hm;
    m.device = mi.szDevice;
    DISPLAY_DEVICEW dd = {};
    dd.cb = sizeof(dd);
    if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0) && dd.DeviceString[0]) m.name = dd.DeviceString;
    if (m.name.empty()) m.name = Fmt(LStr(L"外接显示器 %d", L"External display %d"), (int)vec->size() + 1);
    vec->push_back(m);
    return TRUE;
}

void RefreshMonitors() {
    std::wstring prevDev;
    if (g_monSel >= 0 && g_monSel < (int)g_mons.size()) prevDev = g_mons[g_monSel].device;
    std::vector<WiredMon> fresh;
    EnumDisplayMonitors(nullptr, nullptr, EnumMonProc, (LPARAM)&fresh);
    g_mons.swap(fresh);
    g_monScroll = 0;
    g_monHover = -1;
    g_monSel = -1;
    if (!prevDev.empty()) {
        for (size_t i = 0; i < g_mons.size(); ++i) {
            if (g_mons[i].device == prevDev) { g_monSel = (int)i; break; }
        }
    }
    if (g_monSel < 0 && !g_mons.empty()) g_monSel = 0;
    if (g_mons.empty()) {
        g_wiredStatus = LStr(L"未检测到外接电视 / 投影仪：请用 HDMI / Type-C / DP 线连接，并点击「扩展显示」",
                             L"No external TV / projector found: connect via HDMI / Type-C / DP and click Extend Display");
    } else {
        g_wiredStatus.clear();
    }
}

void UpdateWiredSource() {
    HWND hw = nullptr;
    if (g_wiredMode == 1 && g_winSel >= 0 && g_winSel < (int)g_wins.size()) hw = g_wins[g_winSel].hwnd;
    std::lock_guard<std::mutex> lk(g_wiredSrcMu);
    g_wiredSrcType = g_wiredMode;
    g_wiredSrcHwnd = hw;
    g_wiredSrcRegion = g_region;
}

void EnableExtendDisplay(HWND hw) {
    g_wiredStatus = LStr(L"正在切换为「扩展这些显示器」…", L"Switching to Extend these displays…");
    if (hw) { InvalidateRect(hw, nullptr, FALSE); UpdateWindow(hw); }
    SHELLEXECUTEINFOW sei = {};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = L"DisplaySwitch.exe";
    sei.lpParameters = L"/extend";
    sei.nShow = SW_SHOWNORMAL;
    ShellExecuteExW(&sei);
    Sleep(1500);
    RefreshMonitors();
    if (!g_mons.empty()) g_wiredStatus = LStr(L"已切换为扩展显示，请选择电视 / 投影仪后开始投屏", L"Extended display enabled. Pick a TV / projector and start casting");
    else g_wiredStatus = LStr(L"仍未检测到外接显示器：请确认线缆插牢，并在 Windows「显示设置」中检查", L"Still no external display: check the cable and Windows Display settings");
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void DrawMirror(HDC outDC, int cw, int ch) {
    HDC mem = CreateCompatibleDC(outDC);
    HBITMAP bmp = CreateCompatibleBitmap(outDC, std::max(1, cw), std::max(1, ch));
    HGDIOBJ old = SelectObject(mem, bmp);
    RECT full = { 0, 0, cw, ch };
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &full, black);
    DeleteObject(black);

    {
        std::lock_guard<std::mutex> lk(g_wiredFrameMu);
        if (g_wiredSeq != g_mirrorSeenSeq) {
            g_mirrorFront.swap(g_wiredFrame);
            g_mirrorW = g_wiredFW;
            g_mirrorH = g_wiredFH;
            g_mirrorSeenSeq = g_wiredSeq;
        }
    }
    const int fw = g_mirrorW, fh = g_mirrorH;
    if (!g_mirrorFront.empty() && fw > 0 && fh > 0) {
        const double sc = std::min((double)cw / fw, (double)ch / fh);
        const int dw = std::max(1, (int)(fw * sc + 0.5));
        const int dh = std::max(1, (int)(fh * sc + 0.5));
        const int dx = (cw - dw) / 2;
        const int dy = (ch - dh) / 2;
        BITMAPINFO bi = {};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = fw;
        bi.bmiHeader.biHeight = -fh;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        SetStretchBltMode(mem, HALFTONE);
        SetBrushOrgEx(mem, 0, 0, nullptr);
        StretchDIBits(mem, dx, dy, dw, dh, 0, 0, fw, fh,
                      g_mirrorFront.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    }
    BitBlt(outDC, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK MirrorProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_mirrorHwnd = hw;
        SetTimer(hw, 1, 16, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(hw, &ps);
        RECT cr = {};
        GetClientRect(hw, &cr);
        DrawMirror(dc, std::max(1, (int)cr.right), std::max(1, (int)cr.bottom));
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            bool fresh = false;
            {
                std::lock_guard<std::mutex> lk(g_wiredFrameMu);
                fresh = (g_wiredSeq != g_mirrorSeenSeq);
            }
            if (fresh) InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        SetCursor(nullptr);
        return TRUE;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_hwnd) PostMessageW(g_hwnd, kMsgWiredStop, 0, 0);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        g_wiredRun.store(false);
        if (g_mirrorHwnd == hw) g_mirrorHwnd = nullptr;
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void EnsureMirrorClass() {
    static bool reg = false;
    if (reg) return;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MirrorProc;
    wc.hInstance = hi;
    wc.hCursor = nullptr;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kMirrorClass;
    if (RegisterClassExW(&wc)) reg = true;
}

void WiredWorker() {
    EnsureGdiplus();
    while (g_wiredRun.load()) {
        const DWORD t0 = GetTickCount();
        int st = 0;
        HWND srcHw = nullptr;
        RECT srcRc = {};
        {
            std::lock_guard<std::mutex> lk(g_wiredSrcMu);
            st = g_wiredSrcType;
            srcHw = g_wiredSrcHwnd;
            srcRc = g_wiredSrcRegion;
        }
        CapturedFrame f;
        std::wstring note;
        if (GrabSource(st, srcHw, srcRc, f, note)) {
            std::lock_guard<std::mutex> lk(g_wiredFrameMu);
            g_wiredFrame = std::move(f.bgra);
            g_wiredFW = f.w;
            g_wiredFH = f.h;
            ++g_wiredSeq;
        }
        const DWORD elapsed = GetTickCount() - t0;
        const DWORD target = 45;   // 约 22 FPS，本地镜像足够流畅且占用低
        if (elapsed < target) Sleep(target - elapsed);
    }
}

bool WiredSourceValid() {
    if (g_wiredMode == 0) return true;
    if (g_wiredMode == 1) return g_winSel >= 0 && g_winSel < (int)g_wins.size() && g_wins[g_winSel].hwnd && IsWindow(g_wins[g_winSel].hwnd);
    return g_regionSet && (g_region.right - g_region.left) >= 24 && (g_region.bottom - g_region.top) >= 24;
}

bool StartWiredCast(HWND hw) {
    if (g_wiredOn) return true;
    RefreshMonitors();
    if (g_monSel < 0 || g_monSel >= (int)g_mons.size()) {
        g_wiredStatus = LStr(L"未检测到电视 / 投影仪：请用 HDMI / Type-C / DP 线连接，并点击「扩展显示」",
                             L"No TV / projector detected: connect the cable and click Extend Display");
        if (hw) InvalidateRect(hw, nullptr, FALSE);
        return false;
    }
    if (!WiredSourceValid()) {
        g_wiredStatus = g_wiredMode == 1 ? LStr(L"请先从列表中选择要投屏的窗口", L"Select a window to cast first")
                                         : LStr(L"请先点击「框选区域…」选择要投屏的区域", L"Select a capture region first");
        if (hw) InvalidateRect(hw, nullptr, FALSE);
        return false;
    }
    UpdateWiredSource();
    {
        std::lock_guard<std::mutex> lk(g_wiredFrameMu);
        g_wiredFrame.clear();
        g_wiredFW = g_wiredFH = 0;
        g_mirrorSeenSeq = g_wiredSeq;
    }
    g_mirrorFront.clear();
    g_mirrorW = g_mirrorH = 0;
    EnsureMirrorClass();
    const WiredMon m = g_mons[g_monSel];
    const int mw = m.rc.right - m.rc.left, mh = m.rc.bottom - m.rc.top;
    HWND mirror = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kMirrorClass, L"3A播控台 - 有线投屏", WS_POPUP,
                                  m.rc.left, m.rc.top, std::max(1, mw), std::max(1, mh),
                                  nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!mirror) {
        g_wiredStatus = LStr(L"创建投屏窗口失败", L"Failed to create cast window");
        if (hw) InvalidateRect(hw, nullptr, FALSE);
        return false;
    }
    g_wiredMonName = m.name;
    g_wiredRun.store(true);
    if (g_wiredThread.joinable()) g_wiredThread.join();
    g_wiredThread = std::thread(WiredWorker);
    SetWindowPos(mirror, HWND_TOPMOST, m.rc.left, m.rc.top, std::max(1, mw), std::max(1, mh), SWP_SHOWWINDOW | SWP_NOACTIVATE);
    g_wiredOn = true;
    g_wiredStatus.clear();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
    return true;
}

void StopWiredCast() {
    g_wiredRun.store(false);
    if (g_wiredThread.joinable()) g_wiredThread.join();
    if (g_mirrorHwnd && IsWindow(g_mirrorHwnd)) {
        HWND mh = g_mirrorHwnd;
        g_mirrorHwnd = nullptr;
        DestroyWindow(mh);
    }
    g_wiredOn = false;
    g_mirrorFront.clear();
    g_mirrorW = g_mirrorH = 0;
    {
        std::lock_guard<std::mutex> lk(g_wiredFrameMu);
        g_wiredFrame.clear();
        g_wiredFW = g_wiredFH = 0;
    }
}

// ------------------------------------------------ 绘制

void CastUiText(Gp::Graphics& g, const std::wstring& s, float x, float y, float w, float h, float px,
                bool bold, const Gp::Color& c, int align = 0, bool middle = true) {
    UiText(g, s, x, y, w, h, px + 2.0f, bold, c, align, middle);
}
void CastUiTextMulti(Gp::Graphics& g, const std::wstring& s, float x, float y, float w, float h, float px,
                     bool bold, const Gp::Color& c, int align = 1) {
    UiTextMulti(g, s, x, y, w, h, px + 2.0f, bold, c, align);
}
void DrawBackground(Gp::Graphics& g, const CastUiLayout& l) {
    Gp::SolidBrush bg(Clr(255, 27, 28, 32));
    g.FillRectangle(&bg, 0.0f, 0.0f, l.W, l.H);
}

void DrawHeader(Gp::Graphics& g, const CastUiLayout& l) {
    const Gp::Color cText(255, 220, 222, 228);
    const Gp::Color cMuted(255, 142, 145, 154);
    const Gp::Color cAccent(255, 240, 150, 58);
    const int count = CastFileCount();

    // ---- 顶部菜单栏（参考播控软件：深色菜单条 + 左侧品牌标）
    Gp::SolidBrush mb(Clr(255, 23, 24, 27));
    g.FillRectangle(&mb, 0.0f, 0.0f, l.W, kCastMenuH);
    FillRoundGrad(g, 8.0f, 4.0f, 22.0f, 22.0f, 5.0f, Clr(255, 246, 164, 68), Clr(255, 214, 112, 28));
    CastUiText(g, L"3A", 8.0f, 4.0f, 22.0f, 22.0f, 11.2f, true, Clr(255, 30, 20, 10), 1);
    CastUiText(g, LStr(L"播控台", L"CONSOLE"), 35.0f, 4.0f, 92.0f, 22.0f, 11.0f, true, Clr(255, 240, 241, 245));

    const wchar_t* menus[11] = {
        LStr(L"文件", L"File"), LStr(L"编辑", L"Edit"), LStr(L"资源", L"Res"),
        LStr(L"画布", L"View"), LStr(L"预案", L"Presets"), LStr(L"联机", L"Net"),
        LStr(L"窗口", L"Win"), LStr(L"输出", L"Out"), LStr(L"工具", L"Tools"),
        LStr(L"设置", L"Config"), LStr(L"帮助", L"Help")
    };
    for (int i = 0; i < 11; ++i) {
        const float mx = 150.0f + i * 48.0f;
        const bool hot = (g_hot == 700 + i);
        const bool pressed = (g_press == 700 + i);
        if (hot || pressed) FillRound(g, mx + 1.0f, 3.0f, 44.0f, kCastMenuH - 6.0f, 3.0f, Clr(255, pressed ? 58 : 46, pressed ? 61 : 48, pressed ? 70 : 56));
        CastUiText(g, menus[i], mx, 0.0f, 46.0f, kCastMenuH, 10.0f, i == 0 || hot, hot ? cAccent : Clr(255, 198, 200, 207));
    }
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    const std::wstring proj = Fmt(LStr(L"工程 %04d-%02d-%02d · 播控台", L"Project %04d-%02d-%02d · Console"),
                                  (int)st.wYear, (int)st.wMonth, (int)st.wDay);
    CastUiText(g, proj, l.W - 340.0f, 0.0f, 328.0f, kCastMenuH, 9.4f, false, Clr(255, 138, 141, 150), 2);

    // ---- 第二行工具栏
    Gp::SolidBrush tb(Clr(255, 41, 43, 47));
    g.FillRectangle(&tb, 0.0f, kCastMenuH, l.W, kCastToolH);
    Gp::Pen line(Clr(255, 23, 24, 27), 1.0f);
    g.DrawLine(&line, 0.0f, kCastMenuH, l.W, kCastMenuH);
    Gp::Pen line2(Clr(255, 18, 19, 22), 1.0f);
    g.DrawLine(&line2, 0.0f, kCastMenuH + kCastToolH - 1.0f, l.W, kCastMenuH + kCastToolH - 1.0f);

    // 导入素材（工具栏按钮）
    const RectF ab = FileAddBtnRect(l);
    const bool aHot = (g_hot == 24), aDown = (g_press == 24);
    FillRound(g, ab.X, ab.Y + (aDown ? 1.0f : 0.0f), ab.Width, ab.Height, 4.0f,
              Clr(255, aHot ? 70 : 58, aHot ? 74 : 62, aHot ? 82 : 70));
    StrokeRound(g, ab.X, ab.Y + (aDown ? 1.0f : 0.0f), ab.Width, ab.Height, 4.0f, Clr(255, 82, 85, 95));
    FillRoundGrad(g, ab.X + 9.0f, ab.Y + 7.0f, 15.0f, 13.0f, 2.5f, Clr(255, 246, 162, 66), Clr(255, 216, 116, 30));
    CastUiText(g, LStr(L"导入素材", L"Import"), ab.X + 30.0f, ab.Y, ab.Width - 34.0f, ab.Height, 9.8f, true, Clr(255, 236, 237, 240));

    // 清空素材
    const RectF clb = FileClearBtnRect(l);
    const bool clHot = (g_hot == 25 && count > 0), clDown = (g_press == 25 && count > 0);
    FillRound(g, clb.X, clb.Y + (clDown ? 1.0f : 0.0f), clb.Width, clb.Height, 4.0f,
              Clr(255, clHot ? 66 : 52, clHot ? 68 : 54, clHot ? 76 : 61));
    StrokeRound(g, clb.X, clb.Y, clb.Width, clb.Height, 4.0f, Clr(255, 72, 74, 82));
    CastUiText(g, LStr(L"清空", L"Clear"), clb.X, clb.Y, clb.Width, clb.Height, 9.6f, false,
           count > 0 ? Clr(255, 196, 198, 205) : Clr(255, 100, 102, 110), 1);

    // 工具栏信息条
    Gp::Pen sep(Clr(255, 66, 68, 75), 1.0f);
    g.DrawLine(&sep, 190.0f, kCastMenuH + 9.0f, 190.0f, kCastMenuH + kCastToolH - 9.0f);
    const std::wstring info = count > 0
        ? Fmt(LStr(L"素材库 %d 项 · 点击素材或预案格切换节目", L"Media bin: %d items · click a media item or preset slot to switch"), count)
        : LStr(L"将图片 / 视频 / PPT 拖入窗口，或点击「导入素材」", L"Drop images / videos / PPTs here or click Import");
    CastUiText(g, info, 204.0f, kCastMenuH, std::max(80.0f, SendBtnRect(l).X - 330.0f), kCastToolH, 9.4f, false, cMuted);

    // 右侧规格 / 播出状态 / 主按钮
    const float right = l.W - 12.0f;
    const float sbx = SendBtnRect(l).X;
    const float fmtW = 108.0f;
    FillRound(g, sbx - 8.0f - fmtW, kCastMenuH + 8.0f, fmtW, 26.0f, 3.0f, Clr(255, 31, 33, 37));
    StrokeRound(g, sbx - 8.0f - fmtW, kCastMenuH + 8.0f, fmtW, 26.0f, 3.0f, Clr(255, 65, 68, 76));
    const std::wstring outTop = g_outFullscreen.load()
        ? Fmt(LStr(L"OUT 全屏 · 30", L"OUT FULL · 30"))
        : Fmt(LStr(L"OUT %d×%d · 30", L"OUT %d×%d · 30"), (int)g_outWinW.load(), (int)g_outWinH.load());
    CastUiText(g, outTop.c_str(), sbx - 8.0f - fmtW, kCastMenuH + 8.0f, fmtW, 26.0f, 8.8f, true, Clr(255, 150, 168, 205), 1);
    if (g_sendUiOn.load()) {
        const float airW = 62.0f;
        FillRound(g, sbx - 8.0f - fmtW - 6.0f - airW, kCastMenuH + 8.0f, airW, 26.0f, 3.0f, Clr(255, 176, 48, 44));
        CastUiText(g, L"● ON AIR", sbx - 8.0f - fmtW - 6.0f - airW, kCastMenuH + 8.0f, airW, 26.0f, 8.6f, true, Clr(255, 255, 224, 220), 1);
    }

    const RectF sb = SendBtnRect(l);
    const bool sHot = (g_hot == 23), sDown = (g_press == 23);
    if (g_sendUiOn.load()) {
        FillRoundGrad(g, sb.X, sb.Y + (sDown ? 1.0f : 0.0f), sb.Width, sb.Height, 4.0f,
                      Clr(255, sHot ? 232 : 214, 88, 80), Clr(255, sHot ? 202 : 184, 68, 60));
        CastUiText(g, LStr(L"■ 停止播出", L"■ Stop Playout"), sb.X, sb.Y, sb.Width, sb.Height, 10.2f, true, Clr(255, 255, 245, 242), 1);
    } else {
        FillRoundGrad(g, sb.X, sb.Y + (sDown ? 1.0f : 0.0f), sb.Width, sb.Height, 4.0f,
                      Clr(255, sHot ? 252 : 242, sHot ? 172 : 158, sHot ? 82 : 66), Clr(255, sHot ? 226 : 212, sHot ? 132 : 116, sHot ? 48 : 32));
        CastUiText(g, LStr(L"▶ 开始播出", L"▶ Start Playout"), sb.X, sb.Y, sb.Width, sb.Height, 10.2f, true, Clr(255, 34, 22, 10), 1);
    }
    (void)right;
}
void DrawModeCards(Gp::Graphics& g, const CastUiLayout& l) {
    const int modes[4] = { 3, 0, 1, 2 };
    const wchar_t* titles[4] = {
        LStr(L"文件投屏", L"File Cast"),
        LStr(L"整个主屏幕", L"Entire screen"),
        LStr(L"指定窗口", L"Window"),
        LStr(L"自定义区域", L"Custom region")
    };
    const wchar_t* subs[4] = {
        LStr(L"只投拖入的文件", L"Only dropped files"),
        LStr(L"投完整主屏", L"Full primary display"),
        LStr(L"只投所选窗口", L"Only the chosen window"),
        LStr(L"框选屏幕局部", L"Pick part of the screen")
    };
    for (int i = 0; i < 4; ++i) {
        const int mode = modes[i];
        const RectF r = ModeRect(i, l);
        const bool sel = (g_srcMode == mode);
        const bool hot = (g_hot == 10 + mode);
        if (sel) {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 238, 240, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 108, 104, 246), 1.8f);
        } else {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(hot ? 255 : 225, 255, 255, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 226, 230, 244));
        }
        const Gp::Color ic = sel ? Clr(255, 96, 96, 244) : Clr(255, 98, 106, 138);
        const float ib = 36.0f;
        FillRound(g, r.X + 9.0f, r.Y + (r.Height - ib) * 0.5f, ib, ib, 11.0f,
                  sel ? Clr(255, 222, 225, 255) : Clr(255, 243, 245, 252));
        const float cx = r.X + 9.0f + ib * 0.5f, cy = r.Y + r.Height * 0.5f;
        if (mode == 0) DrawMonitorIcon(g, cx, cy, 21.0f, ic);
        else if (mode == 1) DrawWindowIcon(g, cx, cy, 21.0f, ic);
        else if (mode == 2) DrawCropIcon(g, cx, cy, 21.0f, ic);
        else DrawFileKindIcon(g, cx, cy, 21.0f, 0, ic);
        const float tx = r.X + 50.0f;
        const float tw = std::max(24.0f, r.Width - 56.0f);
        UiText(g, titles[i], tx, r.Y + 17.0f, tw, 22.0f, 12.4f, true,
               sel ? Clr(255, 66, 62, 190) : Clr(255, 36, 41, 72));
        UiText(g, subs[i], tx, r.Y + 39.0f, tw, 20.0f, 9.8f, false, Clr(255, 116, 122, 150));
        if (sel) {
            const float bx = r.X + r.Width - 22.0f, by = r.Y + 10.0f;
            Gp::SolidBrush b(Clr(255, 102, 100, 246));
            g.FillEllipse(&b, bx, by, 14.0f, 14.0f);
            Gp::Pen pw(Clr(255, 255, 255, 255), 1.7f);
            pw.SetStartCap(Gp::LineCapRound);
            pw.SetEndCap(Gp::LineCapRound);
            g.DrawLine(&pw, bx + 3.8f, by + 7.0f, bx + 6.2f, by + 9.4f);
            g.DrawLine(&pw, bx + 6.2f, by + 9.4f, bx + 10.4f, by + 4.8f);
        }
    }
}

void DrawStatusLine(Gp::Graphics& g, const CastUiLayout& l, const RectF& panel, const std::wstring& text, bool connected, bool error) {
    const float y = panel.Y + panel.Height - 40.0f;
    Gp::Pen ln(Clr(255, 233, 236, 247), 1.0f);
    g.DrawLine(&ln, panel.X + 14.0f, y, panel.X + panel.Width - 14.0f, y);
    Gp::Color dc = error ? Clr(255, 220, 73, 73) : (connected ? Clr(255, 34, 170, 96) : Clr(255, 150, 156, 184));
    Gp::SolidBrush b(dc);
    g.FillEllipse(&b, panel.X + 18.0f, y + 15.0f, 8.0f, 8.0f);
    if (connected && !error) {
        Gp::SolidBrush soft(Clr(55, 34, 170, 96));
        g.FillEllipse(&soft, panel.X + 15.0f, y + 12.0f, 14.0f, 14.0f);
        g.FillEllipse(&b, panel.X + 18.0f, y + 15.0f, 8.0f, 8.0f);
    }
    UiText(g, text, panel.X + 34.0f, y + 4.0f, panel.Width - 48.0f, 34.0f, 11.6f, connected, connected ? Clr(255, 34, 120, 78) : (error ? Clr(255, 176, 52, 56) : Clr(255, 104, 111, 142)), 0);
}

bool DrawLocalFrameInto(Gp::Graphics& g, const RectF& pr, float pad) {
    const float ax = pr.X + pad, ay = pr.Y + pad;
    const float aw = std::max(1.0f, pr.Width - pad * 2.0f);
    const float ah = std::max(1.0f, pr.Height - pad * 2.0f);
    auto drawBgra = [&](const BYTE* data, int bw, int bh) -> bool {
        if (!data || bw <= 0 || bh <= 0) return false;
        Gp::Bitmap bmp(bw, bh, bw * 4, PixelFormat32bppRGB, const_cast<BYTE*>(data));
        if (bmp.GetLastStatus() != Gp::Ok) return false;
        const double sc = std::min((double)aw / bw, (double)ah / bh);
        const float dw = (float)std::max(1.0, bw * sc);
        const float dh = (float)std::max(1.0, bh * sc);
        const float dx = ax + (aw - dw) * 0.5f;
        const float dy = ay + (ah - dh) * 0.5f;
        g.DrawImage(&bmp, dx, dy, dw, dh);
        return true;
    };
    if (g_localPrev.video && g_localPrev.video->IsOpen() && g_localPrev.video->HasFrame())
        return drawBgra(g_localPrev.video->FrameData(), g_localPrev.video->FrameWidth(), g_localPrev.video->FrameHeight());
    if (!g_localPrev.img.empty()) return drawBgra(g_localPrev.img.data(), g_localPrev.iw, g_localPrev.ih);
    return false;
}

void DrawLocalPreview(Gp::Graphics& g, const CastUiLayout& l) {
    LocalPreviewEnsure();
    const RectF cv = FilePreviewRect(l);
    Gp::SolidBrush bg(Clr(255, 7, 8, 10));
    g.FillRectangle(&bg, cv.X, cv.Y, cv.Width, cv.Height);
    const int count = CastFileCount();

    const BYTE* fdata = nullptr;
    int fw = 0, fh = 0;
    if (g_localPrev.video && g_localPrev.video->IsOpen() && g_localPrev.video->HasFrame()) {
        fdata = g_localPrev.video->FrameData();
        fw = g_localPrev.video->FrameWidth(); fh = g_localPrev.video->FrameHeight();
    } else if (!g_localPrev.img.empty()) {
        fdata = g_localPrev.img.data();
        fw = g_localPrev.iw; fh = g_localPrev.ih;
    }
    bool drawn = false;
    RectF dr(cv.X, cv.Y, 0.0f, 0.0f);
    const float margin = 8.0f;
    const RectF stage(cv.X + margin, cv.Y + margin, std::max(8.0f, cv.Width - margin * 2.0f), std::max(8.0f, cv.Height - margin * 2.0f));
    if (fdata && fw > 0 && fh > 0) {
        RectF box;
        drawn = DrawStyledContent(g, fdata, fw, fh, stage, g_localPrev.style, &box);
        if (drawn) dr = box;
    }
    g_lastStageRect = stage;
    g_lastDrawBox = dr;
    g_lastDrawn = drawn;

    if (drawn && g_showGuides) {
        // 参考播控软件：选中画面外框 + 变换网格/控制点
        Gp::Pen gp(Clr(48, 64, 198, 224), 1.0f);
        for (int i = 1; i < 3; ++i) {
            const float gx = dr.X + dr.Width * i / 3.0f;
            g.DrawLine(&gp, gx, dr.Y, gx, dr.Y + dr.Height);
        }
        for (int i = 1; i < 2; ++i) {
            const float gy = dr.Y + dr.Height * i / 2.0f;
            g.DrawLine(&gp, dr.X, gy, dr.X + dr.Width, gy);
        }
        Gp::Pen sp(Clr(255, 46, 190, 214), 1.4f);
        g.DrawRectangle(&sp, dr.X, dr.Y, dr.Width, dr.Height);
        const int activeH = (g_canvasDrag.mode == 2) ? g_canvasDrag.handle : -1;
        auto handle = [&](int hi, float cx, float cy) {
            const bool act = (activeH == hi);
            FillRound(g, cx - 3.5f, cy - 3.5f, 7.0f, 7.0f, 1.2f, act ? Clr(255, 240, 148, 54) : Clr(255, 246, 248, 250));
            StrokeRound(g, cx - 3.5f, cy - 3.5f, 7.0f, 7.0f, 1.2f, Clr(255, 36, 168, 192));
        };
        handle(0, dr.X, dr.Y); handle(1, dr.X + dr.Width * 0.5f, dr.Y); handle(2, dr.X + dr.Width, dr.Y);
        handle(3, dr.X, dr.Y + dr.Height * 0.5f); handle(4, dr.X + dr.Width, dr.Y + dr.Height * 0.5f);
        handle(5, dr.X, dr.Y + dr.Height); handle(6, dr.X + dr.Width * 0.5f, dr.Y + dr.Height); handle(7, dr.X + dr.Width, dr.Y + dr.Height);
        Gp::Pen cp(Clr(220, 46, 190, 214), 1.3f);
        g.DrawEllipse(&cp, dr.X + dr.Width * 0.5f - 4.0f, dr.Y + dr.Height * 0.5f - 4.0f, 8.0f, 8.0f);
        // 淡淡的操作提示：拖动画面移动，拖四角/边手柄缩放
        CastUiText(g, LStr(L"拖动画面可移动 · 拖动控制点可缩放", L"Drag to move · drag handles to resize"),
                   dr.X + 4.0f, dr.Y + dr.Height + 2.0f, std::max(80.0f, dr.Width - 8.0f), 14.0f, 8.0f, false,
                   Clr(210, 120, 224, 232), 1);
    } else if (!drawn) {
        const float cx = cv.X + cv.Width * 0.5f;
        const float cy = cv.Y + cv.Height * 0.5f - 16.0f;
        Gp::SolidBrush soft(Clr(255, 27, 29, 33));
        g.FillEllipse(&soft, cx - 25.0f, cy - 25.0f, 50.0f, 50.0f);
        DrawFileKindIcon(g, cx, cy, 24.0f, 0, Clr(255, 146, 150, 162));
        std::wstring m;
        if (count == 0) m = LStr(L"把图片 / 视频 / PPT 拖入窗口\n节目画面与输出端只显示这里的素材", L"Drop images / videos / PPTs here\nThe program output shows only these media items");
        else if (!g_localPrev.msg.empty()) m = g_localPrev.msg;
        else m = LStr(L"正在准备预览…", L"Preparing preview…");
        CastUiTextMulti(g, m, cv.X + 18.0f, cy + 30.0f, cv.Width - 36.0f,
                    std::max(24.0f, cv.Y + cv.Height - (cy + 30.0f) - 6.0f), 9.8f, false, Clr(255, 128, 132, 144), 1);
    }

    // 画布角标
    Gp::SolidBrush badge(Clr(200, 10, 11, 14));
    g.FillRectangle(&badge, cv.X + 8.0f, cv.Y + 8.0f, 144.0f, 22.0f);
    Gp::SolidBrush dot(Clr(255, 240, 148, 54));
    g.FillEllipse(&dot, cv.X + 15.0f, cv.Y + 16.0f, 6.0f, 6.0f);
    CastUiText(g, LStr(L"节目画面 · PROGRAM", L"PROGRAM · CANVAS"), cv.X + 26.0f, cv.Y + 8.0f, 122.0f, 22.0f, 8.4f, true, Clr(255, 224, 226, 232), 0);
    const bool hasVideo = drawn && g_localPrev.video && g_localPrev.video->IsOpen();
    const bool paused = drawn && g_progPaused.load();
    const wchar_t* badgeText = drawn
        ? (g_previewMode
              ? (paused ? LStr(L"● 预编 · 已暂停", L"● DRAFT · PAUSED")
                        : LStr(L"● 预编 · 点实时上屏", L"● DRAFT · TAKE ON LIVE"))
              : (paused ? LStr(L"● 本机预演 · 已暂停", L"● PREVIEW · PAUSED")
                        : (hasVideo ? LStr(L"● 本机预演 · 播放中", L"● PREVIEW · PLAYING")
                                    : LStr(L"● 本机预演", L"● LOCAL PREVIEW"))))
        : LStr(L"○ 待机", L"○ STANDBY");
    const float bw = 132.0f;
    g.FillRectangle(&badge, cv.X + cv.Width - 8.0f - bw, cv.Y + 8.0f, bw, 22.0f);
    CastUiText(g, badgeText, cv.X + cv.Width - 8.0f - bw, cv.Y + 8.0f, bw - 6.0f, 22.0f, 8.0f, true,
           drawn ? (g_previewMode ? Clr(255, 246, 186, 92) : Clr(255, 122, 224, 162)) : Clr(255, 144, 148, 160), 2);
}

struct CastThumbEntry {
    uint64_t id = 0, rev = 0;
    std::unique_ptr<Gp::Bitmap> bmp;
    bool failed = false;
};
std::vector<CastThumbEntry> g_castThumbs;

std::unique_ptr<Gp::Bitmap> MakeCastBitmapFromBgra(const BYTE* data, int w, int h, int stride) {
    if (!data || w <= 0 || h <= 0) return nullptr;
    auto b = std::make_unique<Gp::Bitmap>(w, h, PixelFormat32bppRGB);
    if (!b || b->GetLastStatus() != Gp::Ok) return nullptr;
    Gp::Rect r(0, 0, w, h);
    Gp::BitmapData bd = {};
    if (b->LockBits(&r, Gp::ImageLockModeWrite, PixelFormat32bppRGB, &bd) != Gp::Ok) return nullptr;
    for (int yy = 0; yy < h; ++yy)
        memcpy((BYTE*)bd.Scan0 + (size_t)yy * bd.Stride, data + (size_t)yy * stride, (size_t)w * 4);
    b->UnlockBits(&bd);
    return b;
}

Gp::Bitmap* EnsureCastThumb(uint64_t id, uint64_t rev, FileKind kind, int state, const std::wstring& path) {
    if (id == 0) return nullptr;
    size_t idx = g_castThumbs.size();
    for (size_t i = 0; i < g_castThumbs.size(); ++i) {
        if (g_castThumbs[i].id == id) { idx = i; break; }
    }
    if (idx == g_castThumbs.size()) {
        CastThumbEntry e;
        e.id = id; e.rev = rev;
        g_castThumbs.push_back(std::move(e));
    }
    CastThumbEntry& e = g_castThumbs[idx];
    if (e.rev != rev) { e.rev = rev; e.bmp.reset(); e.failed = false; }
    if (e.bmp) return e.bmp.get();
    if (kind == FK_WINDOW) return nullptr;
    if (e.failed || state != 1 || path.empty()) return nullptr;

    std::unique_ptr<Gp::Bitmap> out;
    if (kind == FK_VIDEO) {
        VideoPlayer vp;
        vp.Open(path);
        vp.Advance(0.0);
        if (vp.IsOpen() && vp.HasFrame() && vp.FrameWidth() > 0 && vp.FrameHeight() > 0) {
            const int fw = vp.FrameWidth(), fh = vp.FrameHeight();
            auto src = MakeCastBitmapFromBgra(vp.FrameData(), fw, fh, fw * 4);
            if (src) {
                const double sc = std::min(192.0 / fw, 108.0 / fh);
                const int tw = std::max(1, (int)std::lround(fw * sc));
                const int th = std::max(1, (int)std::lround(fh * sc));
                auto dst = std::make_unique<Gp::Bitmap>(tw, th, PixelFormat32bppRGB);
                if (dst && dst->GetLastStatus() == Gp::Ok) {
                    Gp::Graphics tg(dst.get());
                    tg.SetInterpolationMode(Gp::InterpolationModeHighQualityBicubic);
                    tg.DrawImage(src.get(), 0, 0, tw, th);
                    out = std::move(dst);
                }
            }
        }
        vp.Close();
    } else {
        std::vector<BYTE> bgra;
        int w = 0, h = 0;
        if (LoadImageFitWIC(path, 192, 108, bgra, w, h) && w > 0 && h > 0 && !bgra.empty())
            out = MakeCastBitmapFromBgra(bgra.data(), w, h, w * 4);
    }
    if (!out) { e.failed = true; return nullptr; }
    e.bmp = std::move(out);
    return e.bmp.get();
}

void DrawCastThumbFit(Gp::Graphics& g, Gp::Bitmap* bmp, const RectF& box) {
    if (!bmp || box.Width <= 1.0f || box.Height <= 1.0f) return;
    const float iw = (float)bmp->GetWidth(), ih = (float)bmp->GetHeight();
    if (iw <= 0.0f || ih <= 0.0f) return;
    const Gp::GraphicsState gs = g.Save();
    Gp::RectF clip(box.X, box.Y, box.Width, box.Height);
    g.SetClip(clip);
    const float sc = std::min(box.Width / iw, box.Height / ih);
    const float dw = iw * sc, dh = ih * sc;
    g.SetInterpolationMode(Gp::InterpolationModeHighQualityBilinear);
    g.DrawImage(bmp, box.X + (box.Width - dw) * 0.5f, box.Y + (box.Height - dh) * 0.5f, dw, dh);
    g.Restore(gs);
}

void DrawSendPage(Gp::Graphics& g, const CastUiLayout& l) {
    g_srcMode = 3; // 播控台只使用节目单媒体源
    struct FileRowView {
        std::wstring name;
        FileKind kind = FK_OTHER;
        int state = 0;
        int slides = 0;
        int previewOnly = 0;
        uint64_t id = 0, rev = 0;
        std::wstring thumbPath;
    };
    std::vector<FileRowView> rows;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        rows.reserve(g_castFileStore->files.size());
        for (const auto& f : g_castFileStore->files) {
            FileRowView v;
            v.name = f.name; v.kind = f.kind; v.state = f.state;
            v.slides = (int)f.slides.size(); v.previewOnly = f.previewOnly;
            v.id = f.id; v.rev = f.rev;
            if (f.state == 1 && !f.slides.empty()) v.thumbPath = f.slides[0];
            rows.push_back(std::move(v));
        }
        if (rows.empty()) { g_fileSel = -1; g_fileSlide = 0; }
        else {
            if (g_fileSel < 0 || g_fileSel >= (int)g_castFileStore->files.size()) g_fileSel = 0;
            const int total = FileTotalSlides(g_castFileStore->files[(size_t)g_fileSel]);
            if (g_fileSlide < 0) g_fileSlide = 0;
            if (g_fileSlide >= total) g_fileSlide = total - 1;
        }
    }
    const int count = (int)rows.size();
    {
        size_t w = 0;
        for (size_t i = 0; i < g_castThumbs.size(); ++i) {
            bool alive = false;
            for (const auto& r : rows) if (r.id == g_castThumbs[i].id) { alive = true; break; }
            if (alive) {
                if (w != i) g_castThumbs[w] = std::move(g_castThumbs[i]);
                ++w;
            }
        }
        g_castThumbs.resize(w);
    }
    const Gp::Color cText(255, 224, 226, 231);
    const Gp::Color cMuted(255, 140, 143, 152);
    const Gp::Color cAccent(255, 240, 150, 58);
    const Gp::Color cPanel(255, 35, 36, 41);
    const Gp::Color cBorder(255, 58, 60, 68);
    const std::vector<int> viewRows = GetVisibleFileRows();
    const int viewCount = (int)viewRows.size();
    const std::vector<int> winViewRows = (g_libTab == 1) ? GetVisibleWindowRows() : std::vector<int>();
    const int winViewCount = (int)winViewRows.size();

    auto kindColors = [](FileKind k, Gp::Color& c1, Gp::Color& c2) {
        if (k == FK_IMAGE) { c1 = Clr(255, 86, 164, 232); c2 = Clr(255, 54, 112, 198); }
        else if (k == FK_VIDEO) { c1 = Clr(255, 84, 170, 124); c2 = Clr(255, 46, 112, 82); }
        else if (k == FK_PPT) { c1 = Clr(255, 244, 142, 70); c2 = Clr(255, 208, 86, 42); }
        else if (k == FK_PDF) { c1 = Clr(255, 236, 92, 92); c2 = Clr(255, 178, 46, 54); }
        else if (k == FK_WINDOW) { c1 = Clr(255, 64, 182, 204); c2 = Clr(255, 34, 118, 152); }
        else { c1 = Clr(255, 146, 130, 214); c2 = Clr(255, 98, 86, 172); }
    };

    // ============================== 左侧：资源 / 媒体库 ==============================
    const RectF lp = LeftPanelRect(l);
    {
        Gp::SolidBrush pb(cPanel); g.FillRectangle(&pb, lp.X, lp.Y, lp.Width, lp.Height);
        Gp::Pen pv(cBorder, 1.0f); g.DrawLine(&pv, lp.X + lp.Width - 0.5f, lp.Y, lp.X + lp.Width - 0.5f, lp.Y + lp.Height);
        CastUiText(g, LStr(L"资源", L"MEDIA"), lp.X + 10.0f, lp.Y + 3.0f, 110.0f, 26.0f, 11.4f, true, cText);
        FillRound(g, lp.X + 10.0f, lp.Y + 29.0f, 24.0f, 2.2f, 1.0f, cAccent);
        CastUiText(g, Fmt(L"%d", count), lp.X + lp.Width - 44.0f, lp.Y + 3.0f, 34.0f, 26.0f, 9.0f, false, cMuted, 2);

        // 素材页签
        const float tabY = lp.Y + 32.0f, tabH = 25.0f;
        Gp::SolidBrush tbb(Clr(255, 28, 29, 33)); g.FillRectangle(&tbb, lp.X, tabY, lp.Width, tabH);
        const wchar_t* tabs[4] = { LStr(L"本地文件", L"Local"), LStr(L"输入源", L"Input"), LStr(L"素材组合", L"Combo"), LStr(L"特效", L"FX") };
        const float tabW = lp.Width / 4.0f;
        for (int i = 0; i < 4; ++i) {
            const float tx = lp.X + i * tabW;
            const bool selTab = (g_libTab == i);
            const bool tabHot = (g_hot == 59 + i);
            if (selTab) {
                Gp::SolidBrush sb(Clr(255, 43, 45, 51)); g.FillRectangle(&sb, tx, tabY, tabW, tabH);
                FillRound(g, tx + 10.0f, tabY + tabH - 2.0f, tabW - 20.0f, 2.0f, 1.0f, cAccent);
            } else if (tabHot) {
                FillRound(g, tx + 2.0f, tabY + 2.0f, tabW - 4.0f, tabH - 4.0f, 2.0f, Clr(255, 46, 48, 55));
            }
            if (i > 0) { Gp::Pen s(Clr(255, 56, 58, 66), 1.0f); g.DrawLine(&s, tx, tabY + 5.0f, tx, tabY + tabH - 5.0f); }
            CastUiText(g, tabs[i], tx, tabY, tabW, tabH, 8.8f, selTab, selTab ? Clr(255, 238, 239, 242) : (tabHot ? Clr(255, 186, 189, 198) : Clr(255, 134, 137, 146)), 1);
        }

        // 搜索框 + 添加按钮
        const float sy = lp.Y + 65.0f;
        const RectF srch(lp.X + 8.0f, sy, lp.Width - 44.0f, 25.0f);
        FillRound(g, srch.X, srch.Y, srch.Width, srch.Height, 3.0f, Clr(255, 24, 25, 28));
        StrokeRound(g, srch.X, srch.Y, srch.Width, srch.Height, 3.0f, Clr(255, 57, 59, 67));
        DrawSearchIcon(g, srch.X + 13.0f, srch.Y + srch.Height * 0.5f, 11.0f, Clr(255, 118, 121, 130));
        if (!g_editSearch) CastUiText(g, g_libTab == 1 ? LStr(L"搜索窗口…", L"Search windows…") : LStr(L"搜索素材…", L"Search media…"),
                                     srch.X + 24.0f, srch.Y, srch.Width - 28.0f, srch.Height, 8.8f, false, Clr(255, 110, 113, 122));
        const RectF bp = BinPlusRect(l);
        const int bpKey = (g_libTab == 1) ? 29 : 24;
        const bool bHot = (g_hot == bpKey || g_press == bpKey);
        FillRound(g, bp.X, bp.Y, bp.Width, bp.Height, 3.0f, bHot ? Clr(255, 74, 162, 94) : Clr(255, 54, 136, 78));
        CastUiText(g, g_libTab == 1 ? L"↻" : L"+", bp.X, bp.Y, bp.Width, bp.Height, g_libTab == 1 ? 13.0f : 16.0f, true, Clr(255, 246, 250, 246), 1);

        // 素材列表
        const RectF lr = FileListRect(l);
        ClampFileScroll(l);
        const int vis = FileListVisibleRows(l);
        if (g_libTab == 1) {
            // 输入源：列出可选的桌面窗口，点击任意窗口即作为“窗口投屏”素材加入素材库
            if (winViewCount == 0) {
                const float cx = lr.X + lr.Width * 0.5f;
                const float cy = lr.Y + lr.Height * 0.40f;
                CastUiText(g, L"▣", cx - 16.0f, cy - 22.0f, 32.0f, 36.0f, 20.0f, false, Clr(255, 92, 95, 104), 1);
                CastUiTextMulti(g, LStr(L"未发现可选窗口\n点击右侧 ↻ 刷新窗口列表\n选择窗口后即可实时投屏到副屏",
                                        L"No windows found\nClick ↻ to refresh the window list\nPick a window to cast it live"),
                            lr.X + 8.0f, cy + 20.0f, lr.Width - 16.0f, 76.0f, 8.8f, false, Clr(255, 112, 115, 125), 1);
            } else {
                for (int r = 0; r < vis; ++r) {
                    const int vrow = g_fileScroll + r;
                    if (vrow >= winViewCount) break;
                    const int wi = winViewRows[(size_t)vrow];
                    const WinEnt& we = g_wins[(size_t)wi];
                    const float ry = lr.Y + 2.0f + r * 50.0f;
                    const RectF rr(lr.X + 2.0f, ry, lr.Width - 4.0f, 46.0f);
                    const bool hot = (g_hot == 600 + r);
                    if (hot) FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 3.0f, Clr(255, 48, 50, 56));
                    Gp::Color k1, k2; kindColors(FK_WINDOW, k1, k2);
                    const RectF th(rr.X + 8.0f, rr.Y + 5.0f, 40.0f, 36.0f);
                    FillRoundGrad(g, th.X, th.Y, th.Width, th.Height, 3.0f, k1, k2);
                    DrawFileKindIcon(g, th.X + th.Width * 0.5f, th.Y + th.Height * 0.5f, 18.0f, (int)FK_WINDOW, Clr(255, 250, 250, 252));
                    CastUiText(g, we.title, rr.X + 52.0f, rr.Y + 5.0f, rr.Width - 58.0f, 18.0f, 9.8f, false, Clr(255, 212, 214, 221));
                    CastUiText(g, LStr(L"窗口投屏 · 点击加入素材库", L"Window · click to add to media bin"),
                               rr.X + 52.0f, rr.Y + 23.0f, rr.Width - 58.0f, 16.0f, 8.2f, false, Clr(255, 112, 176, 196));
                }
                if (winViewCount > vis) {
                    const float trackX = lr.X + lr.Width - 4.0f, trackY = lr.Y + 6.0f, trackH = lr.Height - 12.0f;
                    FillRound(g, trackX, trackY, 3.0f, trackH, 1.5f, Clr(255, 50, 52, 59));
                    const float thumbH = std::max(22.0f, trackH * (float)vis / (float)winViewCount);
                    const int maxSc = std::max(1, winViewCount - vis);
                    const float thumbY = trackY + (trackH - thumbH) * (float)g_fileScroll / (float)maxSc;
                    FillRound(g, trackX, thumbY, 3.0f, thumbH, 1.5f, Clr(255, 134, 138, 150));
                }
            }
        } else if (count == 0) {
            Gp::Pen dp(Clr(255, 74, 77, 86), 1.2f);
            dp.SetDashStyle(Gp::DashStyleDash);
            g.DrawRectangle(&dp, lr.X + 3.0f, lr.Y + 3.0f, lr.Width - 6.0f, std::max(30.0f, lr.Height - 8.0f));
            const float cx = lr.X + lr.Width * 0.5f;
            const float cy = lr.Y + lr.Height * 0.42f;
            CastUiText(g, L"+", cx - 16.0f, cy - 18.0f, 32.0f, 36.0f, 28.0f, false, Clr(255, 92, 95, 104), 1);
            CastUiTextMulti(g, LStr(L"素材库为空\n把图片 / 视频 / PPT 拖入窗口\n或点击右上角 + 导入", L"Media bin is empty\nDrop images / videos / PPTs here\nor click + to import"),
                        lr.X + 8.0f, cy + 22.0f, lr.Width - 16.0f, 92.0f, 9.2f, false, Clr(255, 112, 115, 125), 1);
        } else if (viewCount == 0) {
            const float cx = lr.X + lr.Width * 0.5f;
            const float cy = lr.Y + lr.Height * 0.40f;
            CastUiText(g, LStr(L"≡", L"≡"), cx - 16.0f, cy - 22.0f, 32.0f, 36.0f, 22.0f, false, Clr(255, 92, 95, 104), 1);
            CastUiTextMulti(g, g_libTab == 3 ? LStr(L"暂无已调特效的素材\n在右侧属性面板调整旋转 / 透明度 / 倍速等",
                                                     L"No styled media yet\nAdjust rotation / opacity / speed in Properties")
                                            : LStr(L"当前分类/搜索无匹配素材\n切换左侧分类或清空搜索关键字",
                                                   L"No matching media\nSwitch category or clear the search box"),
                        lr.X + 8.0f, cy + 20.0f, lr.Width - 16.0f, 70.0f, 8.8f, false, Clr(255, 112, 115, 125), 1);
        } else {
            for (int r = 0; r < vis; ++r) {
                const int vrow = g_fileScroll + r;
                if (vrow >= viewCount) break;
                const int idx = viewRows[(size_t)vrow];
                const float ry = lr.Y + 2.0f + r * 50.0f;
                const RectF rr(lr.X + 2.0f, ry, lr.Width - 4.0f, 46.0f);
                const bool sel = (idx == g_fileSel);
                const bool hot = (idx == g_fileHover);
                if (sel) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 3.0f, Clr(255, 59, 62, 69));
                    StrokeRound(g, rr.X, rr.Y, rr.Width, rr.Height, 3.0f, Clr(255, 94, 97, 106));
                    FillRound(g, rr.X, rr.Y + 3.0f, 3.0f, rr.Height - 6.0f, 1.5f, cAccent);
                } else if (hot) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 3.0f, Clr(255, 48, 50, 56));
                }
                const FileRowView& fv = rows[(size_t)idx];
                Gp::Color k1, k2; kindColors(fv.kind, k1, k2);
                const RectF th(rr.X + 8.0f, rr.Y + 5.0f, 40.0f, 36.0f);
                FillRoundGrad(g, th.X, th.Y, th.Width, th.Height, 3.0f, k1, k2);
                Gp::Bitmap* thumb = EnsureCastThumb(fv.id, fv.rev, fv.kind, fv.state, fv.thumbPath);
                if (thumb) {
                    FillRound(g, th.X, th.Y, th.Width, th.Height, 3.0f, Clr(255, 20, 21, 24));
                    DrawCastThumbFit(g, thumb, RectF(th.X + 1.0f, th.Y + 1.0f, th.Width - 2.0f, th.Height - 2.0f));
                } else {
                    if (fv.kind != FK_IMAGE && fv.kind != FK_VIDEO && !IsSlideDocKind(fv.kind)) {
                        FillRound(g, th.X, th.Y, th.Width, th.Height, 3.0f, Clr(255, 20, 21, 24));
                        if (fv.state == 1) FillRound(g, th.X, th.Y, th.Width, th.Height, 3.0f, Clr(120, 70, 75, 60));
                    }
                    DrawFileKindIcon(g, th.X + th.Width * 0.5f, th.Y + th.Height * 0.5f, 17.0f, (int)fv.kind, Clr(255, 250, 250, 252));
                    if (fv.kind == FK_VIDEO) {
                        const float cx = th.X + th.Width * 0.5f, cy = th.Y + th.Height * 0.5f;
                        Gp::SolidBrush pb2(Clr(190, 20, 21, 24));
                        g.FillEllipse(&pb2, cx - 5.0f, cy - 5.0f, 10.0f, 10.0f);
                        Gp::PointF ptri[3] = { Gp::PointF(cx - 2.0f, cy - 3.2f), Gp::PointF(cx + 3.0f, cy), Gp::PointF(cx - 2.0f, cy + 3.2f) };
                        Gp::SolidBrush tf(Clr(255, 250, 250, 252));
                        g.FillPolygon(&tf, ptri, 3);
                    }
                }
                if (sel) {
                    Gp::SolidBrush playDot(cAccent);
                    g.FillEllipse(&playDot, th.X + th.Width - 8.0f, th.Y - 3.0f, 10.0f, 10.0f);
                }
                std::wstring tag;
                if (fv.kind == FK_IMAGE) tag = LStr(L"图片 · 静帧", L"Image · Still");
                else if (fv.kind == FK_VIDEO) tag = LStr(L"视频 · 循环播放", L"Video · Loop");
                else if (fv.kind == FK_PPT) {
                    if (fv.state == 0) tag = LStr(L"正在准备…", L"Preparing…");
                    else if (fv.state == 2) tag = LStr(L"无法预览", L"Unavailable");
                    else if (fv.previewOnly) tag = LStr(L"首屏预览", L"First-slide preview");
                    else tag = Fmt(LStr(L"PPT · %d 页", L"PPT · %d slides"), fv.slides);
                } else if (fv.kind == FK_PDF) {
                    if (fv.state == 0) tag = LStr(L"正在解析 PDF…", L"Rendering PDF…");
                    else if (fv.state == 2) tag = LStr(L"无法解析 PDF", L"PDF unavailable");
                    else tag = Fmt(LStr(L"PDF · %d 页", L"PDF · %d pages"), fv.slides);
                } else if (fv.kind == FK_WINDOW) {
                    tag = LStr(L"窗口投屏 · 实时画面", L"Window · Live");
                } else {
                    if (fv.state == 0) tag = LStr(L"生成预览…", L"Preparing…");
                    else if (fv.state == 2) tag = LStr(L"无法预览", L"Unavailable");
                    else tag = LStr(L"首屏预览", L"First-slide preview");
                }
                CastUiText(g, fv.name, rr.X + 52.0f, rr.Y + 5.0f, rr.Width - 58.0f, 18.0f, 9.8f, sel, sel ? Clr(255, 242, 243, 246) : Clr(255, 206, 208, 215));
                CastUiText(g, tag, rr.X + 52.0f, rr.Y + 23.0f, rr.Width - 58.0f, 16.0f, 8.2f, false, sel ? Clr(255, 170, 178, 196) : Clr(255, 118, 121, 132));
                if (g_mainFileId != 0 && fv.id == g_mainFileId) {
                    const RectF mb(rr.X + rr.Width - 42.0f, rr.Y + 3.0f, 37.0f, 14.0f);
                    FillRound(g, mb.X, mb.Y, mb.Width, mb.Height, 2.5f, Clr(255, 240, 150, 58));
                    CastUiText(g, LStr(L"主画面", L"MAIN"), mb.X, mb.Y, mb.Width, mb.Height, 6.8f, true, Clr(255, 28, 20, 10), 1);
                }
            }
            if (viewCount > vis) {
                const float trackX = lr.X + lr.Width - 4.0f, trackY = lr.Y + 6.0f, trackH = lr.Height - 12.0f;
                FillRound(g, trackX, trackY, 3.0f, trackH, 1.5f, Clr(255, 50, 52, 59));
                const float thumbH = std::max(22.0f, trackH * (float)vis / (float)viewCount);
                const int maxSc = std::max(1, viewCount - vis);
                const float thumbY = trackY + (trackH - thumbH) * (float)g_fileScroll / (float)maxSc;
                FillRound(g, trackX, thumbY, 3.0f, thumbH, 1.5f, Clr(255, 134, 138, 150));
            }
        }
    }

    // ============================== 中间：画布 + 播控条 ==============================
    {
        const RectF cp = CenterPanelRect(l);
        Gp::SolidBrush cb(Clr(255, 16, 17, 20)); g.FillRectangle(&cb, cp.X, cp.Y, cp.Width, cp.Height);
        // 画布页签 实时 / 预编
        const float tabH = 30.0f;
        Gp::SolidBrush tb(Clr(255, 31, 33, 38)); g.FillRectangle(&tb, cp.X, cp.Y, cp.Width, tabH);
        Gp::Pen bl(Clr(255, 49, 51, 58), 1.0f); g.DrawLine(&bl, cp.X, cp.Y + tabH, cp.X + cp.Width, cp.Y + tabH);
        const bool liveSel = (g_previewMode == 0);
        if (g_hot == 57) FillRound(g, cp.X + 4.0f, cp.Y + 4.0f, 56.0f, tabH - 8.0f, 3.0f, Clr(255, 42, 44, 50));
        if (g_hot == 58) FillRound(g, cp.X + 67.0f, cp.Y + 4.0f, 56.0f, tabH - 8.0f, 3.0f, Clr(255, 42, 44, 50));
        CastUiText(g, LStr(L"实时", L"LIVE"), cp.X + 2.0f, cp.Y, 62.0f, tabH, 10.0f, liveSel, liveSel ? cAccent : Clr(255, 136, 139, 148), 1);
        if (liveSel) FillRound(g, cp.X + 18.0f, cp.Y + tabH - 2.0f, 30.0f, 2.0f, 1.0f, cAccent);
        CastUiText(g, LStr(L"预编", L"PREVIEW"), cp.X + 64.0f, cp.Y, 62.0f, tabH, 10.0f, !liveSel, !liveSel ? cAccent : Clr(255, 136, 139, 148), 1);
        if (!liveSel) FillRound(g, cp.X + 80.0f, cp.Y + tabH - 2.0f, 30.0f, 2.0f, 1.0f, cAccent);
        Gp::Pen vs(Clr(255, 58, 60, 68), 1.0f); g.DrawLine(&vs, cp.X + 63.0f, cp.Y + 6.0f, cp.X + 63.0f, cp.Y + tabH - 6.0f);
        {
            // 投屏窗口大小：点击右上角规格可切换副屏全屏 / 各档窗口尺寸（窗口模式下可直接拖动边缘缩放）
            const RectF sr(cp.X + cp.Width - 180.0f, cp.Y + 3.0f, 176.0f, tabH - 6.0f);
            if (g_hot == 69 || g_press == 69)
                FillRound(g, sr.X, sr.Y, sr.Width, sr.Height, 4.0f, Clr(255, 49, 52, 60));
            const std::wstring specTxt = g_outFullscreen.load()
                ? Fmt(LStr(L"副屏全屏 · 30fps ▾", L"Full · 30fps ▾"))
                : Fmt(LStr(L"%d×%d · 30fps ▾", L"%d×%d · 30fps ▾"), (int)g_outWinW.load(), (int)g_outWinH.load());
            CastUiText(g, specTxt.c_str(), sr.X + 4.0f, cp.Y, sr.Width - 10.0f, tabH, 8.6f, false,
                       (g_hot == 69) ? Clr(255, 214, 218, 228) : Clr(255, 140, 143, 154), 2);
        }

        DrawLocalPreview(g, l);

        // ---- 播控条
        const RectF tr = TransportRect(l);
        Gp::SolidBrush trb(Clr(255, 42, 44, 49)); g.FillRectangle(&trb, tr.X, tr.Y, tr.Width, tr.Height);
        Gp::Pen tt(Clr(255, 58, 60, 68), 1.0f); g.DrawLine(&tt, tr.X, tr.Y, tr.X + tr.Width, tr.Y);
        // 监视器按钮：切换参考线 / 变换框显示
        {
            const RectF mr = TransportMonBtnRect(l);
            if (g_hot == 54 || g_press == 54)
                FillRound(g, mr.X, mr.Y + (g_press == 54 ? 1.0f : 0.0f), mr.Width, mr.Height, 3.0f, Clr(255, 62, 65, 73));
            DrawMonitorIcon(g, tr.X + 18.0f, tr.Y + 21.0f, 15.0f,
                            g_showGuides ? Clr(255, 148, 151, 160) : Clr(255, 88, 92, 102));
            if (g_showGuides) FillRound(g, mr.X + mr.Width - 8.0f, mr.Y + 4.0f, 4.0f, 4.0f, 2.0f, cAccent);
        }

        const RectF pb = FilePrevBtnRect(l), playB = PlayBtnRect(l), nb = FileNextBtnRect(l);
        auto ctrlBg = [&](const RectF& r, bool hot, bool down) {
            if (hot || down) FillRound(g, r.X, r.Y + (down ? 1.0f : 0.0f), r.Width, r.Height, 3.0f, Clr(255, 62, 65, 73));
        };
        ctrlBg(pb, g_hot == 26, g_press == 26);
        ctrlBg(nb, g_hot == 27, g_press == 27);
        Gp::Pen ic(Clr(255, 208, 210, 217), 1.6f);
        // 上一条图标
        {
            const float cx = pb.X + pb.Width * 0.5f, cy = pb.Y + pb.Height * 0.5f;
            g.DrawLine(&ic, cx - 7.0f, cy - 6.0f, cx - 7.0f, cy + 6.0f);
            Gp::SolidBrush ib(Clr(255, 208, 210, 217));
            Gp::PointF tri[3] = { Gp::PointF(cx - 4.0f, cy), Gp::PointF(cx + 6.0f, cy - 6.0f), Gp::PointF(cx + 6.0f, cy + 6.0f) };
            g.FillPolygon(&ib, tri, 3);
        }
        // 下一条图标
        {
            const float cx = nb.X + nb.Width * 0.5f, cy = nb.Y + nb.Height * 0.5f;
            g.DrawLine(&ic, cx + 7.0f, cy - 6.0f, cx + 7.0f, cy + 6.0f);
            Gp::SolidBrush ib(Clr(255, 208, 210, 217));
            Gp::PointF tri[3] = { Gp::PointF(cx + 4.0f, cy), Gp::PointF(cx - 6.0f, cy - 6.0f), Gp::PointF(cx - 6.0f, cy + 6.0f) };
            g.FillPolygon(&ib, tri, 3);
        }
        // 播出/暂停（橙色三角 / 暂停双条）：控制本机预演与节目播放
        ctrlBg(playB, g_hot == 28, g_press == 28);
        {
            const float cx = playB.X + playB.Width * 0.5f, cy = playB.Y + playB.Height * 0.5f;
            const bool playing = (count > 0) && !g_progPaused.load();
            if (playing) {
                Gp::SolidBrush ob(Clr(255, 240, 150, 58));
                g.FillRectangle(&ob, cx - 7.0f, cy - 7.0f, 5.0f, 14.0f);
                g.FillRectangle(&ob, cx + 2.0f, cy - 7.0f, 5.0f, 14.0f);
            } else {
                Gp::SolidBrush ob(Clr(255, 240, 150, 58));
                Gp::PointF tri[3] = { Gp::PointF(cx - 6.0f, cy - 8.0f), Gp::PointF(cx + 8.0f, cy), Gp::PointF(cx - 6.0f, cy + 8.0f) };
                g.FillPolygon(&ob, tri, 3);
            }
        }

        // 时间码 / 页数
        std::wstring tc = L"--:-- / --:--";
        float prog = 0.0f;
        if (count > 0 && g_fileSel >= 0 && g_fileSel < count) {
            const FileRowView& fv = rows[(size_t)g_fileSel];
            if (fv.kind == FK_VIDEO && g_localPrev.video && g_localPrev.video->IsOpen()) {
                const double dur = g_localPrev.video->Duration();
                const double pos = g_localPrev.video->Position();
                auto fmtT = [](double sec) {
                    int s = std::max(0, (int)sec);
                    wchar_t b[16] = {};
                    swprintf(b, 16, L"%02d:%02d", s / 60, s % 60);
                    return std::wstring(b);
                };
                tc = fmtT(pos) + L" / " + fmtT(dur);
                if (dur > 0.01) prog = (float)std::min(1.0, std::max(0.0, pos / dur));
            } else if (IsSlideDocKind(fv.kind)) {
                const int total = std::max(1, fv.slides);
                tc = Fmt(fv.kind == FK_PDF ? L"PDF %d / %d" : L"PPT %d / %d", g_fileSlide + 1, total);
                prog = (float)(g_fileSlide + 1) / total;
            } else if (fv.kind == FK_IMAGE) {
                tc = LStr(L"静帧 · 00:00", L"Still · 00:00");
                prog = 1.0f;
            } else if (fv.kind == FK_WINDOW) {
                tc = LStr(L"窗口 · 实时", L"Window · LIVE");
                prog = 1.0f;
            } else {
                tc = L"--:-- / --:--";
            }
        }
        const float tcx = playB.X + playB.Width + 28.0f;
        const float tcw = std::max(40.0f, tr.X + tr.Width - 96.0f - tcx);
        CastUiText(g, tc, tcx, tr.Y, tcw, tr.Height - 2.0f, 9.0f, true, Clr(255, 176, 180, 192), 0);

        // 右侧 素材类型 / 倍速（点击：定位源文件 / 复位 1.0x）
        const bool isPpt = count > 0 && g_fileSel >= 0 && g_fileSel < count && IsSlideDocKind(rows[(size_t)g_fileSel].kind);
        const RectF pptR = TransportPptBtnRect(l);
        const RectF spdR = TransportSpdBtnRect(l);
        const int curSpd = (count > 0) ? SelectedCastStyle().speedPct : 100;
        if (g_hot == 55 || g_press == 55) FillRound(g, pptR.X, pptR.Y, pptR.Width, pptR.Height, 3.0f, Clr(255, 74, 76, 86));
        FillRound(g, pptR.X, pptR.Y, pptR.Width, pptR.Height, 3.0f, isPpt ? Clr(255, 224, 130, 46) : Clr(255, 55, 57, 64));
        const wchar_t* kindTxt = L"PPT";
        if (count > 0 && g_fileSel >= 0 && g_fileSel < count) {
            const FileKind k = rows[(size_t)g_fileSel].kind;
            if (k == FK_IMAGE) kindTxt = L"IMG"; else if (k == FK_VIDEO) kindTxt = L"VID"; else if (k == FK_OTHER) kindTxt = L"DOC"; else if (k == FK_PDF) kindTxt = L"PDF"; else if (k == FK_WINDOW) kindTxt = L"WIN";
        }
        CastUiText(g, kindTxt, pptR.X, pptR.Y, pptR.Width, pptR.Height, 8.4f, true, isPpt ? Clr(255, 34, 22, 10) : Clr(255, 146, 149, 158), 1);
        if (g_hot == 56 || g_press == 56) FillRound(g, spdR.X, spdR.Y, spdR.Width, spdR.Height, 3.0f, Clr(255, 74, 76, 86));
        FillRound(g, spdR.X, spdR.Y, spdR.Width, spdR.Height, 3.0f, Clr(255, 55, 57, 64));
        wchar_t spdTxt[16] = {};
        swprintf_s(spdTxt, L"%.1fx", curSpd / 100.0f);
        CastUiText(g, spdTxt, spdR.X, spdR.Y, spdR.Width, spdR.Height, 8.4f, false, curSpd == 100 ? Clr(255, 170, 173, 184) : Clr(255, 246, 186, 92), 1);
        // 底部细进度条
        Gp::SolidBrush pbg(Clr(255, 28, 30, 34)); g.FillRectangle(&pbg, tr.X, tr.Y + tr.Height - 2.0f, tr.Width, 2.0f);
        if (prog > 0.0f) {
            Gp::SolidBrush pfg(Clr(255, 240, 150, 58)); g.FillRectangle(&pfg, tr.X, tr.Y + tr.Height - 2.0f, tr.Width * std::min(1.0f, prog), 2.0f);
        }
    }

    // ============================== 右侧：属性面板 ==============================
    const RectF ip = RightPanelRect(l);
    if (ip.Width > 1.0f && ip.Height > 1.0f) {
        Gp::SolidBrush pb(cPanel); g.FillRectangle(&pb, ip.X, ip.Y, ip.Width, ip.Height);
        Gp::Pen pv(cBorder, 1.0f); g.DrawLine(&pv, ip.X + 0.5f, ip.Y, ip.X + 0.5f, ip.Y + ip.Height);
        CastUiText(g, LStr(L"属性", L"PROPERTIES"), ip.X + 10.0f, ip.Y + 3.0f, 120.0f, 26.0f, 11.4f, true, cText);
        FillRound(g, ip.X + 10.0f, ip.Y + 29.0f, 24.0f, 2.2f, 1.0f, cAccent);
        CastUiText(g, L"≡", ip.X + ip.Width - 30.0f, ip.Y + 3.0f, 22.0f, 26.0f, 11.0f, false, cMuted, 1);

        // 属性页签
        const float itabY = ip.Y + 32.0f, itabH = 26.0f;
        Gp::SolidBrush ibb(Clr(255, 29, 30, 34)); g.FillRectangle(&ibb, ip.X, itabY, ip.Width, itabH);
        const float halfW = ip.Width * 0.5f;
        if (g_hot == 711) FillRound(g, ip.X + 2.0f, itabY + 2.0f, halfW - 4.0f, itabH - 4.0f, 2.0f, Clr(255, 42, 44, 50));
        if (g_hot == 712) FillRound(g, ip.X + halfW + 2.0f, itabY + 2.0f, halfW - 4.0f, itabH - 4.0f, 2.0f, Clr(255, 42, 44, 50));
        CastUiText(g, LStr(L"参数设置", L"Parameters"), ip.X, itabY, halfW, itabH - 2.0f, 9.0f, g_propTab == 0, g_propTab == 0 ? cAccent : Clr(255, 146, 149, 158), 1);
        if (g_propTab == 0) FillRound(g, ip.X + halfW * 0.5f - 22.0f, itabY + itabH - 2.0f, 44.0f, 2.0f, 1.0f, cAccent);
        CastUiText(g, LStr(L"播放进度", L"Progress"), ip.X + halfW, itabY, halfW, itabH - 2.0f, 9.0f, g_propTab == 1, g_propTab == 1 ? cAccent : Clr(255, 146, 149, 158), 1);
        if (g_propTab == 1) FillRound(g, ip.X + halfW + halfW * 0.5f - 22.0f, itabY + itabH - 2.0f, 44.0f, 2.0f, 1.0f, cAccent);
        Gp::Pen vs(Clr(255, 62, 64, 72), 1.0f); g.DrawLine(&vs, ip.X + halfW, itabY + 5.0f, ip.X + halfW, itabY + itabH - 5.0f);

        const float px = ip.X + 10.0f;
        const float pw = ip.Width - 20.0f;
        const float bottom = ip.Y + ip.Height - 6.0f;
        float y = ip.Y + 65.0f;
        const Gp::Color cLabel(255, 154, 157, 167);
        const Gp::Color cVal(255, 226, 228, 233);

        if (g_propTab == 1) {
            // ---------------- 播放进度页 ----------------
            std::wstring nm = L"—", kindStr = L"—", stateStr = L"—";
            int dimW = 0, dimH = 0, pages = 0, previewOnly = 0;
            FileKind skind = FK_OTHER;
            {
                std::lock_guard<std::mutex> lk(g_castFileStore->mu);
                auto& files = g_castFileStore->files;
                if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
                    const CastFile& f = files[(size_t)g_fileSel];
                    nm = f.name; skind = f.kind; pages = (int)f.slides.size(); previewOnly = f.previewOnly;
                    stateStr = f.state == 1 ? (f.error.empty() ? LStr(L"就绪", L"Ready") : f.error)
                                            : (f.state == 0 ? LStr(L"正在准备…", L"Preparing…") : LStr(L"不可用", L"Unavailable"));
                }
            }
            LocalPreviewEnsure();
            if (g_localPrev.video && g_localPrev.video->IsOpen() && g_localPrev.video->HasFrame()) { dimW = g_localPrev.video->FrameWidth(); dimH = g_localPrev.video->FrameHeight(); }
            else if (!g_localPrev.img.empty()) { dimW = g_localPrev.iw; dimH = g_localPrev.ih; }
            if (skind == FK_IMAGE) kindStr = LStr(L"图片", L"Image");
            else if (skind == FK_VIDEO) kindStr = LStr(L"视频", L"Video");
            else if (skind == FK_PPT) kindStr = previewOnly ? LStr(L"演示文稿", L"Presentation") : Fmt(LStr(L"演示文稿 · %d 页", L"Presentation · %d slides"), pages);
            else if (skind == FK_PDF) kindStr = Fmt(LStr(L"PDF · %d 页", L"PDF · %d pages"), pages);
            else if (skind == FK_WINDOW) kindStr = LStr(L"窗口投屏", L"Window");
            else kindStr = LStr(L"文档", L"Document");
            const CastStyle selStyle = SelectedCastStyle();
            float y2 = ip.Y + 65.0f;
            auto line = [&](const std::wstring& lab, const std::wstring& val, const Gp::Color& vc = Gp::Color(255, 226, 228, 233)) {
                if (y2 + 20.0f > bottom) return;
                CastUiText(g, lab, px, y2, 70.0f, 20.0f, 8.8f, false, cLabel);
                CastUiText(g, val, px + 68.0f, y2, pw - 68.0f, 20.0f, 8.8f, true, vc);
                y2 += 22.0f;
            };
            line(LStr(L"素材:", L"Media:"), nm);
            line(LStr(L"类型:", L"Kind:"), kindStr);
            line(LStr(L"状态:", L"State:"), stateStr, stateStr == LStr(L"就绪", L"Ready") ? Clr(255, 130, 206, 152) : Clr(255, 232, 190, 110));
            if (dimW > 0 && dimH > 0) line(LStr(L"尺寸:", L"Size:"), Fmt(L"%d × %d", dimW, dimH));
            float prog = 0.0f;
            if (skind == FK_VIDEO && g_localPrev.video && g_localPrev.video->IsOpen() && g_localPrev.video->HasFrame()) {
                const double dur = g_localPrev.video->Duration(), pos = g_localPrev.video->Position();
                auto fmtT = [](double sec) {
                    int s = std::max(0, (int)sec); wchar_t b[16] = {};
                    swprintf(b, 16, L"%02d:%02d", s / 60, s % 60); return std::wstring(b);
                };
                if (dur > 0.01) prog = (float)std::min(1.0, std::max(0.0, pos / dur));
                line(LStr(L"时间码:", L"Time:"), fmtT(pos) + L" / " + fmtT(dur));
            } else if (IsSlideDocKind(skind)) {
                const int total = std::max(1, pages);
                prog = (float)(g_fileSlide + 1) / total;
                line(LStr(L"页码:", L"Slide:"), Fmt(L"%d / %d", g_fileSlide + 1, total));
            } else if (skind == FK_IMAGE) {
                prog = 1.0f;
                line(LStr(L"模式:", L"Mode:"), LStr(L"静帧显示", L"Still"));
            } else if (skind == FK_WINDOW) {
                prog = 1.0f;
                line(LStr(L"模式:", L"Mode:"), LStr(L"实时窗口抓取", L"Live window capture"));
            }
            // 进度条
            {
                const float bx = px, bw2 = pw, by = y2 + 4.0f;
                if (y2 + 22.0f <= bottom) {
                    FillRound(g, bx, by, bw2, 6.0f, 3.0f, Clr(255, 28, 30, 34));
                    if (prog > 0.0f) FillRound(g, bx, by, std::max(3.0f, bw2 * std::min(1.0f, prog)), 6.0f, 3.0f, cAccent);
                    y2 += 24.0f;
                }
            }
            line(LStr(L"播放倍速:", L"Speed:"), Fmt(L"%.2fx · %s", selStyle.speedPct / 100.0f, selStyle.speedPct == 100 ? LStr(L"正常", L"Normal") : LStr(L"变速", L"Changed")));
            line(LStr(L"音量:", L"Volume:"), std::to_wstring(selStyle.volume) + L"%");
            line(LStr(L"播放模式:", L"Play mode:"), selStyle.loopOnce ? LStr(L"单次播放", L"Single") : LStr(L"循环播放", L"Loop"));
            line(LStr(L"结束处理:", L"On end:"), selStyle.endAutoNext ? LStr(L"自动切下一条", L"Auto next") : LStr(L"停留在当前", L"Stay"));
            line(LStr(L"时间裁剪:", L"Time trim:"), selStyle.trimEnabled
                 ? Fmt(LStr(L"开 · 0s → %d%%", L"On · 0s → %d%%"), selStyle.trimEndPct)
                 : LStr(L"关", L"Off"), selStyle.trimEnabled ? Clr(255, 246, 186, 92) : cVal);
            // 底部时间裁剪滑轨（可拖动）
            const RectF tt(ip.X + 16.0f, ip.Y + ip.Height - 58.0f, ip.Width - 32.0f, 20.0f);
            CastUiText(g, Fmt(LStr(L"时间裁剪终点: %d%%（拖动调整）", L"Trim end: %d%% (drag)"), selStyle.trimEndPct),
                       px, tt.Y - 24.0f, pw, 20.0f, 8.8f, false, cLabel);
            if (g_hot == 36 || g_press == 36) FillRound(g, tt.X - 2.0f, tt.Y, tt.Width + 4.0f, tt.Height, 3.0f, Clr(255, 44, 47, 54));
            FillRound(g, tt.X, tt.Y + 8.5f, tt.Width, 4.0f, 2.0f, Clr(255, 58, 61, 70));
            const float tp = (float)(std::max(10, std::min(100, selStyle.trimEndPct)) - 10) / 90.0f;
            FillRound(g, tt.X, tt.Y + 8.5f, std::max(3.0f, tt.Width * tp), 4.0f, 2.0f, selStyle.trimEnabled ? cAccent : Clr(255, 86, 100, 140));
            FillRound(g, tt.X + tt.Width * tp - 4.0f, tt.Y + 5.0f, 8.0f, 12.0f, 2.0f, Clr(255, 236, 240, 248));
            CastUiText(g, LStr(L"裁剪开关在「参数设置」中切换", L"Toggle trim in Parameters"), px, tt.Y + 22.0f, pw, 18.0f, 8.2f, false, Clr(255, 112, 115, 125));
        } else {
        // 媒体名称
        CastUiText(g, LStr(L"媒体名称:", L"Media:"), px, y, 58.0f, 22.0f, 8.8f, false, cLabel);
        {
            const RectF nb(px + 60.0f, y, pw - 60.0f, 22.0f);
            FillRound(g, nb.X, nb.Y, nb.Width, nb.Height, 2.0f, Clr(255, 27, 28, 32));
            StrokeRound(g, nb.X, nb.Y, nb.Width, nb.Height, 2.0f, Clr(255, 58, 60, 68));
            std::wstring nm = L"—";
            if (count > 0 && g_fileSel >= 0 && g_fileSel < count) nm = rows[(size_t)g_fileSel].name;
            CastUiText(g, nm, nb.X + 6.0f, nb.Y, nb.Width - 12.0f, nb.Height, 8.8f, true, cVal);
        }
        y += 20.0f;
        // 层级调整
        CastUiText(g, LStr(L"层级调整:", L"Layer:"), px, y, 58.0f, 18.0f, 8.8f, false, cLabel);
        CastUiText(g, L"▲  ▼  ▲  ▼", px + 62.0f, y, 100.0f, 18.0f, 8.6f, true, Clr(255, 68, 134, 244));
        y += 18.0f;
        Gp::Pen sep(Clr(255, 53, 55, 62), 1.0f); g.DrawLine(&sep, px, y, px + pw, y); y += 2.0f;

        auto section = [&](const wchar_t* title) {
            if (y + 19.0f > bottom) return false;
            CastUiText(g, std::wstring(L"▾ ") + title, px, y, pw, 18.0f, 9.2f, true, Clr(255, 228, 230, 235));
            y += 17.0f; return true;
        };
        auto checkRow = [&](const wchar_t* label, bool on, int hotKey = -1) {
            if (y + 17.0f > bottom) { y += 17.0f; return; }
            if (hotKey > 0 && g_hot == hotKey)
                FillRound(g, px, y, pw, 16.0f, 2.0f, Clr(255, 48, 50, 56));
            const float by = y + 2.5f;
            if (on) {
                FillRound(g, px + 2.0f, by, 13.0f, 13.0f, 2.0f, Clr(255, 76, 178, 102));
                Gp::Pen ck(Clr(255, 250, 252, 250), 1.5f);
                g.DrawLine(&ck, px + 5.0f, by + 6.5f, px + 7.6f, by + 9.2f);
                g.DrawLine(&ck, px + 7.6f, by + 9.2f, px + 12.2f, by + 4.2f);
            } else {
                FillRound(g, px + 2.0f, by, 13.0f, 13.0f, 2.0f, Clr(255, 34, 36, 41));
                StrokeRound(g, px + 2.0f, by, 13.0f, 13.0f, 2.0f, Clr(255, 86, 89, 99));
            }
            CastUiText(g, label, px + 22.0f, y, pw - 22.0f, 17.0f, 8.8f, false, Clr(255, 202, 204, 212));
            y += 17.0f;
        };
        auto comboRow = [&](const wchar_t* label, const wchar_t* val, int hotKey = -1) {
            if (y + 21.0f > bottom) { y += 21.0f; return; }
            CastUiText(g, label, px, y, 64.0f, 20.0f, 8.8f, false, cLabel);
            const RectF cb(px + 68.0f, y, pw - 68.0f, 20.0f);
            FillRound(g, cb.X, cb.Y, cb.Width, cb.Height, 2.0f,
                      (hotKey > 0 && (g_hot == hotKey || g_press == hotKey)) ? Clr(255, 44, 47, 56) : Clr(255, 27, 28, 32));
            StrokeRound(g, cb.X, cb.Y, cb.Width, cb.Height, 2.0f,
                        (hotKey > 0 && g_hot == hotKey) ? Clr(255, 82, 128, 220) : Clr(255, 58, 60, 68));
            CastUiText(g, val, cb.X + 6.0f, cb.Y, cb.Width - 22.0f, cb.Height, 8.8f, false, cVal);
            CastUiText(g, L"⌄", cb.X + cb.Width - 18.0f, cb.Y - 1.0f, 14.0f, cb.Height, 10.0f, false, cMuted, 1);
            y += 21.0f;
        };
        auto sliderRow = [&](const wchar_t* label, const wchar_t* val, float pct, int hotKey = -1) {
            if (y + 21.0f > bottom) { y += 21.0f; return; }
            CastUiText(g, label, px, y, 60.0f, 20.0f, 8.8f, false, cLabel);
            const float tx = px + 62.0f;
            const float tw = std::max(26.0f, pw - 62.0f - 42.0f);
            const float ty = y + 9.5f;
            FillRound(g, tx, ty, tw, 3.0f, 1.5f, Clr(255, 64, 67, 76));
            const float fw = std::max(2.0f, tw * std::min(1.0f, std::max(0.0f, pct)));
            FillRound(g, tx, ty, fw, 3.0f, 1.5f, (hotKey > 0 && g_hot == hotKey) ? Clr(255, 86, 150, 255) : Clr(255, 52, 124, 246));
            const float kx = tx + fw;
            FillRound(g, kx - 3.0f, ty - 3.5f, 7.0f, 10.0f, 2.0f, Clr(255, 232, 238, 250));
            const RectF vb(px + pw - 36.0f, y, 36.0f, 20.0f);
            FillRound(g, vb.X, vb.Y, vb.Width, vb.Height, 2.0f, Clr(255, 27, 28, 32));
            StrokeRound(g, vb.X, vb.Y, vb.Width, vb.Height, 2.0f, Clr(255, 58, 60, 68));
            CastUiText(g, val, vb.X, vb.Y, vb.Width, vb.Height, 8.6f, false, cVal, 1);
            y += 21.0f;
        };

        const CastStyle selStyle = SelectedCastStyle();
        uint64_t selectedId = 0;
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            auto& files = g_castFileStore->files;
            if (g_fileSel >= 0 && g_fileSel < (int)files.size()) selectedId = files[(size_t)g_fileSel].id;
        }
        if (section(LStr(L"基础", L"General"))) {
            const bool isMainSel = count > 0 && selectedId != 0 && selectedId == g_mainFileId;
            checkRow(isMainSel ? LStr(L"已设为主画面（切换自动回位）", L"Main screen (auto-return)")
                               : LStr(L"设为主画面（切换自动回位）", L"Set as main (auto-return)"), isMainSel, 42);
            checkRow(LStr(L"切换时从头开始播放", L"Play from start on switch"), selStyle.playFromStart != 0, 43);
            checkRow(LStr(L"启用时间裁剪", L"Enable time trim"), selStyle.trimEnabled != 0, 44);
            comboRow(LStr(L"播放模式:", L"Play mode:"), selStyle.loopOnce ? LStr(L"单次播放", L"Single") : LStr(L"循环播放", L"Loop"), 45);
            comboRow(LStr(L"结束模式:", L"End mode:"), selStyle.endAutoNext ? LStr(L"自动下一条", L"Auto next") : LStr(L"播完停留", L"Stay"), 46);
            wchar_t spdVal[32] = {};
            swprintf_s(spdVal, L"%.1f", selStyle.speedPct / 100.0f);
            sliderRow(LStr(L"播放倍速:", L"Speed:"), spdVal,
                      (float)(selStyle.speedPct - 25) / 175.0f, 30);
            sliderRow(LStr(L"音量调节:", L"Volume:"), std::to_wstring(selStyle.volume).c_str(),
                      selStyle.volume / 100.0f, 35);

            // 位置 X / Y（可左右拖动修改偏移）
            if (y + 20.0f <= bottom) {
                CastUiText(g, LStr(L"位置:", L"Position:"), px, y, 60.0f, 20.0f, 8.8f, false, cLabel);
                const float fx = px + 62.0f;
                const float fw2 = (pw - 62.0f - 4.0f) * 0.5f;
                auto field = [&](const RectF& fr, const wchar_t* tag, const std::wstring& val, int hotKey) {
                    const bool h = (g_hot == hotKey) || (g_press == hotKey);
                    FillRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f, h ? Clr(255, 42, 46, 56) : Clr(255, 27, 28, 32));
                    StrokeRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f, (g_hot == hotKey) ? Clr(255, 82, 128, 220) : Clr(255, 58, 60, 68));
                    CastUiText(g, tag, fr.X + 5.0f, fr.Y, 12.0f, fr.Height, 8.2f, true, Clr(255, 108, 112, 124));
                    CastUiText(g, val, fr.X + 16.0f, fr.Y, fr.Width - 20.0f, fr.Height, 8.6f, false, cVal, 2);
                };
                field(RectF(fx, y, fw2, 20.0f), L"X", std::to_wstring(selStyle.posX), 49);
                field(RectF(fx + fw2 + 4.0f, y, fw2, 20.0f), L"Y", std::to_wstring(selStyle.posY), 50);
                y += 20.0f;
            }
            // 大小 W / H（可左右拖动缩放比例）
            int dimW = 0, dimH = 0;
            LocalPreviewEnsure();
            if (g_localPrev.video && g_localPrev.video->IsOpen() && g_localPrev.video->HasFrame()) { dimW = g_localPrev.video->FrameWidth(); dimH = g_localPrev.video->FrameHeight(); }
            else if (!g_localPrev.img.empty()) { dimW = g_localPrev.iw; dimH = g_localPrev.ih; }
            if (y + 20.0f <= bottom) {
                CastUiText(g, LStr(L"大小:", L"Size:"), px, y, 60.0f, 20.0f, 8.8f, false, cLabel);
                const float fx = px + 62.0f;
                const float fw2 = (pw - 62.0f - 4.0f) * 0.5f;
                auto field2 = [&](const RectF& fr, const wchar_t* tag, const std::wstring& val, int hotKey) {
                    const bool h = (g_hot == hotKey) || (g_press == hotKey);
                    FillRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f, h ? Clr(255, 42, 46, 56) : Clr(255, 27, 28, 32));
                    StrokeRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f, (g_hot == hotKey) ? Clr(255, 82, 128, 220) : Clr(255, 58, 60, 68));
                    CastUiText(g, tag, fr.X + 5.0f, fr.Y, 12.0f, fr.Height, 8.2f, true, Clr(255, 108, 112, 124));
                    CastUiText(g, val, fr.X + 16.0f, fr.Y, fr.Width - 20.0f, fr.Height, 8.6f, false, cVal, 2);
                };
                const int outW = dimW > 0 ? (int)std::lround(dimW * selStyle.scalePct / 100.0) : 0;
                const int outH = dimH > 0 ? (int)std::lround(dimH * selStyle.scalePct / 100.0) : 0;
                field2(RectF(fx, y, fw2, 20.0f), L"W", outW > 0 ? std::to_wstring(outW) : L"—", 51);
                field2(RectF(fx + fw2 + 4.0f, y, fw2, 20.0f), L"H", outH > 0 ? std::to_wstring(outH) : L"—", 52);
                y += 20.0f;
            }
            // 旋转（点击数值切换 0/90/180/270，右侧 ↺ 复位）
            if (y + 20.0f <= bottom) {
                CastUiText(g, LStr(L"旋转:", L"Rotate:"), px, y, 60.0f, 20.0f, 8.8f, false, cLabel);
                const RectF fr(px + 62.0f, y, 74.0f, 20.0f);
                FillRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f,
                          (g_hot == 33 ? Clr(255, 44, 48, 58) : Clr(255, 27, 28, 32)));
                StrokeRound(g, fr.X, fr.Y, fr.Width, fr.Height, 2.0f,
                            (g_hot == 33 ? Clr(255, 82, 128, 220) : Clr(255, 58, 60, 68)));
                const std::wstring rotTxt = std::to_wstring(selStyle.rotation) + L"°";
                CastUiText(g, rotTxt, fr.X + 5.0f, fr.Y, fr.Width - 10.0f, fr.Height, 8.6f, false, cVal, 2);
                const RectF rr(px + pw - 24.0f, y, 24.0f, 20.0f);
                if (g_hot == 34) FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 2.0f, Clr(255, 44, 48, 58));
                CastUiText(g, L"↺", rr.X, rr.Y, rr.Width, rr.Height, 10.0f, false,
                           g_hot == 34 ? Clr(255, 226, 230, 240) : cMuted, 1);
                y += 20.0f;
            }
            sliderRow(LStr(L"透明度:", L"Opacity:"), std::to_wstring(selStyle.opacity).c_str(),
                      selStyle.opacity / 100.0f, 31);
            comboRow(LStr(L"混合:", L"Blend:"), selStyle.blendMode ? LStr(L"叠加增亮", L"Add") : LStr(L"覆盖", L"Normal"), 47);
            checkRow(LStr(L"保持比例", L"Keep aspect ratio"), selStyle.keepAspect != 0, 32);
            checkRow(LStr(L"启用透明通道", L"Enable alpha channel"), selStyle.useAlpha != 0, 48);
        }
        // 更多属性（3×2 快捷开关，点击循环切换真实效果）
        const wchar_t* more[6] = {
            LStr(L"增亮", L"Bright"), LStr(L"镜像", L"Mirror"), LStr(L"裁剪", L"Crop"),
            LStr(L"时间码", L"TC"), LStr(L"边框", L"Border"), LStr(L"RGB", L"RGB")
        };
        const int moreVal[6] = { selStyle.colorBoost, selStyle.mirror, selStyle.fitCover,
                                 selStyle.showTimecode, selStyle.border, selStyle.rgbCorrect };
        if (y + 4.0f <= bottom - 41.0f) {
            Gp::Pen sep2(Clr(255, 53, 55, 62), 1.0f); g.DrawLine(&sep2, px, bottom - 43.0f, px + pw, bottom - 43.0f);
        }
        {
            const float gGap = 3.0f, gH = 17.0f;
            const float gW = (pw - gGap * 2.0f) / 3.0f;
            const float gY = bottom - gH * 2.0f - gGap;
            if (gY >= y - 1.0f) {
                for (int i = 0; i < 6; ++i) {
                    const int col = i % 3, row = i / 3;
                    const float cx2 = px + col * (gW + gGap), cy2 = gY + row * (gH + gGap);
                    const int kRow = 80 + i;
                    const bool hRow = (g_hot == kRow || g_press == kRow), act = moreVal[i] != 0;
                    FillRound(g, cx2, cy2, gW, gH, 2.0f, hRow ? Clr(255, 58, 61, 70) : (act ? Clr(255, 52, 44, 32) : Clr(255, 32, 34, 39)));
                    StrokeRound(g, cx2, cy2, gW, gH, 2.0f, act ? Clr(255, 170, 112, 46) : Clr(255, 62, 64, 73));
                    const wchar_t* vt = L"关";
                    if (i == 0) vt = moreVal[i] == 1 ? LStr(L"增亮", L"Bright") : (moreVal[i] == 2 ? LStr(L"鲜艳", L"Vivid") : LStr(L"标准", L"Std"));
                    else if (i == 2) vt = moreVal[i] ? LStr(L"铺满", L"Cover") : LStr(L"适应", L"Fit");
                    else vt = moreVal[i] ? LStr(L"开", L"On") : LStr(L"关", L"Off");
                    CastUiText(g, std::wstring(more[i]) + L":" + vt, cx2, cy2, gW, gH, 8.0f, act,
                               act ? Clr(255, 248, 196, 112) : Clr(255, 164, 167, 178), 1);
                }
            }
        }
        }
    }

    // ============================== 底部：预案组网格 ==============================
    {
        const RectF pl = PlaylistPanelRect(l);
        Gp::SolidBrush plb(Clr(255, 32, 33, 38)); g.FillRectangle(&plb, pl.X, pl.Y, pl.Width, pl.Height);
        Gp::Pen top(Clr(255, 62, 64, 72), 1.0f); g.DrawLine(&top, pl.X, pl.Y, pl.X + pl.Width, pl.Y);
        // 标题栏
        Gp::SolidBrush hb(Clr(255, 35, 36, 41)); g.FillRectangle(&hb, pl.X, pl.Y + 1.0f, pl.Width, 33.0f);
        // 九宫格图标 + 添加按钮（切换 9/18 格 / 把当前素材加入预案组）
        const int maxSlots = std::min(18, 9 * std::max(1, g_playlistRows));
        const std::vector<int> groupRows = GetGroupRowSlots(g_presetGroup);
        const int slotCount = std::min(maxSlots, (int)groupRows.size());
        if (g_hot == 63 || g_press == 63) FillRound(g, pl.X + 4.0f, pl.Y + 3.0f, 26.0f, 29.0f, 3.0f, Clr(255, 66, 68, 77));
        for (int gy = 0; gy < 3; ++gy) for (int gx = 0; gx < 3; ++gx)
            FillRound(g, pl.X + 11.0f + gx * 4.2f, pl.Y + 13.0f + gy * 4.2f, 2.6f, 2.6f, 0.6f,
                      g_hot == 63 ? Clr(255, 246, 186, 92) : Clr(255, 156, 159, 170));
        if (g_hot == 64 || g_press == 64) FillRound(g, pl.X + 31.0f, pl.Y + 3.0f, 22.0f, 29.0f, 3.0f, Clr(255, 66, 68, 77));
        CastUiText(g, L"+", pl.X + 30.0f, pl.Y + 1.0f, 22.0f, 33.0f, 15.0f, false,
                   g_hot == 64 ? cAccent : Clr(255, 170, 173, 184), 1);
        // 预案组标签（0=素材库全部并同步，1..3=独立预案组）
        const float atx = pl.X + 58.0f;
        for (int gi = 0; gi < 4; ++gi) {
            const RectF trc = PresetTabRect(gi, l);
            const bool asel = (g_presetGroup == gi), ahot = (g_hot == 65 + gi);
            if (asel) {
                Gp::SolidBrush ab(Clr(255, 45, 47, 53)); g.FillRectangle(&ab, trc.X, trc.Y, trc.Width, 33.0f);
                Gp::SolidBrush adot(cAccent); g.FillEllipse(&adot, trc.X + 11.0f, pl.Y + 15.0f, 7.0f, 7.0f);
                std::wstring ttl;
                if (gi == 0) ttl = Fmt(LStr(L"素材库 (%d)", L"Library (%d)"), count);
                else ttl = Fmt(LStr(L"预案组 %d (%d)", L"Preset %d (%d)"), gi, std::min(18, (int)GetGroupRowSlots(gi).size()));
                CastUiText(g, ttl, trc.X + 20.0f, trc.Y, trc.Width - 22.0f, 30.0f, gi == 0 ? 9.2f : 8.6f, true, Clr(255, 244, 245, 248), gi == 0 ? 2 : 0);
                FillRound(g, trc.X + 8.0f, pl.Y + 32.0f, trc.Width - 16.0f, 2.0f, 1.0f, cAccent);
                if (gi == 0) { Gp::SolidBrush adot(cAccent); g.FillEllipse(&adot, trc.X + 11.0f, pl.Y + 15.0f, 7.0f, 7.0f); }
            } else {
                if (ahot) FillRound(g, trc.X + 2.0f, pl.Y + 4.0f, trc.Width - 4.0f, 27.0f, 3.0f, Clr(255, 50, 52, 60));
                const std::wstring lbl = gi == 0 ? LStr(L"素材库", L"Library")
                                                 : Fmt(LStr(L"预案组 %d", L"Preset %d"), gi);
                CastUiText(g, lbl, trc.X, trc.Y, trc.Width, 33.0f, 9.2f, false,
                           ahot ? Clr(255, 220, 222, 230) : Clr(255, 136, 139, 148), 1);
            }
        }
        CastUiText(g, Fmt(LStr(L"%d 格 · 点击切换预案", L"%d slots · click to cue"), maxSlots),
                   pl.X + pl.Width - 160.0f, pl.Y + 1.0f, 150.0f, 33.0f, 8.6f, false, Clr(255, 118, 121, 130), 2);
        Gp::Pen hln(Clr(255, 55, 57, 64), 1.0f); g.DrawLine(&hln, pl.X, pl.Y + 34.0f, pl.X + pl.Width, pl.Y + 34.0f);

        const int hoverSlot = (g_hot >= 610 && g_hot < 628 && g_hot < 640) ? g_hot - 610 : -1;
        const int hoverDelSlot = (g_hot >= 640 && g_hot < 658) ? g_hot - 640 : -1;
        for (int i = 0; i < maxSlots; ++i) {
            const RectF sr = SlotRect(i, l);
            const bool sel = (i < slotCount && groupRows[(size_t)i] == g_fileSel);
            const bool hot = (i == hoverSlot);
            const bool addSlot = (i == slotCount && slotCount < maxSlots);
            Gp::SolidBrush cell(Clr(255, hot ? 58 : 50, hot ? 60 : 52, hot ? 68 : 59));
            FillRound(g, sr.X, sr.Y, sr.Width, sr.Height, 1.5f, sel ? Clr(255, 54, 56, 63) : (hot ? Clr(255, 58, 60, 68) : (addSlot ? Clr(255, 46, 48, 54) : Clr(255, 43, 45, 51))));
            StrokeRound(g, sr.X, sr.Y, sr.Width, sr.Height, 1.5f,
                        sel ? Clr(255, 240, 148, 54) : (hot ? Clr(255, 94, 97, 106) : Clr(255, 66, 68, 76)), sel ? 1.8f : 1.0f);
            // 底部编号条
            const float stripH = 19.0f;
            const float sx = sr.X + 2.0f, sy2 = sr.Y + sr.Height - stripH - 1.0f, sw = sr.Width - 4.0f;
            if (sel) {
                FillRound(g, sx, sy2, sw, stripH, 1.0f, Clr(255, 232, 140, 48));
                CastUiText(g, std::to_wstring(i + 1), sx + 4.0f, sy2, 28.0f, stripH, 8.2f, true, Clr(255, 36, 24, 12), 0);
            } else {
                Gp::SolidBrush sb(Clr(255, 31, 33, 38)); g.FillRectangle(&sb, sx, sy2, sw, stripH);
                CastUiText(g, std::to_wstring(i + 1), sx + 4.0f, sy2, 28.0f, stripH, 8.2f, false, Clr(255, 140, 143, 152), 0);
            }
            const float contentH = sr.Height - stripH - 3.0f;
            if (i < slotCount) {
                const FileRowView& fv = rows[(size_t)groupRows[(size_t)i]];
                Gp::Color k1, k2; kindColors(fv.kind, k1, k2);
                const float thW = std::min(42.0f, sr.Width - 18.0f);
                const float thH = std::min(28.0f, std::max(14.0f, contentH - 32.0f));
                const RectF th(sr.X + (sr.Width - thW) * 0.5f, sr.Y + 6.0f, thW, thH);
                Gp::Bitmap* thumb = EnsureCastThumb(fv.id, fv.rev, fv.kind, fv.state, fv.thumbPath);
                if (thumb) {
                    const RectF tb(sr.X + 2.0f, sr.Y + 2.0f, sr.Width - 4.0f, contentH);
                    FillRound(g, tb.X, tb.Y, tb.Width, tb.Height, 2.5f, Clr(255, 20, 21, 24));
                    DrawCastThumbFit(g, thumb, tb);
                } else {
                    FillRoundGrad(g, th.X, th.Y, th.Width, th.Height, 2.5f, k1, k2);
                    DrawFileKindIcon(g, th.X + th.Width * 0.5f, th.Y + th.Height * 0.5f, std::min(17.0f, th.Height * 0.6f), (int)fv.kind, Clr(255, 250, 250, 252));
                }
                if (sel) {
                    const float ocx = sr.X + sr.Width * 0.5f, ocy = sr.Y + 2.0f + contentH * 0.5f;
                    Gp::SolidBrush obg(Clr(170, 20, 21, 24));
                    g.FillEllipse(&obg, ocx - 11.0f, ocy - 11.0f, 22.0f, 22.0f);
                    Gp::Pen cring(Clr(255, 248, 250, 252), 1.4f);
                    g.DrawEllipse(&cring, ocx - 8.5f, ocy - 8.5f, 17.0f, 17.0f);
                    Gp::SolidBrush tri(Clr(255, 248, 250, 252));
                    Gp::PointF pts[3] = { Gp::PointF(ocx - 2.5f, ocy - 4.5f), Gp::PointF(ocx + 4.8f, ocy), Gp::PointF(ocx - 2.5f, ocy + 4.5f) };
                    g.FillPolygon(&tri, pts, 3);
                }
                const float nameY = th.Y + th.Height + 2.0f;
                const float nameH = std::max(10.0f, sy2 - nameY - 1.0f);
                if (thumb && sel && nameH > 8.0f)
                    FillRound(g, sr.X + 4.0f, nameY - 1.0f, sr.Width - 8.0f, nameH + 1.0f, 1.5f, Clr(170, 20, 21, 24));
                CastUiText(g, fv.name, sr.X + 6.0f, nameY, sr.Width - 12.0f, nameH, 8.2f, sel, sel ? Clr(255, 242, 243, 246) : Clr(255, 196, 199, 207));
                // 进度细线
                const float barY = sy2 - 4.5f;
                float prog = 0.0f;
                if (fv.kind == FK_VIDEO) {
                    if (sel && g_localPrev.video && g_localPrev.video->IsOpen()) {
                        const double dur = g_localPrev.video->Duration();
                        prog = dur > 0.01 ? (float)std::min(1.0, std::max(0.0, g_localPrev.video->Position() / dur)) : 0.0f;
                    } else prog = 0.0f;
                } else if (IsSlideDocKind(fv.kind) && fv.slides > 1) {
                    prog = sel ? (float)(g_fileSlide + 1) / (float)fv.slides : 0.0f;
                } else if (fv.kind == FK_IMAGE) prog = sel ? 1.0f : 0.0f;
                const float bx = sr.X + 8.0f, bw = sr.Width - 16.0f;
                FillRound(g, bx, barY, bw, 2.4f, 1.2f, Clr(255, 62, 65, 73));
                if (prog > 0.0f) FillRound(g, bx, barY, std::max(2.0f, bw * std::min(1.0f, prog)), 2.4f, 1.2f, sel ? Clr(255, 240, 148, 54) : Clr(255, 92, 110, 176));
                // 右上角“×”删除素材（选中或悬停该格时显示）
                {
                    const bool delHot = (g_hot == 640 + i || g_press == 640 + i);
                    const bool delVisible = delHot || (hot && i == hoverSlot) || sel;
                    if (delVisible) {
                        const RectF dr = SlotDeleteRect(i, l);
                        FillRound(g, dr.X, dr.Y, dr.Width, dr.Height, dr.Width * 0.5f,
                                  delHot ? Clr(255, 226, 72, 72) : Clr(215, 20, 22, 28));
                        StrokeRound(g, dr.X, dr.Y, dr.Width, dr.Height, dr.Width * 0.5f,
                                    delHot ? Clr(255, 255, 166, 166) : Clr(255, 112, 116, 128), 1.0f);
                        const float dcx = dr.X + dr.Width * 0.5f, dcy = dr.Y + dr.Height * 0.5f;
                        const float rr = dr.Width * 0.21f;
                        Gp::Pen xp(delHot ? Clr(255, 255, 255, 255) : Clr(255, 226, 228, 235), 1.5f);
                        xp.SetStartCap(Gp::LineCapRound); xp.SetEndCap(Gp::LineCapRound);
                        g.DrawLine(&xp, dcx - rr, dcy - rr, dcx + rr, dcy + rr);
                        g.DrawLine(&xp, dcx + rr, dcy - rr, dcx - rr, dcy + rr);
                    }
                }
            } else if (addSlot) {
                const float cx = sr.X + sr.Width * 0.5f, cy = sr.Y + contentH * 0.5f - 2.0f;
                CastUiText(g, L"+" , cx - 14.0f, cy - 16.0f, 28.0f, 26.0f, 20.0f, false, Clr(255, 232, 140, 48), 1);
                CastUiText(g, LStr(L"添加素材", L"Add media"), sr.X + 4.0f, cy + 8.0f, sr.Width - 8.0f, 16.0f, 7.8f, false, Clr(255, 146, 149, 158), 1);
            }
        }
        // 拖动换位：目标槽高亮 + 跟随鼠标的素材浮标
        if (g_slotDragging && g_slotDragFrom >= 0 && g_slotDragFrom < slotCount) {
            const int ti = g_slotDragTarget;
            if (ti >= 0 && ti < slotCount && ti != g_slotDragFrom) {
                const RectF tr = SlotRect(ti, l);
                FillRound(g, tr.X, tr.Y, tr.Width, tr.Height, 1.5f, Clr(70, 240, 148, 54));
                StrokeRound(g, tr.X, tr.Y, tr.Width, tr.Height, 1.5f, Clr(255, 246, 186, 92), 2.4f);
            }
            const FileRowView& fv = rows[(size_t)groupRows[(size_t)g_slotDragFrom]];
            const float gw = std::min(92.0f, std::max(56.0f, SlotRect(0, l).Width * 0.92f));
            const float gh = gw * 0.68f;
            const float gx = (float)g_slotDragX - gw * 0.5f;
            const float gy = (float)g_slotDragY - gh * 0.5f - 6.0f;
            FillRound(g, gx - 3.0f, gy - 3.0f, gw + 6.0f, gh + 6.0f, 4.0f, Clr(215, 24, 26, 31));
            Gp::Bitmap* thumb = EnsureCastThumb(fv.id, fv.rev, fv.kind, fv.state, fv.thumbPath);
            if (thumb) DrawCastThumbFit(g, thumb, RectF(gx, gy, gw, gh));
            else {
                Gp::Color k1, k2; kindColors(fv.kind, k1, k2);
                FillRoundGrad(g, gx, gy, gw, gh, 3.0f, k1, k2);
                DrawFileKindIcon(g, gx + gw * 0.5f, gy + gh * 0.5f, 20.0f, (int)fv.kind, Clr(255, 250, 250, 252));
            }
            StrokeRound(g, gx, gy, gw, gh, 3.0f, Clr(255, 246, 186, 92), 1.8f);
            const float ly = gy + gh + 2.0f;
            FillRound(g, gx, ly, gw, 16.0f, 2.0f, Clr(215, 24, 26, 31));
            CastUiText(g, fv.name, gx + 3.0f, ly, gw - 6.0f, 16.0f, 8.0f, true, Clr(255, 244, 245, 248));
            if (ti >= 0 && ti < slotCount && ti != g_slotDragFrom) {
                CastUiText(g, Fmt(LStr(L"移到第 %d 格", L"Move to slot %d"), ti + 1),
                           (float)g_slotDragX - 66.0f, (float)g_slotDragY + 20.0f, 132.0f, 20.0f, 8.6f, true,
                           Clr(255, 246, 186, 92), 1);
            }
        }
    }

    // ============================== 底部状态栏 ==============================
    {
        const RectF sb = StatusBarRect(l);
        Gp::SolidBrush sbb(Clr(255, 22, 23, 26)); g.FillRectangle(&sbb, sb.X, sb.Y, sb.Width, sb.Height);
        Gp::Pen tl(Clr(255, 47, 49, 55), 1.0f); g.DrawLine(&tl, sb.X, sb.Y, sb.X + sb.Width, sb.Y);
        bool conn = false; int fps = 0;
        std::wstring status = GetSendStatus(conn, fps);
        if (g_sendUiOn.load()) status += L" · " + GetProgramOutputStatus();
        Gp::SolidBrush st(conn ? Clr(255, 88, 200, 120) : Clr(255, 230, 148, 60));
        g.FillEllipse(&st, sb.X + 10.0f, sb.Y + 9.0f, 6.0f, 6.0f);
        CastUiText(g, LStr(L"3A播控台 · 媒体播控", L"3A Broadcast Console"), sb.X + 22.0f, sb.Y, 150.0f, sb.Height, 8.4f, true, Clr(255, 170, 173, 184));
        CastUiText(g, status, sb.X + 158.0f, sb.Y, std::max(80.0f, l.W - 158.0f - 280.0f), sb.Height, 8.4f, false, Clr(255, 132, 135, 145));
        const float cbx = CopyBtnRect(l).X;
        CastUiText(g, LStr(L"本机: ", L"Local: ") + g_localAddr, cbx - 228.0f, sb.Y, 220.0f, sb.Height, 8.4f, false, Clr(255, 152, 155, 166), 2);
        const RectF cb = CopyBtnRect(l);
        const bool cHot = (g_hot == 22);
        const bool copied = (GetTickCount() < g_copyFlashUntil);
        FillRound(g, cb.X, cb.Y, cb.Width, cb.Height, 2.0f, copied ? Clr(255, 46, 112, 74) : Clr(255, cHot ? 66 : 48, cHot ? 69 : 51, cHot ? 78 : 59));
        StrokeRound(g, cb.X, cb.Y, cb.Width, cb.Height, 2.0f, copied ? Clr(255, 84, 176, 118) : Clr(255, 74, 77, 86));
        CastUiText(g, copied ? LStr(L"已复制", L"Copied") : LStr(L"复制", L"Copy"), cb.X, cb.Y, cb.Width, cb.Height, 8.2f, false,
               copied ? Clr(255, 190, 244, 210) : Clr(255, 186, 189, 199), 1);
    }
}
void DrawReceivePage(Gp::Graphics& g, const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    FillRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(235, 255, 255, 255));
    StrokeRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(255, 229, 232, 246));

    UiText(g, LStr(L"用网线直连，免配置直接投屏", L"Direct cable casting, no setup"), p.X + 18.0f, p.Y + 14.0f, p.Width - 170.0f, 24.0f, 15.0f, true, Clr(255, 40, 46, 80));
    UiText(g, LStr(L"两台电脑用网线连接（或同一 Wi-Fi）→ 点「搜索设备」→ 选发送端，本机立即全屏只显示投屏内容",
                   L"Connect both PCs with an Ethernet cable (or same Wi-Fi) → Search → pick a sender; this PC shows only the cast content full screen"),
           p.X + 18.0f, p.Y + 40.0f, p.Width - 36.0f, 20.0f, 10.8f, false, Clr(255, 116, 122, 150));

    // 搜索按钮
    const RectF sr = SearchBtnRect(l);
    const bool sHot = (g_hot == 30), sDown = (g_press == 30);
    if (g_searching) {
        FillRound(g, sr.X, sr.Y, sr.Width, sr.Height, sr.Height * 0.5f, Clr(255, 232, 235, 250));
        UiText(g, LStr(L"搜索中…", L"Searching…"), sr.X, sr.Y, sr.Width, sr.Height, 12.6f, true, Clr(255, 96, 98, 180), 1);
    } else {
        FillRoundGrad(g, sr.X, sr.Y + (sDown ? 1.0f : 0.0f), sr.Width, sr.Height, sr.Height * 0.5f, Clr(255, 116, 112, 250), Clr(255, 66, 134, 246));
        DrawSearchIcon(g, sr.X + 24.0f, sr.Y + sr.Height * 0.5f, 15.0f, Clr(255, 255, 255, 255));
        UiText(g, LStr(L"搜索设备", L"Search"), sr.X + 20.0f, sr.Y, sr.Width - 20.0f, sr.Height, 12.6f, true, Clr(255, 255, 255, 255), 1);
    }
    UiText(g, g_recvStatus, p.X + 18.0f, p.Y + 80.0f, p.Width - 36.0f, 20.0f, 10.8f, false, Clr(255, 110, 116, 144));

    // 设备列表
    const RectF dr = DevListRect(l);
    FillRound(g, dr.X, dr.Y, dr.Width, dr.Height, 12.0f, Clr(255, 248, 250, 255));
    StrokeRound(g, dr.X, dr.Y, dr.Width, dr.Height, 12.0f, Clr(255, 230, 234, 247));
    ClampDevScroll(l);
    if (g_devs.empty()) {
        const float cx = dr.X + dr.Width * 0.5f;
        const float cy = dr.Y + dr.Height * 0.44f;
        Gp::SolidBrush soft(Clr(255, 236, 239, 252));
        g.FillEllipse(&soft, cx - 28.0f, cy - 28.0f, 56.0f, 56.0f);
        DrawCastGlyph(g, cx, cy, 30.0f, Clr(255, 118, 124, 196));
        UiTextMulti(g, g_searching ? LStr(L"正在查找发送端…", L"Looking for senders…")
                                   : LStr(L"暂未发现发送端\n请确认对方已打开 3A播控台，并用网线直连或连接同一局域网", L"No sender found yet\nMake sure 3A Broadcast Console is open on the other PC and both are on a direct cable or the same LAN"),
                    dr.X + 16.0f, cy + 36.0f, dr.Width - 32.0f, 48.0f, 11.8f, false, Clr(255, 128, 134, 160), 1);
    } else {
        const int vis = DevListVisibleRows(l);
        for (int r = 0; r < vis; ++r) {
            const int idx = g_devScroll + r;
            if (idx >= (int)g_devs.size()) break;
            const float ry = dr.Y + 2.0f + r * 52.0f;
            const RectF rr(dr.X + 4.0f, ry, dr.Width - 8.0f, 48.0f);
            const bool sel = (idx == g_devSel);
            const bool hot = (idx == g_devHover);
            if (sel) {
                FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 10.0f, Clr(255, 234, 237, 255));
                StrokeRound(g, rr.X, rr.Y, rr.Width, rr.Height, 10.0f, Clr(200, 132, 128, 246));
            } else if (hot) {
                FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 10.0f, Clr(255, 244, 246, 253));
            }
            FillRound(g, rr.X + 10.0f, rr.Y + 8.0f, 34.0f, 34.0f, 10.0f, sel ? Clr(255, 222, 225, 255) : Clr(255, 239, 242, 252));
            DrawCastGlyph(g, rr.X + 27.0f, rr.Y + 24.0f, 22.0f, sel ? Clr(255, 96, 98, 244) : Clr(255, 118, 124, 196));
            const float nameX = rr.X + 54.0f;
            const float rightW = 112.0f;
            UiText(g, g_devs[idx].name, nameX, rr.Y + 5.0f, rr.Width - 54.0f - rightW, 20.0f, 12.8f, true, sel ? Clr(255, 64, 60, 188) : Clr(255, 40, 46, 80));
            UiText(g, g_devs[idx].ip + L":" + std::to_wstring(g_devs[idx].port), nameX, rr.Y + 25.0f, rr.Width - 54.0f - rightW, 18.0f, 10.8f, false, Clr(255, 116, 122, 150));
            // 状态徽标
            const std::wstring badge = g_devs[idx].casting ? LStr(L"正在投屏", L"Casting") : LStr(L"已打开", L"Ready");
            const Gp::Color bcol = g_devs[idx].casting ? Clr(255, 30, 150, 90) : Clr(255, 190, 126, 34);
            const Gp::Color bbg = g_devs[idx].casting ? Clr(255, 227, 247, 235) : Clr(255, 255, 243, 224);
            const float bw = 76.0f, bh = 24.0f;
            const float bx = rr.X + rr.Width - bw - 12.0f, by = rr.Y + (48.0f - bh) * 0.5f;
            FillRound(g, bx, by, bw, bh, bh * 0.5f, bbg);
            Gp::SolidBrush bd(bcol);
            g.FillEllipse(&bd, bx + 10.0f, by + 9.0f, 6.0f, 6.0f);
            UiText(g, badge, bx + 16.0f, by, bw - 18.0f, bh, 10.2f, true, bcol, 1);
        }
        const int total = (int)g_devs.size();
        if (total > vis) {
            const float trackX = dr.X + dr.Width - 8.0f, trackY = dr.Y + 8.0f, trackH = dr.Height - 16.0f;
            FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Clr(255, 231, 234, 246));
            const float thumbH = std::max(22.0f, trackH * (float)vis / (float)total);
            const int maxSc = std::max(1, total - vis);
            const float thumbY = trackY + (trackH - thumbH) * (float)g_devScroll / (float)maxSc;
            FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Clr(255, 162, 164, 226));
        }
    }

    // 手动输入地址
    const RectF ipf = RecvIpFieldRect(l);
    const RectF ptf = RecvPortFieldRect(l);
    UiText(g, LStr(L"手动连接", L"Manual"), p.X + 18.0f, ipf.Y, 72.0f, ipf.Height, 11.4f, true, Clr(255, 82, 88, 124));
    const bool ipFocus = (GetFocus() == g_editRecvIp);
    FillRound(g, ipf.X, ipf.Y, ipf.Width, ipf.Height, 10.0f, Clr(255, 255, 255, 255));
    StrokeRound(g, ipf.X, ipf.Y, ipf.Width, ipf.Height, 10.0f, ipFocus ? Clr(255, 108, 104, 246) : Clr(255, 216, 221, 242), ipFocus ? 1.6f : 1.0f);
    UiText(g, L":", ptf.X - 18.0f, ipf.Y, 12.0f, ipf.Height, 14.0f, true, Clr(255, 100, 106, 136), 1);
    const bool ptFocus = (GetFocus() == g_editRecvPort);
    FillRound(g, ptf.X, ptf.Y, ptf.Width, ptf.Height, 10.0f, Clr(255, 255, 255, 255));
    StrokeRound(g, ptf.X, ptf.Y, ptf.Width, ptf.Height, 10.0f, ptFocus ? Clr(255, 108, 104, 246) : Clr(255, 216, 221, 242), ptFocus ? 1.6f : 1.0f);
    UiText(g, LStr(L"IP 地址 · 端口可在发送端「本机投屏地址」查看", L"See IP · port on the sender's “Local address”"),
           ptf.X + ptf.Width + 12.0f, ipf.Y, std::max(60.0f, p.X + p.Width - 18.0f - (ptf.X + ptf.Width + 12.0f)), ipf.Height, 10.2f, false, Clr(255, 136, 142, 166));

    // 底部提示 + 主按钮
    UiText(g, LStr(L"连接后本机全屏只显示对方投屏内容 · 按 Esc 退出", L"Full screen shows only the cast content · press Esc to exit"),
           p.X + 18.0f, p.Y + p.Height - 68.0f, p.Width - 220.0f, 44.0f, 11.0f, false, Clr(255, 112, 118, 146));
    const RectF cb = RecvConnectBtnRect(l);
    const bool cHot = (g_hot == 31), cDown = (g_press == 31);
    FillRoundGrad(g, cb.X, cb.Y + (cDown ? 1.0f : 0.0f), cb.Width, cb.Height, cb.Height * 0.5f, Clr(255, 116, 112, 250), Clr(255, 66, 134, 246));
    UiText(g, LStr(L"连接并投屏", L"Connect & Cast"), cb.X, cb.Y, cb.Width, cb.Height, 14.0f, true, Clr(255, 255, 255, 255), 1);
}

void DrawWiredPage(Gp::Graphics& g, const CastUiLayout& l) {
    const RectF p = RecvPanelRect(l);
    FillRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(235, 255, 255, 255));
    StrokeRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(255, 229, 232, 246));

    UiText(g, LStr(L"用线直连电视 / 投影仪，只显示要投的内容", L"Cast to a TV / projector over cable — only the chosen content is shown"),
           p.X + 18.0f, p.Y + 12.0f, p.Width - 300.0f, 24.0f, 15.0f, true, Clr(255, 40, 46, 80));
    UiText(g, LStr(L"HDMI / Type-C / DP 线连接 → Windows 选「扩展」→ 选显示器和内容 → 开始",
                   L"HDMI / Type-C / DP → Windows Extend → pick display & content → Start"),
           p.X + 18.0f, p.Y + 38.0f, p.Width - 300.0f, 20.0f, 10.6f, false, Clr(255, 116, 122, 150));

    // 扩展显示 / 刷新显示器
    const RectF eb = WiredExtendBtnRect(l);
    const bool eHot = (g_hot == 42), eDown = (g_press == 42);
    FillRound(g, eb.X, eb.Y, eb.Width, eb.Height, 10.0f, Clr(eHot ? 255 : 238, 240, 242, 253));
    StrokeRound(g, eb.X, eb.Y, eb.Width, eb.Height, 10.0f, Clr(255, 214, 219, 242));
    UiText(g, LStr(L"扩展显示", L"Extend"), eb.X, eb.Y, eb.Width, eb.Height, 11.6f, false, Clr(255, 76, 82, 120), 1);

    const RectF rb = WiredRefreshBtnRect(l);
    const bool rHot = (g_hot == 40), rDown = (g_press == 40);
    FillRoundGrad(g, rb.X, rb.Y + (rDown ? 1.0f : 0.0f), rb.Width, rb.Height, rb.Height * 0.5f, Clr(255, 116, 112, 250), Clr(255, 66, 134, 246));
    UiText(g, LStr(L"刷新显示器", L"Refresh"), rb.X, rb.Y, rb.Width, rb.Height, 12.2f, true, Clr(255, 255, 255, 255), 1);

    // 显示器列表
    const RectF ml = MonListRect(l);
    FillRound(g, ml.X, ml.Y, ml.Width, ml.Height, 12.0f, Clr(255, 248, 250, 255));
    StrokeRound(g, ml.X, ml.Y, ml.Width, ml.Height, 12.0f, Clr(255, 230, 234, 247));
    ClampMonScroll(l);
    if (g_mons.empty()) {
        const float cx = ml.X + ml.Width * 0.5f;
        Gp::SolidBrush soft(Clr(255, 236, 239, 252));
        g.FillEllipse(&soft, cx - 22.0f, ml.Y + 12.0f, 44.0f, 44.0f);
        DrawMonitorIcon(g, cx, ml.Y + 34.0f, 24.0f, Clr(255, 118, 124, 196));
        UiTextMulti(g, LStr(L"未检测到外接电视 / 投影仪\n请插好 HDMI / Type-C / DP 线，再点右上角「扩展显示」",
                            L"No external TV / projector detected\nPlug in HDMI / Type-C / DP, then click Extend"),
                    ml.X + 16.0f, ml.Y + 58.0f, ml.Width - 32.0f, 42.0f, 11.2f, false, Clr(255, 128, 134, 160), 1);
    } else {
        const int vis = MonListVisibleRows(l);
        for (int r = 0; r < vis; ++r) {
            const int idx = g_monScroll + r;
            if (idx >= (int)g_mons.size()) break;
            const float ry = ml.Y + 2.0f + r * 46.0f;
            const RectF rr(ml.X + 4.0f, ry, ml.Width - 8.0f, 42.0f);
            const bool sel = (idx == g_monSel);
            const bool hot = (idx == g_monHover);
            if (sel) {
                FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(255, 234, 237, 255));
                StrokeRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(200, 132, 128, 246));
            } else if (hot) {
                FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(255, 244, 246, 253));
            }
            FillRound(g, rr.X + 8.0f, rr.Y + 5.0f, 32.0f, 32.0f, 9.0f, sel ? Clr(255, 222, 225, 255) : Clr(255, 239, 242, 252));
            DrawMonitorIcon(g, rr.X + 24.0f, rr.Y + 21.0f, 19.0f, sel ? Clr(255, 96, 98, 244) : Clr(255, 118, 124, 196));
            const int mw = (int)(g_mons[idx].rc.right - g_mons[idx].rc.left);
            const int mh = (int)(g_mons[idx].rc.bottom - g_mons[idx].rc.top);
            const float bx = rr.X + rr.Width - 84.0f;
            UiText(g, g_mons[idx].name, rr.X + 48.0f, rr.Y + 3.0f, bx - (rr.X + 48.0f) - 8.0f, 19.0f, 12.2f, true, sel ? Clr(255, 64, 60, 188) : Clr(255, 40, 46, 80));
            UiText(g, Fmt(LStr(L"%d × %d · 外接扩展屏", L"%d × %d · Extended display"), mw, mh),
                   rr.X + 48.0f, rr.Y + 21.0f, bx - (rr.X + 48.0f) - 8.0f, 17.0f, 10.2f, false, Clr(255, 116, 122, 150));
            FillRound(g, bx, rr.Y + 10.0f, 72.0f, 22.0f, 11.0f, sel ? Clr(255, 227, 247, 235) : Clr(255, 238, 241, 252));
            UiText(g, sel ? LStr(L"已选择", L"Selected") : LStr(L"电视/投影", L"TV / PJ"), bx, rr.Y + 10.0f, 72.0f, 22.0f, 10.0f, true,
                   sel ? Clr(255, 30, 150, 90) : Clr(255, 100, 106, 138), 1);
        }
        const int total = (int)g_mons.size();
        if (total > vis) {
            const float trackX = ml.X + ml.Width - 8.0f, trackY = ml.Y + 8.0f, trackH = ml.Height - 16.0f;
            FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Clr(255, 231, 234, 246));
            const float thumbH = std::max(22.0f, trackH * (float)vis / (float)total);
            const int maxSc = std::max(1, total - vis);
            const float thumbY = trackY + (trackH - thumbH) * (float)g_monScroll / (float)maxSc;
            FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Clr(255, 162, 164, 226));
        }
    }

    // 投屏内容选择
    UiText(g, LStr(L"选择投屏内容（只把所选内容显示到电视 / 投影仪）", L"Choose what to show on the TV / projector"),
           p.X + 18.0f, ml.Y + ml.Height + 4.0f, p.Width - 36.0f, 22.0f, 12.4f, true, Clr(255, 60, 66, 100));
    const wchar_t* titles[3] = { LStr(L"整个主屏幕", L"Entire screen"), LStr(L"指定窗口", L"Window"), LStr(L"自定义区域", L"Custom region") };
    const wchar_t* subs[3] = { LStr(L"镜像主屏到电视", L"Mirror primary display"), LStr(L"只投所选窗口内容", L"Only the chosen window"), LStr(L"框选屏幕某个局部", L"Pick part of the screen") };
    for (int i = 0; i < 3; ++i) {
        const RectF r = WiredModeRect(i, l);
        const bool sel = (g_wiredMode == i);
        const bool hot = (g_hot == 43 + i);
        if (sel) {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 12.0f, Clr(255, 238, 240, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 12.0f, Clr(255, 108, 104, 246), 1.8f);
        } else {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 12.0f, Clr(hot ? 255 : 225, 255, 255, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 12.0f, Clr(255, 226, 230, 244));
        }
        const Gp::Color ic = sel ? Clr(255, 96, 96, 244) : Clr(255, 98, 106, 138);
        FillRound(g, r.X + 10.0f, r.Y + 13.0f, 36.0f, 36.0f, 10.0f, sel ? Clr(255, 222, 225, 255) : Clr(255, 243, 245, 252));
        const float cx = r.X + 28.0f, cy = r.Y + 31.0f;
        if (i == 0) DrawMonitorIcon(g, cx, cy, 20.0f, ic);
        else if (i == 1) DrawWindowIcon(g, cx, cy, 20.0f, ic);
        else DrawCropIcon(g, cx, cy, 20.0f, ic);
        const float tx = r.X + 52.0f;
        const float tw = r.Width - 58.0f;
        UiText(g, titles[i], tx, r.Y + 10.0f, tw, 20.0f, 12.2f, true, sel ? Clr(255, 66, 62, 190) : Clr(255, 36, 41, 72));
        UiText(g, subs[i], tx, r.Y + 31.0f, tw, 18.0f, 9.8f, false, Clr(255, 116, 122, 150));
    }

    // 内容详情区
    const RectF dr = WiredDetailRect(l);
    if (g_wiredMode == 0) {
        FillRound(g, dr.X, dr.Y, dr.Width, dr.Height, 11.0f, Clr(255, 249, 250, 255));
        StrokeRound(g, dr.X, dr.Y, dr.Width, dr.Height, 11.0f, Clr(255, 232, 235, 247));
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        Gp::SolidBrush soft(Clr(255, 234, 236, 255));
        const float cx = dr.X + dr.Width * 0.5f;
        const float cy = dr.Y + std::min(dr.Height * 0.34f, 44.0f);
        g.FillEllipse(&soft, cx - 26.0f, cy - 26.0f, 52.0f, 52.0f);
        DrawMonitorIcon(g, cx, cy, 28.0f, Clr(255, 100, 98, 244));
        UiText(g, Fmt(LStr(L"将主屏幕（%d × %d）完整镜像到所选电视 / 投影仪", L"Mirror the primary display (%d × %d) to the selected TV / projector"), sw, sh),
               dr.X + 16.0f, cy + 30.0f, dr.Width - 32.0f, 22.0f, 12.4f, true, Clr(255, 48, 54, 88), 1);
        UiText(g, LStr(L"电视 / 投影仪全屏显示投屏画面，本机仍可继续操作；想要更干净的画面可选「指定窗口」或「自定义区域」",
                       L"The TV / projector shows only the cast full screen while this PC stays usable; choose Window or Region for a cleaner picture"),
               dr.X + 24.0f, cy + 52.0f, dr.Width - 48.0f, std::max(20.0f, dr.Height - (cy - dr.Y) - 54.0f), 10.4f, false, Clr(255, 116, 122, 150), 1);
    } else if (g_wiredMode == 1) {
        UiText(g, LStr(L"选择要投屏的窗口", L"Choose a window to cast"), dr.X + 2.0f, dr.Y, dr.Width - 100.0f, 30.0f, 12.2f, true, Clr(255, 44, 50, 84));
        const RectF wrb = WiredWinRefreshRect(l);
        const bool wh = (g_hot == 46);
        FillRound(g, wrb.X, wrb.Y, wrb.Width, wrb.Height, 8.0f, Clr(wh ? 255 : 235, 238, 240, 252));
        StrokeRound(g, wrb.X, wrb.Y, wrb.Width, wrb.Height, 8.0f, Clr(255, 214, 219, 242));
        UiText(g, LStr(L"刷新列表", L"Refresh"), wrb.X, wrb.Y, wrb.Width, wrb.Height, 10.8f, false, Clr(255, 76, 82, 120), 1);

        const RectF wl = WiredWinListRect(l);
        FillRound(g, wl.X, wl.Y, wl.Width, wl.Height, 10.0f, Clr(255, 250, 251, 255));
        StrokeRound(g, wl.X, wl.Y, wl.Width, wl.Height, 10.0f, Clr(255, 232, 235, 247));
        ClampWiredWinScroll(l);
        const int vis = WiredWinVisibleRows(l);
        if (g_wins.empty()) {
            UiTextMulti(g, LStr(L"没有找到可投屏的窗口\n请先打开需要投屏的窗口，再点右上角「刷新列表」", L"No capturable window found\nOpen a window first, then click Refresh"),
                        wl.X + 16.0f, wl.Y + wl.Height * 0.5f - 24.0f, wl.Width - 32.0f, 48.0f, 11.2f, false, Clr(255, 132, 138, 164), 1);
        } else {
            for (int r = 0; r < vis; ++r) {
                const int idx = g_winScroll + r;
                if (idx >= (int)g_wins.size()) break;
                const float ry = wl.Y + 2.0f + r * 38.0f;
                const RectF rr(wl.X + 4.0f, ry, wl.Width - 8.0f, 36.0f);
                const bool sel = (idx == g_winSel);
                const bool hot = (idx == g_winHover);
                if (sel) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 8.0f, Clr(255, 235, 237, 255));
                    StrokeRound(g, rr.X, rr.Y, rr.Width, rr.Height, 8.0f, Clr(200, 132, 128, 246));
                } else if (hot) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 8.0f, Clr(255, 244, 246, 253));
                }
                DrawWindowIcon(g, rr.X + 20.0f, rr.Y + 18.0f, 17.0f, sel ? Clr(255, 100, 98, 244) : Clr(255, 128, 134, 160));
                RECT wr = {};
                GetWindowRect(g_wins[idx].hwnd, &wr);
                const std::wstring sz = Fmt(L"%d × %d", (int)(wr.right - wr.left), (int)(wr.bottom - wr.top));
                const float szW = 72.0f;
                UiText(g, g_wins[idx].title, rr.X + 38.0f, rr.Y, rr.Width - 38.0f - szW - 8.0f, rr.Height, 11.6f, sel, sel ? Clr(255, 68, 64, 190) : Clr(255, 48, 54, 88));
                UiText(g, sz, rr.X + rr.Width - szW - 8.0f, rr.Y, szW, rr.Height, 10.2f, false, Clr(255, 132, 138, 164), 2);
            }
            const int total = (int)g_wins.size();
            if (total > vis && wl.Height > 24.0f) {
                const float trackX = wl.X + wl.Width - 8.0f, trackY = wl.Y + 8.0f, trackH = wl.Height - 16.0f;
                FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Clr(255, 231, 234, 246));
                const float thumbH = std::max(20.0f, trackH * (float)vis / (float)total);
                const int maxSc = std::max(1, total - vis);
                const float thumbY = trackY + (trackH - thumbH) * (float)g_winScroll / (float)maxSc;
                FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Clr(255, 162, 164, 226));
            }
        }
    } else {
        FillRound(g, dr.X, dr.Y, dr.Width, dr.Height, 11.0f, Clr(255, 249, 250, 255));
        StrokeRound(g, dr.X, dr.Y, dr.Width, dr.Height, 11.0f, Clr(255, 232, 235, 247));
        const float cx = dr.X + dr.Width * 0.5f;
        const float cy = dr.Y + std::min(dr.Height * 0.28f, 34.0f);
        Gp::SolidBrush soft(g_regionSet ? Clr(255, 231, 246, 238) : Clr(255, 238, 240, 252));
        g.FillEllipse(&soft, cx - 22.0f, cy - 22.0f, 44.0f, 44.0f);
        DrawCropIcon(g, cx, cy, 26.0f, g_regionSet ? Clr(255, 34, 160, 110) : Clr(255, 108, 110, 180));
        if (g_regionSet) {
            const int rw = (int)(g_region.right - g_region.left), rh = (int)(g_region.bottom - g_region.top);
            UiText(g, Fmt(LStr(L"已选择区域：(%d, %d) · %d × %d", L"Selected region: (%d, %d) · %d × %d"),
                          (int)g_region.left, (int)g_region.top, rw, rh),
                   dr.X + 16.0f, cy + 24.0f, dr.Width - 32.0f, 20.0f, 11.6f, true, Clr(255, 42, 120, 90), 1);
        } else {
            UiText(g, LStr(L"尚未选择投屏区域：点下方按钮在屏幕上框选", L"No region selected yet — click below and drag on screen"),
                   dr.X + 16.0f, cy + 24.0f, dr.Width - 32.0f, 20.0f, 11.2f, true, Clr(255, 60, 66, 100), 1);
        }
        const RectF pb = WiredRegionPickBtnRect(l);
        const bool ph = (g_hot == 47);
        if (g_regionSet) {
            FillRound(g, pb.X, pb.Y, pb.Width, pb.Height, 9.0f, Clr(ph ? 255 : 236, 239, 242, 253));
            StrokeRound(g, pb.X, pb.Y, pb.Width, pb.Height, 9.0f, Clr(255, 208, 214, 240));
            UiText(g, LStr(L"重新框选区域", L"Select again"), pb.X, pb.Y, pb.Width, pb.Height, 11.2f, false, Clr(255, 76, 82, 120), 1);
        } else {
            FillRoundGrad(g, pb.X, pb.Y, pb.Width, pb.Height, 9.0f, Clr(255, 116, 112, 250), Clr(255, 72, 132, 246));
            UiText(g, LStr(L"框选区域…", L"Select region…"), pb.X, pb.Y, pb.Width, pb.Height, 11.4f, true, Clr(255, 255, 255, 255), 1);
        }
    }

    // 底部：状态 + 开始/停止按钮
    const RectF sb = WiredStartBtnRect(l);
    std::wstring st;
    if (g_wiredOn) {
        st = Fmt(LStr(L"正在有线投屏到「%ls」· 内容：%ls", L"Casting by cable to “%ls” · content: %ls"),
                 g_wiredMonName.c_str(), SourceDisplayName(g_wiredMode).c_str());
    } else if (!g_wiredStatus.empty()) {
        st = g_wiredStatus;
    } else if (g_monSel >= 0 && g_monSel < (int)g_mons.size()) {
        st = LStr(L"已选择：", L"Selected: ") + g_mons[g_monSel].name + LStr(L" · 点击右侧按钮开始", L" · click the button to start");
    } else {
        st = LStr(L"请连接电视或投影仪", L"Connect a TV or projector");
    }
    UiText(g, st, p.X + 18.0f, sb.Y, std::max(40.0f, sb.X - 12.0f - (p.X + 18.0f)), sb.Height, 10.8f,
           g_wiredOn, g_wiredOn ? Clr(255, 34, 120, 78) : Clr(255, 108, 114, 142));
    const bool sHot = (g_hot == 41), sDown = (g_press == 41);
    if (g_wiredOn) {
        FillRound(g, sb.X, sb.Y, sb.Width, sb.Height, sb.Height * 0.5f, Clr(255, sDown ? 240 : (sHot ? 255 : 248), 242, 252));
        StrokeRound(g, sb.X, sb.Y, sb.Width, sb.Height, sb.Height * 0.5f, Clr(255, 222, 226, 242));
        UiText(g, LStr(L"停止有线投屏", L"Stop Wired Cast"), sb.X, sb.Y, sb.Width, sb.Height, 13.6f, true, Clr(255, 76, 82, 120), 1);
    } else {
        FillRoundGrad(g, sb.X, sb.Y + (sDown ? 1.0f : 0.0f), sb.Width, sb.Height, sb.Height * 0.5f,
                      Clr(255, 126, 112, 250), Clr(255, 64, 130, 246));
        UiText(g, LStr(L"开始有线投屏", L"Start Wired Cast"), sb.X, sb.Y, sb.Width, sb.Height, 13.6f, true, Clr(255, 255, 255, 255), 1);
    }
}

void PaintCastUi(HDC outDC, int W, int H) {
    EnsureGdiplus();
    const CastUiLayout l = UiLay(W, H);
    HDC mem = CreateCompatibleDC(outDC);
    HBITMAP bmp = CreateCompatibleBitmap(outDC, std::max(1, W), std::max(1, H));
    HGDIOBJ old = SelectObject(mem, bmp);
    {
        Gp::Graphics g(mem);
        g.SetSmoothingMode(Gp::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gp::TextRenderingHintAntiAliasGridFit);
        g.SetPixelOffsetMode(Gp::PixelOffsetModeHighQuality);
        DrawBackground(g, l);
        DrawHeader(g, l);
        g_tabSel = 0;
        DrawSendPage(g, l);
    }
    BitBlt(outDC, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

// ------------------------------------------------ 控件布局 / 交互

void LayoutEditControls(HWND hw) {
    RECT cr = {};
    GetClientRect(hw, &cr);
    const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
    const bool show = false;   // 播控台不再有接收投屏页，隐藏旧的接收端输入框
    const RectF ipf = RecvIpFieldRect(l);
    const RectF ptf = RecvPortFieldRect(l);
    if (g_editRecvIp) {
        MoveWindow(g_editRecvIp, (int)ipf.X + 10, (int)ipf.Y + 8, (int)ipf.Width - 20, (int)ipf.Height - 16, TRUE);
        ShowWindow(g_editRecvIp, show ? SW_SHOW : SW_HIDE);
    }
    if (g_editRecvPort) {
        MoveWindow(g_editRecvPort, (int)ptf.X + 8, (int)ptf.Y + 8, (int)ptf.Width - 16, (int)ptf.Height - 16, TRUE);
        ShowWindow(g_editRecvPort, show ? SW_SHOW : SW_HIDE);
    }
    if (g_editSearch) {
        const RectF sr = SearchBoxRect(l);
        MoveWindow(g_editSearch, (int)sr.X + 24, (int)sr.Y + 3, std::max(20, (int)sr.Width - 30), (int)sr.Height - 6, TRUE);
        ShowWindow(g_editSearch, SW_SHOW);
    }
}

void CreateCastUi(HWND hw) {
    EnsureGdiplus();
    EnsureWinsock();
    g_uiEditBrush = CreateSolidBrush(RGB(255, 255, 255));
    g_uiEditFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                               OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                               DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    const std::wstring ini = UserCfgFile(L"cast.ini");
    wchar_t ip[128] = {};
    wchar_t port[32] = {};
    GetPrivateProfileStringW(L"cast", L"ip", L"", ip, 128, ini.c_str());
    GetPrivateProfileStringW(L"cast", L"port", L"45990", port, 32, ini.c_str());
    g_editRecvIp = CreateWindowExW(0, L"EDIT", ip, WS_CHILD | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 10, 10, hw,
                                   (HMENU)(INT_PTR)521, GetModuleHandleW(nullptr), nullptr);
    g_editRecvPort = CreateWindowExW(0, L"EDIT", port, WS_CHILD | ES_AUTOHSCROLL | ES_NUMBER | ES_CENTER, 0, 0, 10, 10, hw,
                                     (HMENU)(INT_PTR)522, GetModuleHandleW(nullptr), nullptr);
    if (g_uiEditFont) {
        SendMessageW(g_editRecvIp, WM_SETFONT, (WPARAM)g_uiEditFont, FALSE);
        SendMessageW(g_editRecvPort, WM_SETFONT, (WPARAM)g_uiEditFont, FALSE);
    }
    g_uiDarkBrush = CreateSolidBrush(RGB(24, 25, 28));
    g_editSearch = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | ES_LEFT, 0, 0, 10, 10, hw,
                                   (HMENU)(INT_PTR)523, GetModuleHandleW(nullptr), nullptr);
    if (g_editSearch) {
        if (g_uiEditFont) SendMessageW(g_editSearch, WM_SETFONT, (WPARAM)g_uiEditFont, FALSE);
        SendMessageW(g_editSearch, EM_SETCUEBANNER, (WPARAM)TRUE, (LPARAM)L"搜索素材…");
        SendMessageW(g_editSearch, EM_LIMITTEXT, 100, 0);
    }
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(kDefaultPort);
    g_recvStatus = DefaultRecvStatusText();
    g_tabSel = 0;
    g_srcMode = 3;          // 默认文件投屏：只显示拖入软件的文件
    g_wiredMode = 0;
    g_fileHover = -1;
    g_fileScroll = 0;
    g_libTab = 0;
    g_fileSearch.clear();
    g_previewMode = 0;
    g_prevStyle = CastStyle();
    g_presetGroup = 0;
    for (int i = 0; i < 4; ++i) { g_groupSelId[i] = 0; g_groupSlide[i] = 0; if (i > 0) g_groupSlots[i].clear(); }
    g_playlistRows = 2;
    g_propTab = 0;
    g_showGuides = 1;
    LoadOutSizeConfig();
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        g_fileSel = g_castFileStore->files.empty() ? -1 : 0;
        g_fileSlide = 0;
        g_mainFileId = g_castFileStore->files.empty() ? 0 : g_castFileStore->files[0].id;
    }
    LayoutEditControls(hw);
}

void UpdateMouseHover(HWND hw, int x, int y) {
    RECT cr = {};
    GetClientRect(hw, &cr);
    const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
    const int key = CastHitKey(l, x, y, false);
    int fh = -1;
    const int count = CastFileCount();
    ClampFileScroll(l);
    const RectF lr = FileListRect(l);
    if (count > 0 && FRHit(lr, x, y)) {
        const std::vector<int> views = GetVisibleFileRows();
        const int r = (int)((y - lr.Y - 2.0f) / 50.0f);
        const int row = g_fileScroll + r;
        if (r >= 0 && y >= lr.Y + 2.0f && r < FileListVisibleRows(l) && row >= 0 && row < (int)views.size())
            fh = views[(size_t)row];
    }
    if (key != g_hot || fh != g_fileHover) {
        g_hot = key; g_fileHover = fh;
        InvalidateRect(hw, nullptr, FALSE);
    }
    const bool hand = (key > 0) || fh >= 0;
    SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
}

// ------------------------------------------------ 播控台完整交互动作

void CommitPreviewIfNeeded() {
    if (!g_previewMode) return;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            files[(size_t)g_fileSel].style = g_prevStyle;
            files[(size_t)g_fileSel].lastSlide = g_fileSlide;
            g_groupSelId[g_presetGroup] = files[(size_t)g_fileSel].id;
            g_groupSlide[g_presetGroup] = g_fileSlide;
        }
    }
    g_previewMode = 0;
}

void SwitchMonitorMode(HWND hw, int mode) {
    if (mode == 0) {
        if (g_previewMode) {
            CommitPreviewIfNeeded();
            if (!ReturnToMainScreen(hw, true)) {
                ApplySourceLive();
                ActivateSelectedMaterialFocus();
            }
        }
    } else {
        if (!g_previewMode) {
            uint64_t id = 0;
            {
                std::lock_guard<std::mutex> lk(g_castFileStore->mu);
                auto& files = g_castFileStore->files;
                if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
                    g_prevStyle = files[(size_t)g_fileSel].style;
                    id = files[(size_t)g_fileSel].id;
                } else {
                    g_prevStyle = CastStyle();
                }
            }
            g_prevFileId = id;
            g_prevSlide = g_fileSlide;
            g_previewMode = 1;
            g_localPrev.style = g_prevStyle;
        }
    }
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void SwitchPresetGroup(HWND hw, int g) {
    if (g < 0 || g > 3) return;
    if (g_previewMode) CommitPreviewIfNeeded();
    if (g == g_presetGroup) { if (hw) InvalidateRect(hw, nullptr, FALSE); return; }
    uint64_t wantId = 0;
    int wantSlide = 0;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            g_groupSelId[g_presetGroup] = files[(size_t)g_fileSel].id;
            g_groupSlide[g_presetGroup] = g_fileSlide;
        }
        g_presetGroup = g;
        wantId = g_groupSelId[g];
        wantSlide = g_groupSlide[g];
    }
    if (g_mainFileId != 0) {
        g_fileScroll = 0;
        if (ReturnToMainScreen(hw, true)) {
            if (hw) InvalidateRect(hw, nullptr, FALSE);
            return;
        }
    }
    const std::vector<int> rows = GetGroupRowSlots(g);
    int newSel = g_fileSel, newSlide = 0;
    bool found = false;
    if (wantId) {
        for (int r : rows) {
            if (FileIndexById(wantId) == r) { newSel = r; newSlide = wantSlide; found = true; break; }
        }
    }
    if (!found && !rows.empty()) { newSel = rows[0]; newSlide = 0; found = true; }
    if (found) {
        int total = 1;
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            auto& files = g_castFileStore->files;
            if (newSel >= 0 && newSel < (int)files.size()) total = std::max(1, FileTotalSlides(files[(size_t)newSel]));
        }
        g_fileSel = newSel;
        g_fileSlide = std::max(0, std::min(newSlide, total - 1));
        g_progPaused.store(false);
        if (g_previewMode) g_prevSlide = g_fileSlide;
    }
    g_fileScroll = 0;
    ApplySourceLive();
    ActivateSelectedMaterialFocus();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void MoveSelectedFile(HWND hw, int action) {
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        auto& files = store.files;
        const int count = (int)files.size();
        if (g_fileSel < 0 || g_fileSel >= count) return;
        int ni = g_fileSel;
        if (action == 0) ni = 0;
        else if (action == 1) ni = std::max(0, g_fileSel - 1);
        else if (action == 2) ni = std::min(count - 1, g_fileSel + 1);
        else if (action == 3) ni = count - 1;
        if (ni != g_fileSel) {
            CastFile f = std::move(files[(size_t)g_fileSel]);
            files.erase(files.begin() + g_fileSel);
            files.insert(files.begin() + ni, std::move(f));
            g_fileSel = ni;
            ++store.rev;
        }
    }
    ApplySourceLive();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void SetSelectedAsMain(HWND hw) {
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        auto& files = store.files;
        if (g_fileSel < 0 || g_fileSel >= (int)files.size()) return;
        g_mainFileId = files[(size_t)g_fileSel].id;
        if (g_fileSel != 0) {
            CastFile f = std::move(files[(size_t)g_fileSel]);
            f.style.playFromStart = 1;
            files.erase(files.begin() + g_fileSel);
            files.insert(files.begin(), std::move(f));
            g_fileSel = 0;
            ++store.rev;
        }
        g_groupSelId[g_presetGroup] = g_mainFileId;
        g_groupSlide[g_presetGroup] = 0;
    }
    ApplySourceLive();
    if (!g_previewMode) ActivateSelectedMaterialFocus();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void RemoveSelectedFile(HWND hw) {
    std::wstring cacheDir;
    std::wstring removedPath;
    uint64_t newMain = 0;
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& store = *g_castFileStore;
        auto& files = store.files;
        if (g_fileSel < 0 || g_fileSel >= (int)files.size()) return;
        const uint64_t rid = files[(size_t)g_fileSel].id;
        removedPath = files[(size_t)g_fileSel].path;
        if (IsSlideDocKind(files[(size_t)g_fileSel].kind) || files[(size_t)g_fileSel].kind == FK_OTHER) {
            cacheDir = FileCacheRoot() + L"\\doc_" + std::to_wstring(GetCurrentProcessId()) + L"_" + std::to_wstring(rid);
        }
        files.erase(files.begin() + g_fileSel);
        ++store.rev;
        for (int g = 0; g < 4; ++g) {
            auto& gs = g_groupSlots[g];
            gs.erase(std::remove(gs.begin(), gs.end(), rid), gs.end());
            if (g_groupSelId[g] == rid) g_groupSelId[g] = 0;
        }
        if (g_mainFileId == rid) g_mainFileId = files.empty() ? 0 : files[0].id;
        if (files.empty()) { g_fileSel = -1; g_fileSlide = 0; }
        else {
            if (g_fileSel >= (int)files.size()) g_fileSel = (int)files.size() - 1;
            g_fileSlide = 0;
            g_groupSelId[g_presetGroup] = files[(size_t)g_fileSel].id;
            g_groupSlide[g_presetGroup] = 0;
        }
        newMain = g_mainFileId;
        (void)newMain;
    }
    if (!cacheDir.empty()) RemoveDirTree(cacheDir);
    if (!removedPath.empty()) CloseNativePptForPath(removedPath);
    g_progPaused.store(false);
    if (!g_previewMode) ApplySourceLive();
    if (CastFileCount() == 0) ExitAllNativePptShows();
    else if (!g_previewMode) ActivateSelectedMaterialFocus();
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void ResetSelectedStyle(HWND hw) {
    if (g_previewMode) {
        g_prevStyle = CastStyle();
        if (hw) InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
            CastStyle keepRun;
            files[(size_t)g_fileSel].style = CastStyle();
        }
    }
    if (hw) InvalidateRect(hw, nullptr, FALSE);
}

void OpenWithShell(HWND hw, const std::wstring& path, bool selectInExplorer) {
    if (path.empty()) return;
    if (selectInExplorer) {
        std::wstring arg = L"/select,\"" + path + L"\"";
        ShellExecuteW(hw, L"open", L"explorer.exe", arg.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        ShellExecuteW(hw, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
}

void ExecuteCastAction(HWND hw, int key);

void ShowOutputSizeMenu(HWND hw) {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 9101, LStr(L"副屏全屏（适应显示器）", L"Secondary fullscreen (fit display)"));
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    struct SzOpt { int w, h; const wchar_t* text; };
    static const SzOpt opts[] = {
        { 1920, 1080, L"1920 × 1080" },
        { 1600, 900,  L"1600 × 900" },
        { 1280, 720,  L"1280 × 720" },
        { 1024, 576,  L"1024 × 576" },
        { 960, 540,   L"960 × 540" },
        { 800, 450,   L"800 × 450" },
        { 640, 360,   L"640 × 360" },
    };
    const bool full = g_outFullscreen.load();
    const int curW = g_outWinW.load(), curH = g_outWinH.load();
    if (full) CheckMenuItem(m, 9101, MF_BYCOMMAND | MF_CHECKED);
    for (int i = 0; i < (int)(sizeof(opts) / sizeof(opts[0])); ++i) {
        const int cmd = 9110 + i;
        AppendMenuW(m, MF_STRING, (UINT_PTR)cmd, opts[i].text);
        if (!full && curW == opts[i].w && curH == opts[i].h) CheckMenuItem(m, cmd, MF_BYCOMMAND | MF_CHECKED);
    }
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING | MF_DISABLED | MF_GRAYED, 0, LStr(L"窗口模式下可直接拖动副屏窗口边缘缩放", L"Drag the output window edges to resize in window mode"));
    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(hw);
    const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hw, nullptr);
    DestroyMenu(m);
    if (cmd == 9101) {
        SetOutWindowSize(true, curW, curH);
        return;
    }
    for (int i = 0; i < (int)(sizeof(opts) / sizeof(opts[0])); ++i) {
        if (cmd == 9110 + i) {
            SetOutWindowSize(false, opts[i].w, opts[i].h);
            return;
        }
    }
}

void ShowCastPopupMenu(HWND hw, int mi) {
    HMENU m = CreatePopupMenu();
    if (!m) return;
    struct Item { const wchar_t* label; int cmd; };
    std::vector<Item> items;
    auto add = [&](const wchar_t* label, int cmd) { items.push_back({label, cmd}); };
    auto sep = [&]() { items.push_back({nullptr, 0}); };
    if (mi == 0) { // 文件
        add(LStr(L"导入素材…", L"Import media…"), 24);
        add(LStr(L"清空素材库", L"Clear media bin"), 25);
        sep();
        add(LStr(L"保存工程…", L"Save project…"), 9023);
        add(LStr(L"打开工程…", L"Open project…"), 9024);
        sep();
        add(LStr(L"退出播控台", L"Exit console"), 9001);
    } else if (mi == 1) { // 编辑
        add(LStr(L"删除选中素材", L"Remove selected"), 9002);
        add(LStr(L"上移一层", L"Move up"), 39);
        add(LStr(L"下移一层", L"Move down"), 40);
        sep();
        add(LStr(L"复位当前素材属性", L"Reset selected style"), 9005);
    } else if (mi == 2) { // 资源
        add(LStr(L"全部素材", L"All media"), 59);
        add(LStr(L"视频输入源", L"Video sources"), 60);
        add(LStr(L"演示文稿组合", L"Presentation combos"), 61);
        add(LStr(L"已调特效素材", L"Styled media"), 62);
        sep();
        add(LStr(L"在资源管理器中显示", L"Show in Explorer"), 55);
    } else if (mi == 3) { // 画布
        add(g_showGuides ? LStr(L"隐藏参考线 / 变换框", L"Hide guides") : LStr(L"显示参考线 / 变换框", L"Show guides"), 54);
        add(LStr(L"旋转 +90°", L"Rotate +90°"), 33);
        add(LStr(L"旋转复位", L"Reset rotation"), 34);
        add(g_propTab == 0 ? LStr(L"保持比例切换", L"Toggle keep aspect") : LStr(L"复位为 1.0x", L"Reset speed"), g_propTab == 0 ? 32 : 56);
        sep();
        add(LStr(L"复位当前素材属性", L"Reset selected style"), 9005);
    } else if (mi == 4) { // 预案
        add(LStr(L"素材库（全部素材）", L"Library (all media)"), 65);
        add(LStr(L"预案组 1", L"Preset 1"), 66);
        add(LStr(L"预案组 2", L"Preset 2"), 67);
        add(LStr(L"预案组 3", L"Preset 3"), 68);
        sep();
        add(LStr(L"切回主画面", L"Return to main screen"), 9021);
        add(g_playlistRows == 2 ? LStr(L"切换为 9 格单行", L"Switch to 9 slots (1 row)") : LStr(L"切换为 18 格双行", L"Switch to 18 slots (2 rows)"), 63);
    } else if (mi == 5) { // 联机
        add(LStr(L"复制本机输出地址", L"Copy local output address"), 22);
        add(g_sendUiOn.load() ? LStr(L"停止播出", L"Stop playout") : LStr(L"开始播出", L"Start playout"), 23);
        sep();
        add(LStr(L"刷新监听 / 输出信息", L"Show output info"), 9011);
    } else if (mi == 6) { // 窗口
        add(LStr(L"最小化", L"Minimize"), 9009);
        add(LStr(L"切换窗口置顶", L"Toggle always on top"), 9010);
        sep();
        add(LStr(L"关闭播控台", L"Close console"), 9001);
    } else if (mi == 7) { // 输出
        add(g_sendUiOn.load() ? LStr(L"停止播出", L"Stop playout") : LStr(L"开始播出", L"Start playout"), 23);
        add(LStr(L"复制输出地址", L"Copy output address"), 22);
        sep();
        add(LStr(L"输出窗口大小…", L"Output window size…"), 9022);
        add(LStr(L"输出规格与状态…", L"Output spec && status…"), 9011);
    } else if (mi == 8) { // 工具
        add(LStr(L"打开播控台配置 (cast.ini)", L"Open cast.ini"), 9012);
        add(LStr(L"打开运行日志", L"Open runtime log"), 9014);
        sep();
        add(LStr(L"清空素材库", L"Clear media bin"), 25);
    } else if (mi == 9) { // 设置
        add(LStr(L"复位全部素材属性", L"Reset all styles"), 9015);
        add(LStr(L"切换 9/18 格预案面板", L"Toggle 9/18 slot panel"), 63);
        add(LStr(L"切换窗口置顶", L"Toggle always on top"), 9010);
    } else if (mi == 10) { // 帮助
        add(LStr(L"快捷键与操作说明…", L"Shortcuts && help…"), 9016);
        add(LStr(L"关于 3A播控台…", L"About 3A Console…"), 9017);
    }
    for (size_t i = 0; i < items.size(); ++i) {
        if (!items[i].label) AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
        else AppendMenuW(m, MF_STRING, (UINT_PTR)items[i].cmd, items[i].label);
    }
    POINT pt = {};
    GetCursorPos(&pt);
    SetForegroundWindow(hw);
    const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hw, nullptr);
    DestroyMenu(m);
    if (cmd <= 0) return;
    if (cmd == 9001) {
        if (g_standalone) DestroyWindow(hw); else ShowWindow(hw, SW_HIDE);
        return;
    }
    if (cmd == 9023) { SaveCastProject(hw); return; }
    if (cmd == 9024) { OpenCastProject(hw); return; }
    if (cmd == 9002) { RemoveSelectedFile(hw); return; }
    if (cmd == 9021) { ReturnToMainScreen(hw, true); return; }
    if (cmd == 9005) { ResetSelectedStyle(hw); return; }
    if (cmd == 9009) { ShowWindow(hw, SW_MINIMIZE); return; }
    if (cmd == 9010) {
        const LONG_PTR ex = GetWindowLongPtrW(hw, GWL_EXSTYLE);
        const bool topMost = (ex & WS_EX_TOPMOST) != 0;
        SetWindowPos(hw, topMost ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }
    if (cmd == 9011) {
        bool conn = false; int fps = 0;
        const std::wstring st = GetSendStatus(conn, fps);
        const std::wstring outSpec = g_outFullscreen.load()
            ? Fmt(LStr(L"副屏全屏（适应显示器）· 30fps", L"Secondary fullscreen · 30fps"))
            : Fmt(LStr(L"%d×%d 窗口 · 30fps", L"%d×%d window · 30fps"), (int)g_outWinW.load(), (int)g_outWinH.load());
        std::wstring msg = Fmt(LStr(L"输出规格：%ls\n本机输出地址：%ls\n播出状态：%ls\n连接状态：%ls\n副屏输出：%ls",
                                  L"Output: %ls\nAddress: %ls\nPlayout: %ls\nLink: %ls\nSecondary display: %ls"),
                               outSpec.c_str(), g_localAddr.c_str(), g_sendUiOn.load() ? LStr(L"播出中", L"ON AIR") : LStr(L"已停止", L"Stopped"),
                               conn ? LStr(L"已连接", L"Connected") : LStr(L"等待连接", L"Waiting"),
                               GetProgramOutputStatus().c_str());
        MessageBoxW(hw, msg.c_str(), L"3A播控台 · 输出信息", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (cmd == 9012) {
        const std::wstring ini = UserCfgFile(L"cast.ini");
        if (GetFileAttributesW(ini.c_str()) == INVALID_FILE_ATTRIBUTES) {
            WritePrivateProfileStringW(L"cast", L"port", L"45990", ini.c_str());
        }
        OpenWithShell(hw, ini, false);
        return;
    }
    if (cmd == 9014) {
        std::wstring dir = SelfExePath();
        const size_t sl = dir.find_last_of(L"\\/");
        if (sl != std::wstring::npos) dir.resize(sl);
        const std::wstring logPath = dir + L"\\wallpaper_log.txt";
        if (GetFileAttributesW(logPath.c_str()) != INVALID_FILE_ATTRIBUTES) OpenWithShell(hw, logPath, false);
        else MessageBoxW(hw, L"当前目录下没有 wallpaper_log.txt 日志文件。", L"3A播控台", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (cmd == 9015) {
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            for (auto& f : g_castFileStore->files) f.style = CastStyle();
        }
        if (g_previewMode) g_prevStyle = CastStyle();
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (cmd == 9022) { ShowOutputSizeMenu(hw); return; }
    if (cmd == 9016) {
        MessageBoxW(hw,
            L"空格：播放 / 暂停（本机预览与节目）\n← / →：上一张 / 下一张\n1~4：切换预案组\n"
            L"实时 / 预编：预编只改本机画面，点“实时”才上屏\n"
            L"属性面板：倍速、音量、位置、大小数值框可拖动修改；旋转点数值切换 90°\n"
            L"素材库：支持搜索、分类页签（本地文件 / 输入源 / 素材组合 / 特效）\n"
            L"底部预案格：单击切换素材；空槽 + 可导入素材",
            L"3A播控台 · 快捷键与操作说明", MB_OK | MB_ICONINFORMATION);
        return;
    }
    if (cmd == 9017) {
        MessageBoxW(hw, L"3A播控台\nWallMotion 媒体播控模块\n本机预览 · 节目单 · 预案组 · 文件投屏输出", L"关于 3A播控台", MB_OK | MB_ICONINFORMATION);
        return;
    }
    ExecuteCastAction(hw, cmd);
}

void ExecuteCastAction(HWND hw, int key) {
    if (key >= 700 && key <= 710) { ShowCastPopupMenu(hw, key - 700); return; }
    if (key == 711) { g_propTab = 0; InvalidateRect(hw, nullptr, FALSE); return; }
    if (key == 712) { g_propTab = 1; InvalidateRect(hw, nullptr, FALSE); return; }
    if (key == 22) {
        CopyTextToClipboard(hw, g_localAddr);
        g_copyFlashUntil = GetTickCount() + 1500;
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (key == 23) { ToggleSending(hw); return; }
    if (key == 69) { ShowOutputSizeMenu(hw); return; }
    if (key == 28) {
        if (CastFileCount() > 0) {
            g_progPaused.store(!g_progPaused.load());
            InvalidateRect(hw, nullptr, FALSE);
        }
        return;
    }
    if (key == 30 || key == 31 || key == 35 || key == 36 || key == 37 ||
        key == 49 || key == 50 || key == 51 || key == 52) {
        POINT pt = {};
        GetCursorPos(&pt);
        ScreenToClient(hw, &pt);
        ApplyCastSliderFromX(hw, key, pt.x);
        return;
    }
    if (key == 32) { MutateSelectedStyle(0, SelectedCastStyle().keepAspect ? 0 : 1); return; }
    if (key == 33) { MutateSelectedStyle(2, SelectedCastStyle().rotation + 90); return; }
    if (key == 34) { MutateSelectedStyle(2, 0); return; }
    if (key == 38) { MoveSelectedFile(hw, 0); return; }
    if (key == 39) { MoveSelectedFile(hw, 1); return; }
    if (key == 40) { MoveSelectedFile(hw, 2); return; }
    if (key == 41) { MoveSelectedFile(hw, 3); return; }
    if (key == 42) { SetSelectedAsMain(hw); return; }
    if (key == 43) { MutateSelectedStyle(8, SelectedCastStyle().playFromStart ? 0 : 1); return; }
    if (key == 44) { MutateSelectedStyle(11, SelectedCastStyle().trimEnabled ? 0 : 1); return; }
    if (key == 45) { MutateSelectedStyle(9, SelectedCastStyle().loopOnce ? 0 : 1); return; }
    if (key == 46) { MutateSelectedStyle(10, SelectedCastStyle().endAutoNext ? 0 : 1); return; }
    if (key == 47) { MutateSelectedStyle(13, SelectedCastStyle().blendMode + 1); return; }
    if (key == 48) { MutateSelectedStyle(14, SelectedCastStyle().useAlpha ? 0 : 1); return; }
    if (key == 54) { g_showGuides = g_showGuides ? 0 : 1; InvalidateRect(hw, nullptr, FALSE); return; }
    if (key >= 80 && key <= 85) {
        const int mf[6] = { 19, 15, 16, 17, 18, 20 };
        const int f = mf[key - 80];
        const CastStyle st = SelectedCastStyle();
        const int cur = f == 19 ? st.colorBoost : (f == 15 ? st.mirror : (f == 16 ? st.fitCover : (f == 17 ? st.showTimecode : (f == 18 ? st.border : st.rgbCorrect))));
        MutateSelectedStyle(f, f == 19 ? (cur + 1) % 3 : (cur ? 0 : 1));
        return;
    }
    if (key >= 90 && key <= 95) {
        // 兼容旧动作码：复位“更多”快捷效果
        const int mf[6] = { 19, 15, 16, 17, 18, 20 };
        MutateSelectedStyle(mf[key - 90], 0);
        return;
    }
    if (key == 55) {
        std::wstring p;
        FileKind kind = FK_OTHER;
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            auto& files = g_castFileStore->files;
            if (g_fileSel >= 0 && g_fileSel < (int)files.size()) {
                p = files[(size_t)g_fileSel].path;
                kind = files[(size_t)g_fileSel].kind;
            }
        }
        if (!p.empty()) {
            if (kind == FK_PPT) FocusPptPath(p);
            else OpenWithShell(hw, p, false);
        }
        return;
    }
    if (key == 56) { MutateSelectedStyle(3, 100); return; }
    if (key == 57) { SwitchMonitorMode(hw, 0); return; }
    if (key == 58) { SwitchMonitorMode(hw, 1); return; }
    if (key >= 59 && key <= 62) {
        g_libTab = key - 59;
        g_fileScroll = 0;
        g_fileSearch.clear();
        if (g_editSearch) SetWindowTextW(g_editSearch, L"");
        if (g_libTab == 1) RefreshWindowList();
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (key == 29) {
        RefreshWindowList();
        g_fileScroll = 0;
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (key == 63) {
        g_playlistRows = (g_playlistRows == 2) ? 1 : 2;
        RECT cr = {}; GetClientRect(hw, &cr);
        ClampFileScroll(UiLay((int)cr.right, (int)cr.bottom));
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (key == 64) { OpenAddFileDialog(hw); return; }
    if (key >= 65 && key <= 68) { SwitchPresetGroup(hw, key - 65); return; }
    if (key == 24) { OpenAddFileDialog(hw); return; }
    if (key == 25) { ClearCastFiles(hw); return; }
    if (key == 26) { if (!NativePptStep(-1)) StepCastSlide(-1); return; }
    if (key == 27) { if (!NativePptStep(1)) StepCastSlide(1); return; }
    if (key >= 640 && key < 658) {
        const int slot = key - 640;
        const std::vector<int> rows = GetGroupRowSlots(g_presetGroup);
        if (slot >= 0 && slot < (int)rows.size()) {
            SelectCastFile(rows[(size_t)slot]);
            RemoveSelectedFile(hw);
        }
        return;
    }
    if (key >= 610) {
        const int slot = key - 610;
        const std::vector<int> rows = GetGroupRowSlots(g_presetGroup);
        if (slot >= 0 && slot < (int)rows.size()) SelectCastFile(rows[(size_t)slot]);
        return;
    }
    if (key >= 600) {
        const int r = key - 600;
        if (g_libTab == 1) {
            const std::vector<int> wins = GetVisibleWindowRows();
            const int row = g_fileScroll + r;
            if (r >= 0 && row >= 0 && row < (int)wins.size()) {
                const WinEnt& we = g_wins[(size_t)wins[(size_t)row]];
                AddWindowCastFile(hw, we.hwnd, we.title);
            }
            return;
        }
        const std::vector<int> rows = GetGroupRowSlots(g_presetGroup); (void)rows;
        const std::vector<int> views = GetVisibleFileRows();
        if (r >= 0) {
            const int row = g_fileScroll + r;
            if (row >= 0 && row < (int)views.size()) SelectCastFile(views[(size_t)row]);
        }
        return;
    }
}
// ---------------- 画布素材变换框：拖动移动 / 拖 8 个手柄缩放 ----------------
struct CanvasHit {
    int mode = 0;   // 0 无 / 1 移动 / 2 手柄缩放
    int handle = 0; // 0..7 左上 上中 右上 左中 右中 左下 下中 右下
};

void CanvasHandlePos(const RectF& b, int hi, float& cx, float& cy) {
    const float mx = b.X + b.Width * 0.5f, my = b.Y + b.Height * 0.5f;
    switch (hi) {
        case 0: cx = b.X; cy = b.Y; break;
        case 1: cx = mx; cy = b.Y; break;
        case 2: cx = b.X + b.Width; cy = b.Y; break;
        case 3: cx = b.X; cy = my; break;
        case 4: cx = b.X + b.Width; cy = my; break;
        case 5: cx = b.X; cy = b.Y + b.Height; break;
        case 6: cx = mx; cy = b.Y + b.Height; break;
        default: cx = b.X + b.Width; cy = b.Y + b.Height; break;
    }
}

CanvasHit HitCanvasTransform(const CastUiLayout& l, int x, int y) {
    CanvasHit r;
    (void)l;
    if (g_tabSel != 0 || g_srcMode != 3) return r;
    if (!g_showGuides || !g_lastDrawn) return r;
    const RectF& b = g_lastDrawBox;
    if (b.Width < 2.0f || b.Height < 2.0f) return r;
    int best = -1;
    float bestD = 1e9f;
    for (int i = 0; i < 8; ++i) {
        float hx = 0, hy = 0;
        CanvasHandlePos(b, i, hx, hy);
        const float d = std::max(std::fabs((float)x - hx), std::fabs((float)y - hy));
        if (d <= 9.0f && d < bestD) { bestD = d; best = i; }
    }
    if (best >= 0) { r.mode = 2; r.handle = best; return r; }
    if ((float)x >= b.X && (float)x <= b.X + b.Width && (float)y >= b.Y && (float)y <= b.Y + b.Height) r.mode = 1;
    return r;
}

void ApplyCanvasDrag(int mx, int my) {
    CanvasDragState& d = g_canvasDrag;
    if (d.mode == 0) return;
    const float unit = d.startUnit > 0.001f ? d.startUnit : 1.0f;
    const float stageCX = d.startStage.X + d.startStage.Width * 0.5f;
    const float stageCY = d.startStage.Y + d.startStage.Height * 0.5f;
    CastStyle ns = d.startStyle;
    if (d.mode == 1) {
        const float dx = (float)mx - d.startMouseX, dy = (float)my - d.startMouseY;
        ns.posX = std::max(-1200, std::min(1200, (int)std::lround((float)d.startStyle.posX + dx / unit)));
        ns.posY = std::max(-800, std::min(800, (int)std::lround((float)d.startStyle.posY + dy / unit)));
        SetSelectedStyle(ns);
        return;
    }
    const RectF b = d.startBox;
    if (b.Width < 2.0f || b.Height < 2.0f) return;
    const float x0 = b.X, y0 = b.Y, x1 = b.X + b.Width, y1 = b.Y + b.Height;
    const float cx0 = x0 + b.Width * 0.5f, cy0 = y0 + b.Height * 0.5f;
    const float px = (float)mx, py = (float)my;
    // 对角/对边锚点固定，按拖动距离计算缩放比例
    float ratio = 0.0f;
    float ax = cx0, ay = cy0;   // 锚点
    switch (d.handle) {
        case 0: ratio = std::max((x1 - px) / b.Width, (y1 - py) / b.Height); ax = x1; ay = y1; break;
        case 1: ratio = (y1 - py) / b.Height; ax = cx0; ay = y1; break;
        case 2: ratio = std::max((px - x0) / b.Width, (y1 - py) / b.Height); ax = x0; ay = y1; break;
        case 3: ratio = (x1 - px) / b.Width; ax = x1; ay = cy0; break;
        case 4: ratio = (px - x0) / b.Width; ax = x0; ay = cy0; break;
        case 5: ratio = std::max((x1 - px) / b.Width, (py - y0) / b.Height); ax = x1; ay = y0; break;
        case 6: ratio = (py - y0) / b.Height; ax = cx0; ay = y0; break;
        default: ratio = std::max((px - x0) / b.Width, (py - y0) / b.Height); ax = x0; ay = y0; break;
    }
    if (!(ratio > 0.01f)) ratio = 0.01f;
    int newScale = (int)std::lround((float)d.startStyle.scalePct * ratio);
    newScale = std::max(10, std::min(300, newScale));
    const float eff = (float)newScale / (float)std::max(1, d.startStyle.scalePct);
    const float nw = b.Width * eff, nh = b.Height * eff;
    float ncx = cx0, ncy = cy0;
    switch (d.handle) {
        case 0: ncx = ax - nw * 0.5f; ncy = ay - nh * 0.5f; break;
        case 1: ncx = cx0; ncy = ay - nh * 0.5f; break;
        case 2: ncx = ax + nw * 0.5f; ncy = ay - nh * 0.5f; break;
        case 3: ncx = ax - nw * 0.5f; ncy = cy0; break;
        case 4: ncx = ax + nw * 0.5f; ncy = cy0; break;
        case 5: ncx = ax - nw * 0.5f; ncy = ay + nh * 0.5f; break;
        case 6: ncx = cx0; ncy = ay + nh * 0.5f; break;
        default: ncx = ax + nw * 0.5f; ncy = ay + nh * 0.5f; break;
    }
    ns.scalePct = newScale;
    ns.posX = std::max(-1200, std::min(1200, (int)std::lround((ncx - stageCX) / unit)));
    ns.posY = std::max(-800, std::min(800, (int)std::lround((ncy - stageCY) / unit)));
    SetSelectedStyle(ns);
}

// ---------------- 底部预案槽：拖动素材换位 ----------------
void MoveCastSlot(int from, int to) {
    if (from == to || from < 0 || to < 0) return;
    const std::vector<int> rows = GetGroupRowSlots(g_presetGroup);
    if (from >= (int)rows.size() || to >= (int)rows.size()) return;
    if (g_presetGroup <= 0) {
        std::lock_guard<std::mutex> lk(g_castFileStore->mu);
        auto& files = g_castFileStore->files;
        if (from >= (int)files.size() || to >= (int)files.size()) return;
        uint64_t selId = 0;
        if (g_fileSel >= 0 && g_fileSel < (int)files.size()) selId = files[(size_t)g_fileSel].id;
        if (from < to) {
            for (int i = from; i < to; ++i) std::swap(files[(size_t)i], files[(size_t)i + 1]);
        } else {
            for (int i = from; i > to; --i) std::swap(files[(size_t)i], files[(size_t)i - 1]);
        }
        if (selId != 0) {
            for (int i = 0; i < (int)files.size(); ++i)
                if (files[(size_t)i].id == selId) { g_fileSel = i; break; }
        }
    } else {
        uint64_t idFrom = 0, idTo = 0;
        {
            std::lock_guard<std::mutex> lk(g_castFileStore->mu);
            const auto& files = g_castFileStore->files;
            if (rows[(size_t)from] >= 0 && rows[(size_t)from] < (int)files.size()) idFrom = files[(size_t)rows[(size_t)from]].id;
            if (rows[(size_t)to] >= 0 && rows[(size_t)to] < (int)files.size()) idTo = files[(size_t)rows[(size_t)to]].id;
        }
        auto& vec = g_groupSlots[g_presetGroup];
        auto itF = std::find(vec.begin(), vec.end(), idFrom);
        auto itT = std::find(vec.begin(), vec.end(), idTo);
        if (itF != vec.end() && itT != vec.end()) {
            if (itF < itT) std::rotate(itF, itF + 1, itT + 1);
            else std::rotate(itT, itF, itF + 1);
        }
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}
LRESULT CALLBACK CastProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    {
        LRESULT capOut = 0;
        if (components::CaptionShortcutProc(hw, msg, wp, lp, 7, capOut)) return capOut;
    }
    switch (msg) {
    case kMsgFilePrepDone:
        ClampFileSelectionAndPush();
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        std::vector<std::wstring> paths;
        if (hd) {
            const UINT n = DragQueryFileW(hd, 0xFFFFFFFFu, nullptr, 0);
            for (UINT i = 0; i < n; ++i) {
                const UINT len = DragQueryFileW(hd, i, nullptr, 0);
                if (len == 0) continue;
                std::wstring p((size_t)len + 1, L'\0');
                DragQueryFileW(hd, i, &p[0], len + 1);
                p.resize(len);
                DWORD attr = GetFileAttributesW(p.c_str());
                if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) continue;
                paths.push_back(std::move(p));
            }
            DragFinish(hd);
        }
        if (!paths.empty()) AddCastFiles(hw, paths);
        return 0;
    }
    case kMsgWiredStop:
        if (g_wiredOn) {
            StopWiredCast();
            g_wiredStatus = LStr(L"有线投屏已停止", L"Wired casting stopped");
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    case WM_CREATE: {
        g_hwnd = hw;
        g_uiVisible.store(true);
        InitCommonControls();
        DragAcceptFiles(hw, TRUE);
        ChangeWindowMessageFilterEx(hw, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
        CreateCastUi(hw);
        StartDiscoveryResponder();
        SetTimer(hw, 1, 180, nullptr);
        SetTimer(hw, 2, 33, nullptr);
        // 打开即开始监听：默认文件投屏，只显示拖入软件的文件；接收端可直接搜索并连接
        g_srcMode = 3;
        PushSourceToWorker();
        g_sendPort = kDefaultPort;
        g_localAddr = LocalIPv4() + L":" + std::to_wstring(g_sendPort);
        // 打开后保持待机：不自动开始监听/播出，等待用户手动点击「开始播出」时再启动
        g_sendUiOn.store(false);
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO* mmi = (MINMAXINFO*)lp;
        if (mmi && g_standalone) {
            mmi->ptMinTrackSize.x = 620;
            mmi->ptMinTrackSize.y = 520;
        }
        return 0;
    }
    case WM_SIZE:
        LayoutEditControls(hw);
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(hw, &ps);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const int W = std::max(1, (int)(cr.right - cr.left));
        const int H = std::max(1, (int)(cr.bottom - cr.top));
        PaintCastUi(dc, W, H);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        HWND ctl = (HWND)lp;
        if (g_editSearch && ctl == g_editSearch) {
            SetTextColor(dc, RGB(230, 232, 238));
            SetBkColor(dc, RGB(24, 25, 28));
            return (LRESULT)(g_uiDarkBrush ? g_uiDarkBrush : g_uiEditBrush);
        }
        SetTextColor(dc, RGB(38, 44, 78));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)g_uiEditBrush;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == 523 && code == EN_CHANGE) {
            wchar_t buf[256] = {};
            ReadSearchEditText(buf, 256);
            g_fileSearch = buf;
            g_fileScroll = 0;
            InvalidateRect(hw, nullptr, FALSE);
            return 0;
        }
        if (id == 521 || id == 522) {
            if (code == EN_SETFOCUS || code == EN_KILLFOCUS) InvalidateRect(hw, nullptr, FALSE);
            return 0;
        }
        return 0;
    }
    case WM_MOUSEMOVE: {
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        if (!g_trackingMouse) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hw, 0 };
            TrackMouseEvent(&tme);
            g_trackingMouse = true;
        }
        if (g_press >= 9001 && g_press <= 9009) {
            ApplyCanvasDrag(x, y);
            return 0;
        }
        if (g_press == 30 || g_press == 31 || g_press == 35 || g_press == 36 || g_press == 37 ||
            g_press == 49 || g_press == 50 || g_press == 51 || g_press == 52) {
            ApplyCastSliderFromX(hw, g_press, x);
            return 0;
        }
        if (g_press >= 610 && g_press < 628 && g_slotDragFrom >= 0) {
            g_slotDragX = x; g_slotDragY = y;
            if (!g_slotDragging &&
                (std::abs(x - g_slotDragStartX) > 5 || std::abs(y - g_slotDragStartY) > 5))
                g_slotDragging = true;
            if (g_slotDragging) {
                RECT cr = {};
                GetClientRect(hw, &cr);
                const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
                g_slotDragTarget = SlotAt(l, x, y);
                InvalidateRect(hw, nullptr, FALSE);
                return 0;
            }
        }
        UpdateMouseHover(hw, x, y);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_trackingMouse = false;
        g_hot = 0; g_winHover = -1; g_devHover = -1; g_monHover = -1; g_fileHover = -1;
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hw);
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
        const int key = CastHitKey(l, x, y, true);
        g_slotDragFrom = -1; g_slotDragTarget = -1; g_slotDragging = false;
        if (key > 0) {
            g_press = key;
            SetCapture(hw);
            if (key >= 610 && key < 628) {
                g_slotDragFrom = key - 610;
                g_slotDragStartX = x; g_slotDragStartY = y;
                g_slotDragX = x; g_slotDragY = y;
            }
            if (key == 30 || key == 31 || key == 35 || key == 36 || key == 37 ||
                key == 49 || key == 50 || key == 51 || key == 52)
                ApplyCastSliderFromX(hw, key, x);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 0 && g_srcMode == 3) {
            const CanvasHit hit = HitCanvasTransform(l, x, y);
            if (hit.mode != 0) {
                g_canvasDrag = CanvasDragState();
                g_canvasDrag.mode = hit.mode;
                g_canvasDrag.handle = hit.handle;
                g_canvasDrag.startMouseX = (float)x;
                g_canvasDrag.startMouseY = (float)y;
                g_canvasDrag.startStyle = SelectedCastStyle();
                g_canvasDrag.startBox = g_lastDrawBox;
                g_canvasDrag.startStage = g_lastStageRect;
                g_canvasDrag.startUnit = std::max(0.01f, std::min(g_lastStageRect.Width / (float)kFileCanvasW,
                                                                  g_lastStageRect.Height / (float)kFileCanvasH));
                g_press = 9001 + (hit.mode == 1 ? 8 : hit.handle);
                SetCapture(hw);
                InvalidateRect(hw, nullptr, FALSE);
            }
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_press) {
            ReleaseCapture();
            const int pressed = g_press;
            g_press = 0;
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
            if (pressed >= 9001 && pressed <= 9009) {
                g_canvasDrag = CanvasDragState();
                InvalidateRect(hw, nullptr, FALSE);
                return 0;
            }
            if (pressed >= 610 && pressed < 628 && g_slotDragFrom >= 0) {
                const int from = g_slotDragFrom;
                const bool wasDrag = g_slotDragging;
                g_slotDragFrom = -1; g_slotDragTarget = -1; g_slotDragging = false;
                if (wasDrag) {
                    RECT cr = {};
                    GetClientRect(hw, &cr);
                    const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
                    const int to = SlotAt(l, x, y);
                    const std::vector<int> rows = GetGroupRowSlots(g_presetGroup);
                    if (to >= 0 && to < (int)rows.size() && to != from) MoveCastSlot(from, to);
                    InvalidateRect(hw, nullptr, FALSE);
                    return 0;
                }
            }
            if (pressed == 30 || pressed == 31 || pressed == 35 || pressed == 36 || pressed == 37 ||
                pressed == 49 || pressed == 50 || pressed == 51 || pressed == 52) {
                ApplyCastSliderFromX(hw, pressed, x);
                InvalidateRect(hw, nullptr, FALSE);
                return 0;
            }
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            const int key = CastHitKey(l, x, y, true);
            if (key == pressed) ExecuteCastAction(hw, key);
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
        const int key = CastHitKey(l, x, y, true);
        if (g_tabSel == 1 && key >= 200) {
            const int r = key - 200;
            const int idx = g_devScroll + r;
            if (idx >= 0 && idx < (int)g_devs.size()) { SelectDevice(idx, true); HandleRecvConnect(hw); }
        } else if (g_tabSel == 0 && g_srcMode == 3 && CastFileCount() == 0 && g_libTab != 1 &&
                   FRHit(FileListRect(l), x, y)) {
            OpenAddFileDialog(hw);
        }
        return 0;
    }
    case WM_MOUSEWHEEL: {
        POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hw, &pt);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
        const int delta = GET_WHEEL_DELTA_WPARAM(wp);
        if (g_tabSel == 0 && g_srcMode == 1 && FRHit(WinListRect(l), pt.x, pt.y)) {
            g_winScroll += (delta > 0 ? -3 : 3);
            ClampWinScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 0 && g_srcMode == 3 && FRHit(FileListRect(l), pt.x, pt.y)) {
            g_fileScroll += (delta > 0 ? -2 : 2);
            ClampFileScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 1 && FRHit(DevListRect(l), pt.x, pt.y)) {
            g_devScroll += (delta > 0 ? -3 : 3);
            ClampDevScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 2 && FRHit(MonListRect(l), pt.x, pt.y)) {
            g_monScroll += (delta > 0 ? -2 : 2);
            ClampMonScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 2 && g_wiredMode == 1 && FRHit(WiredWinListRect(l), pt.x, pt.y)) {
            g_winScroll += (delta > 0 ? -3 : 3);
            ClampWiredWinScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SETCURSOR: {
        if (LOWORD(lp) == HTCLIENT) {
            POINT pt = {};
            GetCursorPos(&pt);
            ScreenToClient(hw, &pt);
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            bool hand = (CastHitKey(l, pt.x, pt.y, false) > 0);
            if (!hand && g_tabSel == 0 && g_srcMode == 3) {
                const CanvasHit ch = HitCanvasTransform(l, (int)pt.x, (int)pt.y);
                if (ch.mode != 0) {
                    LPCWSTR cur = IDC_SIZEALL;
                    if (ch.mode == 2) {
                        if (ch.handle == 0 || ch.handle == 7) cur = IDC_SIZENWSE;
                        else if (ch.handle == 2 || ch.handle == 5) cur = IDC_SIZENESW;
                        else if (ch.handle == 1 || ch.handle == 6) cur = IDC_SIZENS;
                        else cur = IDC_SIZEWE;
                    }
                    SetCursor(LoadCursorW(nullptr, cur));
                    return TRUE;
                }
            }
            if (!hand && g_tabSel == 0 && g_srcMode == 1 && FRHit(WinListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 0 && g_srcMode == 3 &&
                (g_libTab == 1 || CastFileCount() > 0) &&
                FRHit(FileListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 1 && FRHit(DevListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 2 && FRHit(MonListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 2 && g_wiredMode == 1 && FRHit(WiredWinListRect(l), pt.x, pt.y)) hand = true;
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    }
    case WM_TIMER:
        if (wp == 2) {
            if (g_tabSel == 0 && g_srcMode == 3) {
                LocalPreviewTick();
                if ((g_localPrev.video && g_localPrev.video->IsOpen()) || g_localPrev.winHwnd)
                    InvalidateRect(hw, nullptr, FALSE);
            } else if (g_localPrev.video || !g_localPrev.img.empty() || !g_localPrev.msg.empty() || g_localPrev.winHwnd) {
                LocalPreviewRelease();
            }
            return 0;
        }
        if (wp == 1) {
            PptFocusTick();
            CheckPptAutoReturnMain();
            bool dirty = false;
            if (g_editSearch) {
                wchar_t sbuf[256] = {};
                ReadSearchEditText(sbuf, 256);
                if (g_fileSearch != sbuf) { g_fileSearch = sbuf; g_fileScroll = 0; dirty = true; }
            }
            static std::wstring lastStatus;
            static bool lastConn = false;
            static DWORD lastFlash = 0;
            bool conn = false; int fps = 0;
            std::wstring st = GetSendStatus(conn, fps);
            if (st != lastStatus || conn != lastConn) {
                lastStatus = st; lastConn = conn; dirty = true;
            }
            if (g_sendUiOn.load() && !g_sendRun.load()) {
                if (g_sendThread.joinable()) g_sendThread.join();
                g_sendUiOn.store(false);
                dirty = true;
            }
            if (g_wiredOn && !g_wiredRun.load()) {
                if (g_wiredThread.joinable()) g_wiredThread.join();
                g_wiredOn = false;
                g_wiredStatus = LStr(L"有线投屏已停止", L"Wired casting stopped");
                dirty = true;
            }
            const DWORD now = GetTickCount();
            if (lastFlash && now >= lastFlash) { lastFlash = 0; dirty = true; }
            if (g_copyFlashUntil && now < g_copyFlashUntil) lastFlash = g_copyFlashUntil;
            else if (g_copyFlashUntil && now >= g_copyFlashUntil) { g_copyFlashUntil = 0; dirty = true; }
            if (g_recvFlashUntil && now >= g_recvFlashUntil) {
                g_recvFlashUntil = 0;
                g_recvStatus = DefaultRecvStatusText();
                dirty = true;
            }
            if (dirty) InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    case WM_KEYDOWN:
        if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) {
            if (wp == 'S') { SaveCastProject(hw); return 0; }
            if (wp == 'O') { OpenCastProject(hw); return 0; }
        }
        if (g_standalone && wp == VK_ESCAPE) { DestroyWindow(hw); return 0; }
        if (g_tabSel == 0 && g_srcMode == 3) {
            if (wp == VK_LEFT || wp == VK_PRIOR) { StepCastSlide(-1); return 0; }
            if (wp == VK_RIGHT || wp == VK_NEXT) { StepCastSlide(1); return 0; }
            if (wp == VK_DELETE) { if (CastFileCount() > 0) { RemoveSelectedFile(hw); return 0; } }
            if (wp == VK_SPACE) {
                if (CastFileCount() > 0) {
                    g_progPaused.store(!g_progPaused.load());
                    InvalidateRect(hw, nullptr, FALSE);
                }
                return 0;
            }
            if (wp >= '1' && wp <= '4') { SwitchPresetGroup(hw, (int)(wp - '1')); return 0; }
        }
        return 0;
    case WM_QUERYENDSESSION:
        g_skipRestartOnce = true;   // 系统关机/注销时不要拉起自己
        return TRUE;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        KillTimer(hw, 2);
        LocalPreviewRelease();
        DragAcceptFiles(hw, FALSE);
        g_uiVisible.store(false);
        if (g_press) { g_press = 0; ReleaseCapture(); }
        ExitAllNativePptShows();
        StopWiredCast();
        StopSending();
        StopDiscoveryResponder();
        if (g_uiEditBrush) { DeleteObject(g_uiEditBrush); g_uiEditBrush = nullptr; }
        if (g_uiDarkBrush) { DeleteObject(g_uiDarkBrush); g_uiDarkBrush = nullptr; }
        if (g_uiEditFont) { DeleteObject(g_uiEditFont); g_uiEditFont = nullptr; }
        g_editRecvIp = nullptr;
        g_editRecvPort = nullptr;
        g_editSearch = nullptr;
        if (g_hwnd == hw) g_hwnd = nullptr;
        if (g_standalone) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void EnsureCastClass() {
    static bool reg = false;
    if (reg) return;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = CastProc;
    wc.hInstance = hi;
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(9), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(9), IMAGE_ICON, 16, 16, LR_DEFAULTCOLOR);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kCastClass;
    RegisterClassExW(&wc);
    reg = true;
}

void CenterWindow(HWND hw, int w, int h) {
    RECT wa = {};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int x = wa.left + ((wa.right - wa.left) - w) / 2;
    const int y = wa.top + ((wa.bottom - wa.top) - h) / 2;
    SetWindowPos(hw, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
}

// ---------------------------------------------------------------- 接收端全屏窗口

const wchar_t* kViewerClass = L"WmCastViewer";
struct ViewerState {
    std::mutex mu;
    std::vector<BYTE> frame;
    int fw = 0, fh = 0;
    uint64_t frameSeq = 0;
    uint64_t stateSeq = 0;
    std::wstring status;
};
ViewerState g_viewState;
std::wstring g_viewIp;
int g_viewPort = kDefaultPort;
std::thread g_viewThread;
std::atomic<bool> g_viewRun{false};
HWND g_viewHwnd = nullptr;
uint64_t g_viewLastFrameSeq = 0;
uint64_t g_viewLastStateSeq = 0;
DWORD g_viewFirstFrameTick = 0;
HFONT g_viewFont = nullptr;

void SetViewStatus(const std::wstring& s) {
    std::lock_guard<std::mutex> lk(g_viewState.mu);
    if (g_viewState.status != s) {
        g_viewState.status = s;
        ++g_viewState.stateSeq;
    }
}

void ViewerWorker() {
    EnsureWinsock();
    EnsureGdiplus();
    SetViewStatus(Fmt(LStr(L"正在连接 %ls:%d …", L"Connecting to %ls:%d …"), g_viewIp.c_str(), g_viewPort));
    while (g_viewRun.load()) {
        std::wstring err;
        SOCKET s = ConnectToHost(g_viewIp, g_viewPort, g_viewRun, err);
        if (s == INVALID_SOCKET) {
            if (!g_viewRun.load()) break;
            SetViewStatus((err.empty() ? LStr(L"连接失败", L"Connection failed") : err) + LStr(L"，2 秒后重试…", L". Retrying in 2s…"));
            for (int i = 0; i < 20 && g_viewRun.load(); ++i) Sleep(100);
            continue;
        }
        ConfigureClientSocket(s);
        SetViewStatus(LStr(L"已连接，等待发送端画面…", L"Connected, waiting for frames…"));
        bool gotFrame = false;
        while (g_viewRun.load()) {
            FrameHeader hdr = {};
            if (!RecvExact(s, (char*)&hdr, sizeof(hdr), g_viewRun)) break;
            if (hdr.magic != kMagic || hdr.w == 0 || hdr.h == 0 || hdr.w > 8192 || hdr.h > 8192 ||
                hdr.size == 0 || hdr.size > 32u * 1024u * 1024u) break;
            std::vector<BYTE> jpg(hdr.size);
            if (!RecvExact(s, (char*)jpg.data(), jpg.size(), g_viewRun)) break;
            int dw = 0, dh = 0;
            std::vector<BYTE> bgra;
            if (!DecodeJpeg(jpg, dw, dh, bgra)) continue;
            {
                std::lock_guard<std::mutex> lk(g_viewState.mu);
                g_viewState.frame.swap(bgra);
                g_viewState.fw = dw;
                g_viewState.fh = dh;
                ++g_viewState.frameSeq;
            }
            if (!gotFrame) {
                gotFrame = true;
                SetViewStatus(LStr(L"正在接收投屏…", L"Receiving cast…"));
            }
        }
        closesocket(s);
        if (g_viewRun.load()) {
            SetViewStatus(LStr(L"连接已断开，2 秒后重连…", L"Connection lost. Reconnecting in 2s…"));
            for (int i = 0; i < 20 && g_viewRun.load(); ++i) Sleep(100);
        }
    }
}

void DrawViewer(HDC outDC, int cw, int ch) {
    HDC mem = CreateCompatibleDC(outDC);
    HBITMAP bmp = CreateCompatibleBitmap(outDC, std::max(1, cw), std::max(1, ch));
    HGDIOBJ old = SelectObject(mem, bmp);

    RECT full = {0, 0, cw, ch};
    HBRUSH black = CreateSolidBrush(RGB(0, 0, 0));
    FillRect(mem, &full, black);
    DeleteObject(black);

    bool haveFrame = false;
    int fw = 0, fh = 0;
    std::wstring status;
    DWORD firstTick = g_viewFirstFrameTick;
    {
        std::lock_guard<std::mutex> lk(g_viewState.mu);
        if (!g_viewState.frame.empty() && g_viewState.fw > 0 && g_viewState.fh > 0) {
            haveFrame = true;
            fw = g_viewState.fw;
            fh = g_viewState.fh;
            status = g_viewState.status;
            if (!firstTick) {
                firstTick = GetTickCount();
                g_viewFirstFrameTick = firstTick;
                if (firstTick == 0) firstTick = 1;
            }
            const double sx = (double)cw / fw;
            const double sy = (double)ch / fh;
            const double sc = std::min(sx, sy);
            const int dw = std::max(1, (int)(fw * sc + 0.5));
            const int dh = std::max(1, (int)(fh * sc + 0.5));
            const int dx = (cw - dw) / 2;
            const int dy = (ch - dh) / 2;
            BITMAPINFO bi = {};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = fw;
            bi.bmiHeader.biHeight = -fh;
            bi.bmiHeader.biPlanes = 1;
            bi.bmiHeader.biBitCount = 32;
            bi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(mem, HALFTONE);
            SetBrushOrgEx(mem, 0, 0, nullptr);
            StretchDIBits(mem, dx, dy, dw, dh, 0, 0, fw, fh,
                          g_viewState.frame.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        } else {
            status = g_viewState.status;
        }
    }

    if (!haveFrame) {
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, RGB(225, 228, 238));
        if (g_viewFont) {
            HGDIOBJ of = SelectObject(mem, g_viewFont);
            RECT tr = {60, 0, cw - 60, ch};
            DrawTextW(mem, status.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(mem, of);
        }
    } else if (firstTick && GetTickCount() - firstTick < 2600) {
        // 开头短暂提示退出方式，随后只显示投屏内容
        const wchar_t* hint = LStr(L"按 Esc 退出投屏", L"Press Esc to exit");
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, RGB(20, 20, 24));
        RECT tr = {0, ch - 66, cw, ch - 36};
        DrawTextW(mem, hint, -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(mem, RGB(255, 255, 255));
        RECT tr2 = {0, ch - 64, cw, ch - 38};
        DrawTextW(mem, hint, -1, &tr2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    BitBlt(outDC, 0, 0, cw, ch, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

LRESULT CALLBACK ViewerProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_viewHwnd = hw;
        g_viewFont = CreateFontW(-22, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                                 DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        SetTimer(hw, 1, 16, nullptr);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        HDC dc = BeginPaint(hw, &ps);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const int cw = std::max(1, (int)(cr.right - cr.left));
        const int ch = std::max(1, (int)(cr.bottom - cr.top));
        DrawViewer(dc, cw, ch);
        EndPaint(hw, &ps);
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            bool dirty = false;
            uint64_t fs = 0, ss = 0;
            {
                std::lock_guard<std::mutex> lk(g_viewState.mu);
                fs = g_viewState.frameSeq;
                ss = g_viewState.stateSeq;
            }
            if (fs != g_viewLastFrameSeq || ss != g_viewLastStateSeq) {
                g_viewLastFrameSeq = fs;
                g_viewLastStateSeq = ss;
                dirty = true;
            }
            if (dirty) InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        SetCursor(nullptr);
        return TRUE;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) { DestroyWindow(hw); return 0; }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        g_viewRun.store(false);
        if (g_viewThread.joinable()) g_viewThread.join();
        if (g_viewFont) { DeleteObject(g_viewFont); g_viewFont = nullptr; }
        g_viewHwnd = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

int RunViewer(const std::wstring& ip, int port) {
    g_viewIp = ip;
    g_viewPort = port;
    EnsureWinsock();
    EnsureGdiplus();
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ViewerProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = nullptr;
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = kViewerClass;
    RegisterClassExW(&wc);
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kViewerClass, L"3A播控台 · 接收端",
                              WS_POPUP | WS_VISIBLE, vx, vy, std::max(640, vw), std::max(480, vh),
                              nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!hw) return 1;
    ShowWindow(hw, SW_SHOW);
    SetWindowPos(hw, HWND_TOPMOST, vx, vy, std::max(640, vw), std::max(480, vh), SWP_SHOWWINDOW);
    BringWindowToTop(hw);
    SetForegroundWindow(hw);
    SetFocus(hw);
    g_viewRun.store(true);
    g_viewThread = std::thread(ViewerWorker);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    g_viewRun.store(false);
    if (g_viewThread.joinable()) g_viewThread.join();
    return 0;
}

bool ParseCastViewerArgs(std::wstring& ip, int& port) {
    const wchar_t* cl = GetCommandLineW();
    const wchar_t* p = wcsstr(cl, L"--cast-viewer");
    if (!p) return false;
    p += wcslen(L"--cast-viewer");
    auto nextTok = [&](std::wstring& out) -> bool {
        while (*p == L' ' || *p == L'\t') ++p;
        if (!*p) return false;
        if (*p == L'"') {
            ++p;
            const wchar_t* e = wcschr(p, L'"');
            if (!e) return false;
            out.assign(p, e - p);
            p = e + 1;
            return true;
        }
        const wchar_t* e = p;
        while (*e && *e != L' ' && *e != L'\t') ++e;
        out.assign(p, e - p);
        p = e;
        return true;
    };
    std::wstring sIp, sPort;
    if (!nextTok(sIp)) return false;
    if (!nextTok(sPort)) sPort = L"45990";
    const int pnum = ParsePort(sPort, 0);
    if (sIp.empty() || pnum <= 0) return false;
    ip = sIp;
    port = pnum;
    return true;
}

} // namespace

// ---------------------------------------------------------------- 对外接口

void ShowEmbedded(HWND owner, const RECT& screenRect) {
    EnsureCastClass();
    const int w = std::max(240, (int)(screenRect.right - screenRect.left));
    const int h = std::max(160, (int)(screenRect.bottom - screenRect.top));
    if (!g_hwnd || !IsWindow(g_hwnd)) {
        g_standalone = false;
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, kCastClass, L"3A播控台",
                                  WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                                  screenRect.left, screenRect.top, w, h, owner, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
        if (!hw) return;
        g_hwnd = hw;
    } else {
        g_standalone = false;
        SetWindowLongPtrW(g_hwnd, GWLP_HWNDPARENT, (LONG_PTR)owner);
        SetWindowPos(g_hwnd, HWND_TOP, screenRect.left, screenRect.top, w, h,
                     SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
    }
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, 18, 18);
    SetWindowRgn(g_hwnd, rgn, TRUE);
    ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
    g_uiVisible.store(true);
    InvalidateRect(g_hwnd, nullptr, FALSE);
    // 打开播控台后保持待机（不自动开始播出），需用户手动点击「开始播出」
    g_srcMode = 3;
    PushSourceToWorker();
}

void HideEmbedded() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    if (g_standalone) return;
    g_uiVisible.store(false);
    if (g_sendUiOn.load()) StopSending();
    ShowWindow(g_hwnd, SW_HIDE);
}

int RunStandalone() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    EnsureCastClass();
    g_standalone = true;
    g_skipRestartOnce = true;
    g_autoRestart = false;   // 关闭播控台即彻底退出，不再自动重启
    const int W = 1280, H = 820;
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW, kCastClass, L"3A播控台",
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, W, H, nullptr, nullptr,
                              GetModuleHandleW(nullptr), nullptr);
    if (!hw) return 1;
    RECT r = {};
    GetWindowRect(hw, &r);
    CenterWindow(hw, r.right - r.left, r.bottom - r.top);
    ShowWindow(hw, SW_SHOW);
    UpdateWindow(hw);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

int RunViewerFromCommandLine() {
    std::wstring ip;
    int port = kDefaultPort;
    if (!ParseCastViewerArgs(ip, port)) return 1;
    return RunViewer(ip, port);
}

} // namespace casting
