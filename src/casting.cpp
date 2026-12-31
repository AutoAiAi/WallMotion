// casting.cpp —— 3A投屏：局域网实时投屏
// 发送端可选「整个屏幕 / 指定窗口（只投窗口内容）/ 自定义区域」，通过 TCP 发送 JPEG 帧；
// 接收端使用独立全屏窗口，只显示收到的投屏内容（黑底等比缩放），不显示发送端桌面、任务栏或控制界面，Esc 退出。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <windowsx.h>
#include <shlobj.h>
#include <shellapi.h>
#include <iphlpapi.h>
#include <objbase.h>
#include <gdiplus.h>

#include "casting.h"
#include "config.h"

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
#endif
#ifndef IF_TYPE_SOFTWARE_LOOPBACK
#define IF_TYPE_SOFTWARE_LOOPBACK 24
#endif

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

std::wstring LocalIPv4() {
    std::wstring fallback;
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
            for (IP_ADAPTER_UNICAST_ADDRESS* u = a->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                const sockaddr_in* sin = (const sockaddr_in*)u->Address.lpSockaddr;
                std::wstring ip = addrToW(sin->sin_addr);
                if (ip.empty() || ip.rfind(L"127.", 0) == 0 || ip.rfind(L"169.254.", 0) == 0) continue;
                if (ip.rfind(L"192.168.", 0) == 0 || ip.rfind(L"10.", 0) == 0 ||
                    ip.rfind(L"172.", 0) == 0) return ip;
                if (fallback.empty()) fallback = ip;
            }
        }
    }
    if (!fallback.empty()) return fallback;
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
int g_sendPort = kDefaultPort;
int g_sendSource = 0;
HWND g_sendHwnd = nullptr;
RECT g_sendRegion = {};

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
        return;
    }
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
        while (g_sendRun.load()) {
            DWORD t0 = GetTickCount();
            CapturedFrame f;
            std::wstring note;
            if (!GrabSource(g_sendSource, g_sendHwnd, g_sendRegion, f, note)) {
                if (!note.empty()) SetSendStatus(note, true, 0);
                Sleep(120);
                continue;
            }
            int ow = 0, oh = 0;
            std::vector<BYTE> jpg;
            if (!EncodeJpegScaled(f, 68, ow, oh, jpg)) {
                Sleep(25);
                continue;
            }
            FrameHeader hdr = {kMagic, (uint32_t)ow, (uint32_t)oh, (uint32_t)jpg.size()};
            if (!SendAll(c, (const char*)&hdr, sizeof(hdr), g_sendRun) ||
                !SendAll(c, (const char*)jpg.data(), jpg.size(), g_sendRun)) {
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

// ---------------------------------------------------------------- 控制窗口 UI

const wchar_t* kCastClass = L"WmCastWnd";
HWND g_hwnd = nullptr;
bool g_standalone = false;
HFONT g_font = nullptr;
HWND g_tab = nullptr;
int g_tabSel = 0;

HWND g_radWhole = nullptr, g_radWin = nullptr, g_radRegion = nullptr;
HWND g_listWins = nullptr, g_btnRefresh = nullptr, g_btnRegion = nullptr;
HWND g_lblRegion = nullptr, g_lblAddr = nullptr, g_btnCopy = nullptr;
HWND g_editSendPort = nullptr, g_lblSendPort = nullptr, g_lblSource = nullptr;
HWND g_lblSendStatus = nullptr, g_btnSend = nullptr;
HWND g_lblRecvInstr = nullptr, g_lblRecvIp = nullptr, g_editRecvIp = nullptr;
HWND g_lblRecvPort = nullptr, g_editRecvPort = nullptr, g_btnRecv = nullptr, g_lblRecvStatus = nullptr;

HWND g_sendCtrls[16] = {};
int g_sendCtrlN = 0;
HWND g_recvCtrls[16] = {};
int g_recvCtrlN = 0;

std::wstring g_localAddr;
bool g_sendUiOn = false;
RECT g_region = {};
bool g_regionSet = false;

void AddCtrl(HWND* arr, int& n, HWND h) {
    if (h && n < 16) arr[n++] = h;
}

HWND MakeCtrl(const wchar_t* cls, const wchar_t* text, DWORD style, DWORD exStyle, int id, HWND parent) {
    return CreateWindowExW(exStyle, cls, text, WS_CHILD | style, 0, 0, 10, 10, parent,
                           (HMENU)(INT_PTR)id, GetModuleHandleW(nullptr), nullptr);
}

void RefreshWindowList() {
    if (!g_listWins) return;
    HWND prev = g_sendHwnd;
    g_wins.clear();
    EnumWindows(EnumCandidates, 0);
    SendMessageW(g_listWins, LB_RESETCONTENT, 0, 0);
    int cur = -1;
    if (g_wins.empty()) {
        SendMessageW(g_listWins, LB_ADDSTRING, 0, (LPARAM)LStr(L"（未找到可投屏的窗口，请先打开窗口后点刷新）",
                                                               L"(No capturable window found. Open one and refresh)"));
        SendMessageW(g_listWins, LB_SETITEMDATA, 0, (LPARAM)-1);
        g_sendHwnd = nullptr;
        return;
    }
    for (size_t i = 0; i < g_wins.size(); ++i) {
        const WinEnt& e = g_wins[i];
        RECT r = {};
        GetWindowRect(e.hwnd, &r);
        std::wstring s = Fmt(L"%ls  (%dx%d)", e.title.c_str(), (int)(r.right - r.left), (int)(r.bottom - r.top));
        int idx = (int)SendMessageW(g_listWins, LB_ADDSTRING, 0, (LPARAM)s.c_str());
        if (idx >= 0) SendMessageW(g_listWins, LB_SETITEMDATA, idx, (LPARAM)i);
        if (prev && e.hwnd == prev) cur = (int)i;
    }
    if (cur < 0) cur = 0;
    SendMessageW(g_listWins, LB_SETCURSEL, cur, 0);
    g_sendHwnd = g_wins[cur].hwnd;
}

void UpdateRegionLabel() {
    if (!g_lblRegion) return;
    if (g_regionSet) {
        int w = g_region.right - g_region.left, h = g_region.bottom - g_region.top;
        SetWindowTextW(g_lblRegion, Fmt(LStr(L"区域：(%d, %d)  %d × %d", L"Region: (%d, %d)  %d × %d"),
                                        g_region.left, g_region.top, w, h).c_str());
    } else {
        SetWindowTextW(g_lblRegion, LStr(L"区域：尚未选择（点击右侧按钮框选）", L"Region: not selected yet"));
    }
}

void UpdateSendControlsEnabled() {
    const bool winSrc = (SendMessageW(g_radWin, BM_GETCHECK, 0, 0) == BST_CHECKED);
    if (g_listWins) EnableWindow(g_listWins, winSrc);
    if (g_btnRefresh) EnableWindow(g_btnRefresh, winSrc);
}

void SetSendButton(bool on) {
    g_sendUiOn = on;
    if (g_btnSend) SetWindowTextW(g_btnSend, on ? LStr(L"停止投屏", L"Stop Casting") : LStr(L"开始投屏", L"Start Casting"));
}

void UpdateSendStatusLabel() {
    if (!g_lblSendStatus) return;
    bool conn = false;
    int fps = 0;
    std::wstring st = GetSendStatus(conn, fps);
    SetWindowTextW(g_lblSendStatus, st.c_str());
}

void LayoutControls(HWND hw) {
    RECT cr = {};
    GetClientRect(hw, &cr);
    const int W = std::max(520, (int)cr.right);
    const int H = std::max(400, (int)cr.bottom);
    const int margin = 12;
    if (g_tab) MoveWindow(g_tab, margin, margin, W - margin * 2, H - margin * 2, TRUE);
    if (!g_tab) return;
    RECT disp = {0, 0, W - margin * 2, H - margin * 2};
    TabCtrl_AdjustRect(g_tab, FALSE, &disp);
    const int px = margin + disp.left;
    const int py = margin + disp.top;
    const int pw = std::max(300, (int)(disp.right - disp.left));
    const int ph = std::max(260, (int)(disp.bottom - disp.top));
    const int x = px + 14;
    const int w = pw - 28;

    // 发送页
    MoveWindow(g_lblSource, x, py + 8, w, 22, TRUE);
    const int ry = py + 34;
    MoveWindow(g_radWhole, x, ry, 170, 24, TRUE);
    MoveWindow(g_radWin, x + 176, ry, 180, 24, TRUE);
    MoveWindow(g_radRegion, x + 362, ry, 220, 24, TRUE);
    const int ly = ry + 30;
    const int listH = 108;
    MoveWindow(g_listWins, x, ly, w - 146, listH, TRUE);
    MoveWindow(g_btnRefresh, x + w - 136, ly, 136, 30, TRUE);
    const int rgy = ly + listH + 8;
    MoveWindow(g_lblRegion, x, rgy + 4, w - 146, 22, TRUE);
    MoveWindow(g_btnRegion, x + w - 136, rgy, 136, 30, TRUE);
    const int ay = rgy + 38;
    MoveWindow(g_lblAddr, x, ay, w - 112, 24, TRUE);
    MoveWindow(g_btnCopy, x + w - 104, ay - 2, 104, 28, TRUE);
    const int portY = ay + 32;
    MoveWindow(g_lblSendPort, x, portY + 3, 54, 20, TRUE);
    MoveWindow(g_editSendPort, x + 58, portY, 86, 24, TRUE);
    MoveWindow(g_lblSendStatus, x, portY + 36, w, 40, TRUE);
    MoveWindow(g_btnSend, px + (pw - 180) / 2, py + ph - 48, 180, 38, TRUE);

    // 接收页
    MoveWindow(g_lblRecvInstr, x, py + 10, w, 44, TRUE);
    const int iy = py + 66;
    MoveWindow(g_lblRecvIp, x, iy + 4, 110, 22, TRUE);
    MoveWindow(g_editRecvIp, x + 112, iy, 220, 26, TRUE);
    const int rpy = iy + 42;
    MoveWindow(g_lblRecvPort, x, rpy + 4, 110, 22, TRUE);
    MoveWindow(g_editRecvPort, x + 112, rpy, 100, 26, TRUE);
    MoveWindow(g_btnRecv, x, rpy + 48, 190, 40, TRUE);
    MoveWindow(g_lblRecvStatus, x, rpy + 104, w, 60, TRUE);
}

void ShowTabControls(int sel) {
    g_tabSel = sel;
    for (int i = 0; i < g_sendCtrlN; ++i) if (g_sendCtrls[i]) ShowWindow(g_sendCtrls[i], sel == 0 ? SW_SHOW : SW_HIDE);
    for (int i = 0; i < g_recvCtrlN; ++i) if (g_recvCtrls[i]) ShowWindow(g_recvCtrls[i], sel == 1 ? SW_SHOW : SW_HIDE);
    if (g_hwnd) LayoutControls(g_hwnd);
}

void CreateControls(HWND hw) {
    HINSTANCE hi = GetModuleHandleW(nullptr);
    g_font = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                         OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                         DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_tab = CreateWindowExW(0, WC_TABCONTROLW, L"", WS_CHILD | WS_VISIBLE | TCS_TABS,
                            12, 12, 700, 500, hw, (HMENU)500, hi, nullptr);
    TCITEMW ti = {};
    ti.mask = TCIF_TEXT;
    ti.pszText = const_cast<wchar_t*>(LStr(L"发送投屏", L"Share Screen"));
    TabCtrl_InsertItem(g_tab, 0, &ti);
    ti.pszText = const_cast<wchar_t*>(LStr(L"接收投屏", L"Receive Cast"));
    TabCtrl_InsertItem(g_tab, 1, &ti);

    g_lblSource = MakeCtrl(L"STATIC", LStr(L"投屏内容（接收端只显示这里选中的内容）",
                                           L"What to cast (the receiver shows only this content)"),
                           SS_LEFT, 0, 0, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_lblSource);
    g_radWhole = MakeCtrl(L"BUTTON", LStr(L"整个主屏幕", L"Entire primary screen"),
                          BS_AUTORADIOBUTTON | WS_GROUP | WS_TABSTOP, 0, 501, hw);
    g_radWin = MakeCtrl(L"BUTTON", LStr(L"指定窗口内容", L"Window content"),
                        BS_AUTORADIOBUTTON, 0, 502, hw);
    g_radRegion = MakeCtrl(L"BUTTON", LStr(L"自定义区域", L"Custom region"),
                           BS_AUTORADIOBUTTON, 0, 503, hw);
    SendMessageW(g_radWhole, BM_SETCHECK, BST_CHECKED, 0);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_radWhole);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_radWin);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_radRegion);

    g_listWins = MakeCtrl(L"LISTBOX", L"", WS_VSCROLL | WS_BORDER | LBS_NOINTEGRALHEIGHT | LBS_NOTIFY | WS_TABSTOP,
                          WS_EX_CLIENTEDGE, 504, hw);
    g_btnRefresh = MakeCtrl(L"BUTTON", LStr(L"刷新窗口列表", L"Refresh windows"), BS_PUSHBUTTON | WS_TABSTOP, 0, 505, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_listWins);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_btnRefresh);
    g_lblRegion = MakeCtrl(L"STATIC", L"", SS_LEFT, 0, 0, hw);
    g_btnRegion = MakeCtrl(L"BUTTON", LStr(L"框选区域…", L"Select region…"), BS_PUSHBUTTON | WS_TABSTOP, 0, 506, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_lblRegion);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_btnRegion);

    g_lblAddr = MakeCtrl(L"STATIC", L"", SS_LEFT, 0, 0, hw);
    g_btnCopy = MakeCtrl(L"BUTTON", LStr(L"复制地址", L"Copy address"), BS_PUSHBUTTON | WS_TABSTOP, 0, 507, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_lblAddr);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_btnCopy);
    g_lblSendPort = MakeCtrl(L"STATIC", LStr(L"端口", L"Port"), SS_LEFT, 0, 0, hw);
    g_editSendPort = MakeCtrl(L"EDIT", L"45990", WS_BORDER | ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP,
                              WS_EX_CLIENTEDGE, 508, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_lblSendPort);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_editSendPort);
    g_lblSendStatus = MakeCtrl(L"STATIC", L"", SS_LEFT, 0, 0, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_lblSendStatus);
    g_btnSend = MakeCtrl(L"BUTTON", LStr(L"开始投屏", L"Start Casting"), BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 509, hw);
    AddCtrl(g_sendCtrls, g_sendCtrlN, g_btnSend);

    // 接收页
    g_lblRecvInstr = MakeCtrl(L"STATIC",
        LStr(L"在另一台电脑上打开 3A投屏 → 发送投屏，把这里显示的地址和端口填到下面。\n连接后本机全屏只显示对方投出来的内容，按 Esc 退出。",
             L"On the sending PC open 3A Screen Cast → Share Screen, then enter its address and port below.\nAfter connecting, this PC shows only the cast content full screen. Press Esc to exit."),
        SS_LEFT, 0, 0, hw);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_lblRecvInstr);
    g_lblRecvIp = MakeCtrl(L"STATIC", LStr(L"发送端 IP", L"Sender IP"), SS_LEFT, 0, 0, hw);
    g_editRecvIp = MakeCtrl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, WS_EX_CLIENTEDGE, 521, hw);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_lblRecvIp);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_editRecvIp);
    g_lblRecvPort = MakeCtrl(L"STATIC", LStr(L"端口", L"Port"), SS_LEFT, 0, 0, hw);
    g_editRecvPort = MakeCtrl(L"EDIT", L"45990", WS_BORDER | ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP, WS_EX_CLIENTEDGE, 522, hw);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_lblRecvPort);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_editRecvPort);
    g_btnRecv = MakeCtrl(L"BUTTON", LStr(L"开始接收", L"Start Receiving"), BS_DEFPUSHBUTTON | WS_TABSTOP, 0, 523, hw);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_btnRecv);
    g_lblRecvStatus = MakeCtrl(L"STATIC", LStr(L"连接后将全屏显示对方投屏内容，不显示本机桌面及其他窗口。",
                                               L"The cast content will be shown full screen only, with no local desktop or other windows."),
                               SS_LEFT, 0, 0, hw);
    AddCtrl(g_recvCtrls, g_recvCtrlN, g_lblRecvStatus);

    // 字体 + tab 顺序
    for (HWND c = GetWindow(hw, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        SendMessageW(c, WM_SETFONT, (WPARAM)g_font, FALSE);
    }
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(kDefaultPort);
    SetWindowTextW(g_lblAddr, Fmt(LStr(L"本机投屏地址：%ls", L"Local cast address: %ls"), g_localAddr.c_str()).c_str());
    UpdateRegionLabel();
    RefreshWindowList();
    UpdateSendControlsEnabled();
    ShowTabControls(0);

    // 读取上次接收设置
    const std::wstring ini = UserCfgFile(L"cast.ini");
    wchar_t ip[128] = {};
    wchar_t port[32] = {};
    GetPrivateProfileStringW(L"cast", L"ip", L"", ip, 128, ini.c_str());
    GetPrivateProfileStringW(L"cast", L"port", L"45990", port, 32, ini.c_str());
    if (ip[0]) SetWindowTextW(g_editRecvIp, ip);
    if (port[0]) SetWindowTextW(g_editRecvPort, port);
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

void HandleSendStartStop(HWND hw) {
    if (g_sendUiOn) {
        SetSendButton(false);
        StopSendThread();
        UpdateSendStatusLabel();
        return;
    }
    const int port = ParsePort(GetEditText(g_editSendPort), 0);
    if (port <= 0) {
        SetWindowTextW(g_lblSendStatus, LStr(L"请输入有效端口（1–65535）", L"Enter a valid port (1–65535)"));
        return;
    }
    if (SendMessageW(g_radWin, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        g_sendSource = 1;
        if (!g_sendHwnd || !IsWindow(g_sendHwnd)) {
            SetWindowTextW(g_lblSendStatus, LStr(L"请先从列表中选择要投屏的窗口", L"Select a window from the list first"));
            return;
        }
    } else if (SendMessageW(g_radRegion, BM_GETCHECK, 0, 0) == BST_CHECKED) {
        g_sendSource = 2;
        if (!g_regionSet) {
            SetWindowTextW(g_lblSendStatus, LStr(L"请先点击「框选区域…」选择要投屏的区域", L"Select a capture region first"));
            return;
        }
        g_sendRegion = g_region;
    } else {
        g_sendSource = 0;
    }
    g_sendPort = port;
    // 本机地址跟随实际监听端口更新
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(port);
    SetWindowTextW(g_lblAddr, Fmt(LStr(L"本机投屏地址：%ls", L"Local cast address: %ls"), g_localAddr.c_str()).c_str());
    StartSendThread();
    SetSendButton(true);
    Sleep(60);
    UpdateSendStatusLabel();
}

void HandleRecvStart(HWND hw) {
    std::wstring ip = GetEditText(g_editRecvIp);
    if (ip.empty()) {
        SetWindowTextW(g_lblRecvStatus, LStr(L"请输入发送端电脑上显示的 IP 地址", L"Enter the sender IP address shown on the sending PC"));
        return;
    }
    const int port = ParsePort(GetEditText(g_editRecvPort), 0);
    if (port <= 0) {
        SetWindowTextW(g_lblRecvStatus, LStr(L"请输入有效端口（1–65535）", L"Enter a valid port (1–65535)"));
        return;
    }
    SaveRecvSettings(ip, port);
    if (LaunchViewer(ip, port)) {
        SetWindowTextW(g_lblRecvStatus, Fmt(LStr(L"已打开接收窗口：%ls:%d\n接收窗口会全屏只显示投屏内容，按 Esc 退出。",
                                                 L"Receiver window opened: %ls:%d\nIt shows only the cast content full screen. Press Esc to exit."),
                                              ip.c_str(), port).c_str());
    } else {
        SetWindowTextW(g_lblRecvStatus, LStr(L"打开接收窗口失败", L"Failed to open receiver window"));
    }
}

LRESULT CALLBACK CastProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE:
        g_hwnd = hw;
        InitCommonControls();
        CreateControls(hw);
        SetTimer(hw, 1, 150, nullptr);
        return 0;
    case WM_SIZE:
        LayoutControls(hw);
        return 0;
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)wp;
        SetBkMode(dc, TRANSPARENT);
        return (LRESULT)GetSysColorBrush(COLOR_BTNFACE);
    }
    case WM_NOTIFY: {
        NMHDR* nh = (NMHDR*)lp;
        if (nh && nh->hwndFrom == g_tab && nh->code == TCN_SELCHANGE) {
            ShowTabControls(TabCtrl_GetCurSel(g_tab));
        }
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
        if (id == 501 || id == 502 || id == 503) {
            UpdateSendControlsEnabled();
            return 0;
        }
        if (id == 504 && code == LBN_SELCHANGE) {
            int cur = (int)SendMessageW(g_listWins, LB_GETCURSEL, 0, 0);
            int data = (int)SendMessageW(g_listWins, LB_GETITEMDATA, cur, 0);
            if (data >= 0 && data < (int)g_wins.size()) g_sendHwnd = g_wins[data].hwnd;
            return 0;
        }
        if (id == 505) { RefreshWindowList(); return 0; }
        if (id == 506) {
            if (PickScreenRegion(hw)) {
                g_region = g_pickRect;
                g_sendRegion = g_pickRect;
                // 选区相对主屏幕左上角（overlay 坐标即主屏幕坐标）
                g_regionSet = true;
                SendMessageW(g_radRegion, BM_SETCHECK, BST_CHECKED, 0);
                UpdateSendControlsEnabled();
                UpdateRegionLabel();
            }
            return 0;
        }
        if (id == 507) {
            CopyTextToClipboard(hw, g_localAddr);
            return 0;
        }
        if (id == 509) { HandleSendStartStop(hw); return 0; }
        if (id == 523) { HandleRecvStart(hw); return 0; }
        return 0;
    }
    case WM_TIMER:
        if (wp == 1) {
            if (g_sendUiOn) {
                UpdateSendStatusLabel();
                if (!g_sendRun.load()) {
                    if (g_sendThread.joinable()) g_sendThread.join();
                    SetSendButton(false);
                    UpdateSendStatusLabel();
                }
            }
        }
        return 0;
    case WM_KEYDOWN:
        if (g_standalone && wp == VK_ESCAPE) { DestroyWindow(hw); return 0; }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        StopSendThread();
        if (g_font) { DeleteObject(g_font); g_font = nullptr; }
        if (g_hwnd == hw) g_hwnd = nullptr;
        if (g_standalone) PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}

void EnsureCastClass() {
    static bool reg = false;
    if (reg) return;
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = CastProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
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
    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kViewerClass, L"3A投屏 · 接收端",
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
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, kCastClass, L"3A投屏",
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
}

void HideEmbedded() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    if (g_standalone) return;
    if (g_sendUiOn) {
        SetSendButton(false);
        StopSendThread();
        UpdateSendStatusLabel();
    }
    ShowWindow(g_hwnd, SW_HIDE);
}

int RunStandalone() {
    EnsureCastClass();
    g_standalone = true;
    const int W = 780, H = 600;
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW, kCastClass, L"3A投屏",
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
