// casting.cpp —— 3A屏幕投屏：局域网实时投屏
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
#include "components.h"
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
        while (g_sendRun.load()) {
            DWORD t0 = GetTickCount();
            CapturedFrame f;
            std::wstring note;
            int srcType = 0;
            HWND srcHw = nullptr;
            RECT srcRc = {};
            {
                std::lock_guard<std::mutex> lk(g_srcMu);
                srcType = g_sendSource;
                srcHw = g_sendHwnd;
                srcRc = g_sendRegion;
            }
            if (!GrabSource(srcType, srcHw, srcRc, f, note)) {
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
    if (!GetComputerNameW(buf, &n)) return L"3A屏幕投屏发送端";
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
HWND g_hwnd = nullptr;
bool g_standalone = false;
HFONT g_uiEditFont = nullptr;
HBRUSH g_uiEditBrush = nullptr;
HWND g_editRecvIp = nullptr;
HWND g_editRecvPort = nullptr;

int g_tabSel = 0;           // 0 发送 / 1 接收
int g_srcMode = 0;          // 0 整屏 / 1 窗口 / 2 区域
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
std::atomic<bool> g_sendUiOn{false};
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

namespace Gp = Gdiplus;
typedef Gp::RectF RectF;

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
    const float gap = 12.0f;
    const float total = l.W - l.pad * 2.0f;
    const float cw = (total - gap * 2.0f) / 3.0f;
    return RectF(l.pad + i * (cw + gap), 112.0f, cw, 78.0f);
}

RectF SendPanelRect(const CastUiLayout& l) {
    return RectF(l.pad, 202.0f, l.W - l.pad * 2.0f, l.H - 202.0f - 88.0f);
}

RectF SendBtnRect(const CastUiLayout& l) {
    return RectF(l.W - l.pad - 172.0f, l.H - 68.0f, 172.0f, 44.0f);
}

RectF ConnCardRect(const CastUiLayout& l) {
    const RectF b = SendBtnRect(l);
    return RectF(l.pad, l.H - 76.0f, b.X - 12.0f - l.pad, 56.0f);
}

RectF CopyBtnRect(const CastUiLayout& l) {
    const RectF c = ConnCardRect(l);
    return RectF(c.X + c.Width - 76.0f, c.Y + 12.0f, 64.0f, 32.0f);
}

RectF RefreshBtnRect(const CastUiLayout& l) {
    const RectF p = SendPanelRect(l);
    return RectF(p.X + p.Width - 112.0f, p.Y + 10.0f, 98.0f, 30.0f);
}

RectF WinListRect(const CastUiLayout& l) {
    const RectF p = SendPanelRect(l);
    return RectF(p.X + 12.0f, p.Y + 46.0f, p.Width - 24.0f, p.Height - 46.0f - 44.0f);
}

RectF RegionPickBtnRect(const CastUiLayout& l) {
    const RectF p = SendPanelRect(l);
    return RectF(p.X + p.Width * 0.5f - 72.0f, p.Y + p.Height - 44.0f - 56.0f, 144.0f, 36.0f);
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

void ClampWiredWinScroll(const CastUiLayout& l) {
    const int vis = WiredWinVisibleRows(l);
    const int maxSc = std::max(0, (int)g_wins.size() - vis);
    if (g_winScroll > maxSc) g_winScroll = maxSc;
    if (g_winScroll < 0) g_winScroll = 0;
}

// 命中编码：1..3 顶部页签 / 10..12 内容模式 / 20 刷新窗口 / 21 框选区域 / 22 复制地址 /
//           23 开始-停止投屏 / 30 搜索设备 / 31 连接并投屏 / 40 刷新显示器 / 41 开始-停止有线投屏 /
//           42 扩展显示 / 43..45 有线内容模式 / 46 刷新窗口 / 47 框选区域 /
//           100+r 窗口行 / 200+r 设备行 / 300+r 显示器行 / 500+r 有线窗口行
int CastHitKey(const CastUiLayout& l, int x, int y, bool withRows) {
    for (int i = 0; i < 3; ++i) if (FRHit(TabRect(i, l), x, y)) return 1 + i;
    if (g_tabSel == 0) {
        for (int i = 0; i < 3; ++i) if (FRHit(ModeRect(i, l), x, y)) return 10 + i;
        if (FRHit(SendBtnRect(l), x, y)) return 23;
        if (FRHit(CopyBtnRect(l), x, y)) return 22;
        if (g_srcMode == 1) {
            if (FRHit(RefreshBtnRect(l), x, y)) return 20;
            if (withRows) {
                const RectF lr = WinListRect(l);
                if (FRHit(lr, x, y)) {
                    const int r = (int)((y - lr.Y - 2.0f) / 40.0f);
                    const int idx = g_winScroll + r;
                    if (r >= 0 && y >= lr.Y + 2.0f && r < WinListVisibleRows(l) && idx >= 0 && idx < (int)g_wins.size()) return 100 + r;
                }
            }
        } else if (g_srcMode == 2) {
            if (FRHit(RegionPickBtnRect(l), x, y)) return 21;
        }
    } else if (g_tabSel == 1) {
        if (FRHit(SearchBtnRect(l), x, y)) return 30;
        if (FRHit(RecvConnectBtnRect(l), x, y)) return 31;
        if (withRows) {
            const RectF dr = DevListRect(l);
            if (FRHit(dr, x, y)) {
                const int r = (int)((y - dr.Y - 2.0f) / 52.0f);
                const int idx = g_devScroll + r;
                if (r >= 0 && y >= dr.Y + 2.0f && r < DevListVisibleRows(l) && idx >= 0 && idx < (int)g_devs.size()) return 200 + r;
            }
        }
    } else {
        if (FRHit(WiredRefreshBtnRect(l), x, y)) return 40;
        if (FRHit(WiredExtendBtnRect(l), x, y)) return 42;
        if (FRHit(WiredStartBtnRect(l), x, y)) return 41;
        for (int i = 0; i < 3; ++i) if (FRHit(WiredModeRect(i, l), x, y)) return 43 + i;
        if (g_srcMode == 1) {
            if (FRHit(WiredWinRefreshRect(l), x, y)) return 46;
        } else if (g_srcMode == 2) {
            if (FRHit(WiredRegionPickBtnRect(l), x, y)) return 47;
        }
        if (withRows) {
            const RectF ml = MonListRect(l);
            if (FRHit(ml, x, y)) {
                const int r = (int)((y - ml.Y - 2.0f) / 46.0f);
                const int idx = g_monScroll + r;
                if (r >= 0 && y >= ml.Y + 2.0f && r < MonListVisibleRows(l) && idx >= 0 && idx < (int)g_mons.size()) return 300 + r;
            }
            if (g_srcMode == 1) {
                const RectF wl = WiredWinListRect(l);
                if (FRHit(wl, x, y)) {
                    const int r = (int)((y - wl.Y - 2.0f) / 38.0f);
                    const int idx = g_winScroll + r;
                    if (r >= 0 && y >= wl.Y + 2.0f && r < WiredWinVisibleRows(l) && idx >= 0 && idx < (int)g_wins.size()) return 500 + r;
                }
            }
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
    std::lock_guard<std::mutex> lk(g_srcMu);
    g_sendSource = g_srcMode;
    g_sendHwnd = hw;
    g_sendRegion = g_region;
}

std::wstring SourceDisplayName() {
    if (g_srcMode == 0) return LStr(L"整个主屏幕", L"Entire screen");
    if (g_srcMode == 1) {
        if (g_winSel >= 0 && g_winSel < (int)g_wins.size()) return LStr(L"窗口「", L"Window “") + g_wins[g_winSel].title + LStr(L"」", L"”");
        return LStr(L"指定窗口（未选择）", L"Window (none)");
    }
    if (g_regionSet) return Fmt(LStr(L"区域 %d × %d", L"Region %d × %d"),
                                (int)(g_region.right - g_region.left), (int)(g_region.bottom - g_region.top));
    return LStr(L"自定义区域（未框选）", L"Region (not selected)");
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
    PushSourceToWorker();
    if (g_sendUiOn.load()) {
        // 投屏过程中切换内容立即生效，接收端下一帧即跟随（未连接时保持“等待连接”状态文字）
        bool c0 = false; int f0 = 0;
        GetSendStatus(c0, f0);
        if (c0) SetSendStatus(LStr(L"已切换投屏内容：", L"Switched cast content: ") + SourceDisplayName(), true, 0);
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

bool SourceValidForStart() {
    if (g_srcMode == 0) return true;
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
    PushSourceToWorker();
    g_sendPort = kDefaultPort;
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(g_sendPort);
    StartSendThread();
    g_sendUiOn.store(true);
    Sleep(50);
    UpdateSendStatusLabel();
}

void StopSending() {
    g_sendUiOn.store(false);
    StopSendThread();
    g_activeSendPort.store(0);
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
    return LStr(L"点「搜索设备」自动查找已打开 3A屏幕投屏 的电脑 · 支持网线直连",
                L"Click Search to find PCs with 3A Screen Cast open · works over a direct Ethernet cable");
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
        if (d.name.empty()) d.name = L"3A屏幕投屏发送端";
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
        g_recvStatus = LStr(L"未发现发送端：请确认对方已打开 3A屏幕投屏，并用网线直连或连接同一局域网",
                            L"No sender found: make sure 3A Screen Cast is open on the other PC and both are on a direct cable or the same LAN");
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
    if (g_srcMode == 1 && g_winSel >= 0 && g_winSel < (int)g_wins.size()) hw = g_wins[g_winSel].hwnd;
    std::lock_guard<std::mutex> lk(g_wiredSrcMu);
    g_wiredSrcType = g_srcMode;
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
    if (g_srcMode == 0) return true;
    if (g_srcMode == 1) return g_winSel >= 0 && g_winSel < (int)g_wins.size() && g_wins[g_winSel].hwnd && IsWindow(g_wins[g_winSel].hwnd);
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
        g_wiredStatus = g_srcMode == 1 ? LStr(L"请先从列表中选择要投屏的窗口", L"Select a window to cast first")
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
    HWND mirror = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kMirrorClass, L"3A屏幕投屏 - 有线投屏", WS_POPUP,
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

void DrawBackground(Gp::Graphics& g, const CastUiLayout& l) {
    Gp::LinearGradientBrush bg(Gp::PointF(0, 0), Gp::PointF(l.W, l.H), Clr(255, 247, 248, 254), Clr(255, 236, 240, 251));
    g.FillRectangle(&bg, 0.0f, 0.0f, l.W, l.H);
    // 柔和光斑
    Gp::GraphicsPath glow;
    glow.AddEllipse(-80.0f, -120.0f, 300.0f, 220.0f);
    Gp::PathGradientBrush pg(&glow);
    pg.SetCenterColor(Clr(38, 122, 116, 248));
    Gp::Color around[] = { Clr(0, 122, 116, 248) };
    int cnt = 1;
    pg.SetSurroundColors(around, &cnt);
    g.FillPath(&pg, &glow);
}

void DrawHeader(Gp::Graphics& g, const CastUiLayout& l) {
    // 图标
    FillRoundGrad(g, l.pad, 18.0f, 38.0f, 38.0f, 11.0f, Clr(255, 124, 108, 250), Clr(255, 72, 132, 246));
    DrawCastGlyph(g, l.pad + 19.0f, 37.0f, 24.0f, Clr(255, 255, 255, 255));
    UiText(g, L"3A屏幕投屏", l.pad + 50.0f, 15.0f, 180.0f, 24.0f, 19.0f, true, Clr(255, 34, 39, 68));
    const std::wstring sub = LStr(L"网线直连 / 局域网投屏 · 接收端只显示投屏内容", L"Direct cable / LAN casting · receiver shows only the cast content");
    UiText(g, sub, l.pad + 50.0f, 38.0f, std::max(120.0f, l.W - 50.0f - l.pad - 230.0f), 18.0f, 11.0f, false, Clr(255, 112, 119, 146));

    // 分段页签（发送 / 接收 / 有线直投电视投影仪）
    const wchar_t* tabNames[3] = { LStr(L"发送投屏", L"Share Screen"), LStr(L"接收投屏", L"Receive Cast"), LStr(L"有线投屏", L"Wired Cast") };
    for (int i = 0; i < 3; ++i) {
        const RectF r = TabRect(i, l);
        const bool cur = (g_tabSel == i);
        const bool hot = (g_hot == 1 + i);
        if (cur) {
            FillRoundGrad(g, r.X, r.Y, r.Width, r.Height, r.Height * 0.5f, Clr(255, 116, 112, 250), Clr(255, 70, 132, 246));
        } else {
            FillRound(g, r.X, r.Y, r.Width, r.Height, r.Height * 0.5f, Clr(hot ? 255 : 185, 255, 255, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, r.Height * 0.5f, Clr(255, 224, 228, 243));
        }
        UiText(g, tabNames[i], r.X, r.Y, r.Width, r.Height, 12.5f, cur, cur ? Clr(255, 255, 255, 255) : Clr(255, 74, 80, 112), 1);
    }
}

void DrawModeCards(Gp::Graphics& g, const CastUiLayout& l) {
    const wchar_t* titles[3] = { LStr(L"整个主屏幕", L"Entire screen"), LStr(L"指定窗口", L"Window"), LStr(L"自定义区域", L"Custom region") };
    const wchar_t* subs[3] = { LStr(L"投主屏幕完整画面", L"Full primary display"), LStr(L"只投所选窗口内容", L"Only the chosen window"), LStr(L"框选屏幕某个局部", L"Pick part of the screen") };
    for (int i = 0; i < 3; ++i) {
        const RectF r = ModeRect(i, l);
        const bool sel = (g_srcMode == i);
        const bool hot = (g_hot == 10 + i);
        if (sel) {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 238, 240, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 108, 104, 246), 1.8f);
        } else {
            FillRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(hot ? 255 : 225, 255, 255, 255));
            StrokeRound(g, r.X, r.Y, r.Width, r.Height, 15.0f, Clr(255, 226, 230, 244));
        }
        const Gp::Color ic = sel ? Clr(255, 96, 96, 244) : Clr(255, 98, 106, 138);
        // 图标圆底
        FillRound(g, r.X + 12.0f, r.Y + 17.0f, 44.0f, 44.0f, 13.0f, sel ? Clr(255, 222, 225, 255) : Clr(255, 243, 245, 252));
        const float cx = r.X + 34.0f, cy = r.Y + 39.0f;
        if (i == 0) DrawMonitorIcon(g, cx, cy, 25.0f, ic);
        else if (i == 1) DrawWindowIcon(g, cx, cy, 25.0f, ic);
        else DrawCropIcon(g, cx, cy, 25.0f, ic);
        const float tx = r.X + 66.0f;
        const float tw = r.Width - 74.0f;
        UiText(g, titles[i], tx, r.Y + 17.0f, tw, 22.0f, 13.0f, true, sel ? Clr(255, 66, 62, 190) : Clr(255, 36, 41, 72));
        UiText(g, subs[i], tx, r.Y + 40.0f, tw, 20.0f, 10.2f, false, Clr(255, 116, 122, 150));
        // 选中标记
        if (sel) {
            const float bx = r.X + r.Width - 26.0f, by = r.Y + 13.0f;
            Gp::SolidBrush b(Clr(255, 102, 100, 246));
            g.FillEllipse(&b, bx, by, 15.0f, 15.0f);
            Gp::Pen pw(Clr(255, 255, 255, 255), 1.8f);
            pw.SetStartCap(Gp::LineCapRound);
            pw.SetEndCap(Gp::LineCapRound);
            g.DrawLine(&pw, bx + 4.0f, by + 7.6f, bx + 6.6f, by + 10.2f);
            g.DrawLine(&pw, bx + 6.6f, by + 10.2f, bx + 11.2f, by + 5.2f);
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

void DrawSendPage(Gp::Graphics& g, const CastUiLayout& l) {
    DrawModeCards(g, l);
    const RectF p = SendPanelRect(l);
    FillRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(235, 255, 255, 255));
    StrokeRound(g, p.X, p.Y, p.Width, p.Height, 16.0f, Clr(255, 229, 232, 246));

    if (g_srcMode == 0) {
        const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
        const float areaH = p.Height - 44.0f;
        const float cx = p.X + p.Width * 0.5f;
        const float cy = p.Y + areaH * 0.40f;
        Gp::SolidBrush soft(Clr(255, 234, 236, 255));
        g.FillEllipse(&soft, cx - 42.0f, cy - 42.0f, 84.0f, 84.0f);
        DrawMonitorIcon(g, cx, cy, 46.0f, Clr(255, 100, 98, 244));
        UiText(g, Fmt(LStr(L"将投屏整个主屏幕（%d × %d）", L"Casting the entire primary screen (%d × %d)"), sw, sh),
               p.X + 20.0f, cy + 48.0f, p.Width - 40.0f, 26.0f, 14.0f, true, Clr(255, 48, 54, 88), 1);
        UiText(g, LStr(L"连接后也可随时点上方卡片切换为「指定窗口」或「自定义区域」，接收端画面会立即跟随",
                       L"After connecting, switch to Window or Custom region above at any time — the receiver follows instantly"),
               p.X + 36.0f, cy + 76.0f, p.Width - 72.0f, 22.0f, 11.0f, false, Clr(255, 116, 122, 150), 1);
    } else if (g_srcMode == 1) {
        UiText(g, LStr(L"选择要投屏的窗口", L"Choose a window to cast"), p.X + 16.0f, p.Y + 10.0f, p.Width - 140.0f, 30.0f, 13.5f, true, Clr(255, 44, 50, 84));
        const RectF rb = RefreshBtnRect(l);
        const bool hov = (g_hot == 20);
        FillRound(g, rb.X, rb.Y, rb.Width, rb.Height, 9.0f, Clr(hov ? 255 : 235, 238, 240, 252));
        StrokeRound(g, rb.X, rb.Y, rb.Width, rb.Height, 9.0f, Clr(255, 214, 219, 242));
        UiText(g, LStr(L"刷新列表", L"Refresh"), rb.X, rb.Y, rb.Width, rb.Height, 11.2f, false, Clr(255, 76, 82, 120), 1);

        const RectF lr = WinListRect(l);
        FillRound(g, lr.X, lr.Y, lr.Width, lr.Height, 11.0f, Clr(255, 250, 251, 255));
        StrokeRound(g, lr.X, lr.Y, lr.Width, lr.Height, 11.0f, Clr(255, 232, 235, 247));
        ClampWinScroll(l);
        const int vis = WinListVisibleRows(l);
        if (g_wins.empty()) {
            UiTextMulti(g, LStr(L"没有找到可投屏的窗口\n请先打开需要投屏的窗口，再点右上角「刷新列表」", L"No capturable window found\nOpen a window first, then click Refresh"),
                        lr.X + 16.0f, lr.Y + lr.Height * 0.5f - 30.0f, lr.Width - 32.0f, 60.0f, 12.0f, false, Clr(255, 132, 138, 164), 1);
        } else {
            for (int r = 0; r < vis; ++r) {
                const int idx = g_winScroll + r;
                if (idx >= (int)g_wins.size()) break;
                const float ry = lr.Y + 2.0f + r * 40.0f;
                const RectF rr(lr.X + 4.0f, ry, lr.Width - 8.0f, 38.0f);
                const bool sel = (idx == g_winSel);
                const bool hot = (idx == g_winHover);
                if (sel) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(255, 235, 237, 255));
                    StrokeRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(200, 132, 128, 246));
                } else if (hot) {
                    FillRound(g, rr.X, rr.Y, rr.Width, rr.Height, 9.0f, Clr(255, 244, 246, 253));
                }
                const Gp::Color ic = sel ? Clr(255, 100, 98, 244) : Clr(255, 128, 134, 160);
                DrawWindowIcon(g, rr.X + 22.0f, rr.Y + 19.0f, 20.0f, ic);
                RECT wr = {};
                GetWindowRect(g_wins[idx].hwnd, &wr);
                const std::wstring sz = Fmt(L"%d × %d", (int)(wr.right - wr.left), (int)(wr.bottom - wr.top));
                const float szW = 76.0f;
                UiText(g, g_wins[idx].title, rr.X + 42.0f, rr.Y, rr.Width - 42.0f - szW - 8.0f, rr.Height, 12.2f, sel, sel ? Clr(255, 68, 64, 190) : Clr(255, 48, 54, 88));
                UiText(g, sz, rr.X + rr.Width - szW - 8.0f, rr.Y, szW, rr.Height, 10.8f, false, Clr(255, 132, 138, 164), 2);
            }
            // 滚动条
            const int total = (int)g_wins.size();
            if (total > vis) {
                const float trackX = lr.X + lr.Width - 8.0f, trackY = lr.Y + 8.0f, trackH = lr.Height - 16.0f;
                FillRound(g, trackX, trackY, 4.0f, trackH, 2.0f, Clr(255, 231, 234, 246));
                const float thumbH = std::max(22.0f, trackH * (float)vis / (float)total);
                const int maxSc = std::max(1, total - vis);
                const float thumbY = trackY + (trackH - thumbH) * (float)g_winScroll / (float)maxSc;
                FillRound(g, trackX, thumbY, 4.0f, thumbH, 2.0f, Clr(255, 162, 164, 226));
            }
        }
    } else {
        // 自定义区域
        const float cx = p.X + p.Width * 0.5f;
        const float cy = p.Y + 58.0f;
        Gp::SolidBrush soft(g_regionSet ? Clr(255, 231, 246, 238) : Clr(255, 238, 240, 252));
        g.FillEllipse(&soft, cx - 36.0f, cy - 36.0f, 72.0f, 72.0f);
        DrawCropIcon(g, cx, cy, 44.0f, g_regionSet ? Clr(255, 34, 160, 110) : Clr(255, 108, 110, 180));
        if (g_regionSet) {
            const int rw = (int)(g_region.right - g_region.left), rh = (int)(g_region.bottom - g_region.top);
            UiText(g, Fmt(LStr(L"已选择区域：(%d, %d) · %d × %d", L"Selected region: (%d, %d) · %d × %d"),
                          (int)g_region.left, (int)g_region.top, rw, rh),
                   p.X + 20.0f, cy + 44.0f, p.Width - 40.0f, 24.0f, 13.5f, true, Clr(255, 42, 120, 90), 1);
        } else {
            UiText(g, LStr(L"尚未选择投屏区域", L"No capture region selected yet"), p.X + 20.0f, cy + 44.0f, p.Width - 40.0f, 24.0f, 13.5f, true, Clr(255, 60, 66, 100), 1);
            UiText(g, LStr(L"点击下方按钮，在屏幕上拖拽框选要投屏的区域", L"Click below and drag on screen to select the area to cast"),
                   p.X + 20.0f, cy + 68.0f, p.Width - 40.0f, 20.0f, 11.0f, false, Clr(255, 128, 134, 160), 1);
        }
        const RectF rb = RegionPickBtnRect(l);
        const bool hov = (g_hot == 21);
        if (g_regionSet) {
            FillRound(g, rb.X, rb.Y, rb.Width, rb.Height, 10.0f, Clr(hov ? 255 : 236, 239, 242, 253));
            StrokeRound(g, rb.X, rb.Y, rb.Width, rb.Height, 10.0f, Clr(255, 208, 214, 240));
            UiText(g, LStr(L"重新框选区域", L"Select again"), rb.X, rb.Y, rb.Width, rb.Height, 11.8f, false, Clr(255, 76, 82, 120), 1);
        } else {
            FillRoundGrad(g, rb.X, rb.Y, rb.Width, rb.Height, 10.0f, Clr(255, 116, 112, 250), Clr(255, 72, 132, 246));
            UiText(g, LStr(L"框选区域…", L"Select region…"), rb.X, rb.Y, rb.Width, rb.Height, 12.0f, true, Clr(255, 255, 255, 255), 1);
        }
    }

    bool conn = false;
    int fps = 0;
    std::wstring status = GetSendStatus(conn, fps);
    DrawStatusLine(g, l, p, status, conn, false);

    // 底部：本机地址卡 + 主按钮
    const RectF cc = ConnCardRect(l);
    FillRound(g, cc.X, cc.Y, cc.Width, cc.Height, 14.0f, Clr(235, 255, 255, 255));
    StrokeRound(g, cc.X, cc.Y, cc.Width, cc.Height, 14.0f, Clr(255, 228, 231, 245));
    UiText(g, LStr(L"本机投屏地址（支持网线直连自动发现）", L"Local address (auto-discover over direct cable)"), cc.X + 14.0f, cc.Y + 7.0f, cc.Width - 100.0f, 16.0f, 9.8f, false, Clr(255, 124, 130, 156));
    UiText(g, g_localAddr, cc.X + 14.0f, cc.Y + 24.0f, cc.Width - 100.0f, 24.0f, 14.0f, true, Clr(255, 52, 58, 96));
    const RectF cb = CopyBtnRect(l);
    const bool cHot = (g_hot == 22);
    const bool copied = (GetTickCount() < g_copyFlashUntil);
    FillRound(g, cb.X, cb.Y, cb.Width, cb.Height, 9.0f, copied ? Clr(255, 226, 247, 234) : Clr(cHot ? 255 : 238, 240, 242, 253));
    StrokeRound(g, cb.X, cb.Y, cb.Width, cb.Height, 9.0f, copied ? Clr(255, 170, 228, 196) : Clr(255, 214, 219, 242));
    if (!copied) DrawCopyIcon(g, cb.X + 17.0f, cb.Y + 16.0f, 14.0f, Clr(255, 94, 100, 136));
    UiText(g, copied ? LStr(L"已复制", L"Copied") : LStr(L"复制", L"Copy"), cb.X + (copied ? 0.0f : 9.0f), cb.Y, cb.Width - 6.0f, cb.Height, 10.8f, false,
           copied ? Clr(255, 28, 140, 88) : Clr(255, 72, 78, 116), 1);

    const RectF sb = SendBtnRect(l);
    const bool sHot = (g_hot == 23), sDown = (g_press == 23);
    if (g_sendUiOn.load()) {
        FillRound(g, sb.X, sb.Y, sb.Width, sb.Height, sb.Height * 0.5f, Clr(255, sDown ? 240 : (sHot ? 255 : 248), 242, 252));
        StrokeRound(g, sb.X, sb.Y, sb.Width, sb.Height, sb.Height * 0.5f, Clr(255, 222, 226, 242));
        UiText(g, LStr(L"停止投屏", L"Stop Casting"), sb.X, sb.Y, sb.Width, sb.Height, 14.0f, true, Clr(255, 76, 82, 120), 1);
    } else {
        FillRoundGrad(g, sb.X, sb.Y + (sDown ? 1.0f : 0.0f), sb.Width, sb.Height, sb.Height * 0.5f,
                      Clr(255, 126, 112, 250), Clr(255, 64, 130, 246));
        UiText(g, LStr(L"开始投屏", L"Start Casting"), sb.X, sb.Y, sb.Width, sb.Height, 14.0f, true, Clr(255, 255, 255, 255), 1);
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
                                   : LStr(L"暂未发现发送端\n请确认对方已打开 3A屏幕投屏，并用网线直连或连接同一局域网", L"No sender found yet\nMake sure 3A Screen Cast is open on the other PC and both are on a direct cable or the same LAN"),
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
        const bool sel = (g_srcMode == i);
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
    if (g_srcMode == 0) {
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
    } else if (g_srcMode == 1) {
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
                 g_wiredMonName.c_str(), SourceDisplayName().c_str());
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
        if (g_tabSel == 0) DrawSendPage(g, l);
        else if (g_tabSel == 1) DrawReceivePage(g, l);
        else DrawWiredPage(g, l);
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
    const bool show = (g_tabSel == 1);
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
    g_localAddr = LocalIPv4() + L":" + std::to_wstring(kDefaultPort);
    g_recvStatus = DefaultRecvStatusText();
    g_tabSel = 0;
    g_srcMode = 0;
    RefreshWindowList();
    LayoutEditControls(hw);
}

void UpdateMouseHover(HWND hw, int x, int y) {
    RECT cr = {};
    GetClientRect(hw, &cr);
    const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
    const int key = CastHitKey(l, x, y, false);
    int wh = -1;
    if (g_srcMode == 1 && (g_tabSel == 0 || g_tabSel == 2)) {
        const RectF lr = (g_tabSel == 0) ? WinListRect(l) : WiredWinListRect(l);
        const float rh = (g_tabSel == 0) ? 40.0f : 38.0f;
        const int rows = (g_tabSel == 0) ? WinListVisibleRows(l) : WiredWinVisibleRows(l);
        if (g_tabSel == 2) ClampWiredWinScroll(l);
        if (FRHit(lr, x, y)) {
            const int r = (int)((y - lr.Y - 2.0f) / rh);
            const int idx = g_winScroll + r;
            if (r >= 0 && y >= lr.Y + 2.0f && r < rows && idx >= 0 && idx < (int)g_wins.size()) wh = idx;
        }
    }
    int dh = -1;
    if (g_tabSel == 1) {
        const RectF dr = DevListRect(l);
        if (FRHit(dr, x, y)) {
            const int r = (int)((y - dr.Y - 2.0f) / 52.0f);
            const int idx = g_devScroll + r;
            if (r >= 0 && y >= dr.Y + 2.0f && r < DevListVisibleRows(l) && idx >= 0 && idx < (int)g_devs.size()) dh = idx;
        }
    }
    int mh = -1;
    if (g_tabSel == 2) {
        const RectF ml = MonListRect(l);
        if (FRHit(ml, x, y)) {
            const int r = (int)((y - ml.Y - 2.0f) / 46.0f);
            const int idx = g_monScroll + r;
            if (r >= 0 && y >= ml.Y + 2.0f && r < MonListVisibleRows(l) && idx >= 0 && idx < (int)g_mons.size()) mh = idx;
        }
    }
    if (key != g_hot || wh != g_winHover || dh != g_devHover || mh != g_monHover) {
        g_hot = key; g_winHover = wh; g_devHover = dh; g_monHover = mh;
        InvalidateRect(hw, nullptr, FALSE);
    }
    const bool hand = (key > 0) || wh >= 0 || dh >= 0 || mh >= 0;
    SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
}

void ExecuteCastAction(HWND hw, int key) {
    if (key >= 1 && key <= 3) {
        g_tabSel = key - 1;
        if (g_tabSel == 2) RefreshMonitors();
        LayoutEditControls(hw);
        InvalidateRect(hw, nullptr, FALSE);
        return;
    }
    if (g_tabSel == 0) {
        if (key >= 10 && key <= 12) {
            const int oldMode = g_srcMode;
            g_srcMode = key - 10;
            if (g_srcMode == 1) {
                if (g_wins.empty()) RefreshWindowList();
                else if (g_winSel < 0 || g_winSel >= (int)g_wins.size()) { g_winSel = 0; }
            } else if (g_srcMode == 2 && !g_regionSet) {
                // 首次点「自定义区域」直接进入框选；取消则回到原内容，不中断正在进行的投屏
                if (PickScreenRegion(hw)) {
                    g_region = g_pickRect;
                    g_regionSet = true;
                } else {
                    g_srcMode = oldMode;
                    InvalidateRect(hw, nullptr, FALSE);
                    return;
                }
            }
            ApplySourceLive();
            return;
        }
        if (key == 20) { RefreshWindowList(); return; }
        if (key == 21) {
            if (PickScreenRegion(hw)) {
                g_region = g_pickRect;
                g_regionSet = true;
                if (g_sendUiOn.load()) g_regionSet = true;
                g_srcMode = 2;
                ApplySourceLive();
            }
            InvalidateRect(hw, nullptr, FALSE);
            return;
        }
        if (key == 22) {
            CopyTextToClipboard(hw, g_localAddr);
            g_copyFlashUntil = GetTickCount() + 1500;
            InvalidateRect(hw, nullptr, FALSE);
            return;
        }
        if (key == 23) { ToggleSending(hw); return; }
        if (key >= 100) {
            const int r = key - 100;
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            if (r >= 0 && r < WinListVisibleRows(l)) {
                const int idx = g_winScroll + r;
                if (idx >= 0 && idx < (int)g_wins.size()) {
                    g_winSel = idx;
                    g_srcMode = 1;
                    ApplySourceLive();
                }
            }
            return;
        }
    } else if (g_tabSel == 1) {
        if (key == 30) { SearchDevices(hw); return; }
        if (key == 31) { HandleRecvConnect(hw); return; }
        if (key >= 200) {
            const int r = key - 200;
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            if (r >= 0 && r < DevListVisibleRows(l)) {
                const int idx = g_devScroll + r;
                if (idx >= 0 && idx < (int)g_devs.size()) {
                    SelectDevice(idx, true);
                    InvalidateRect(hw, nullptr, FALSE);
                }
            }
            return;
        }
    } else {
        if (key == 40) { RefreshMonitors(); InvalidateRect(hw, nullptr, FALSE); return; }
        if (key == 42) { EnableExtendDisplay(hw); return; }
        if (key == 41) {
            if (g_wiredOn) {
                StopWiredCast();
                g_wiredStatus = LStr(L"有线投屏已停止", L"Wired casting stopped");
            } else {
                StartWiredCast(hw);
            }
            InvalidateRect(hw, nullptr, FALSE);
            return;
        }
        if (key >= 43 && key <= 45) {
            const int oldMode = g_srcMode;
            g_srcMode = key - 43;
            if (g_srcMode == 1) {
                if (g_wins.empty()) RefreshWindowList();
                else if (g_winSel < 0 || g_winSel >= (int)g_wins.size()) g_winSel = 0;
            } else if (g_srcMode == 2 && !g_regionSet) {
                if (PickScreenRegion(hw)) {
                    g_region = g_pickRect;
                    g_regionSet = true;
                } else {
                    g_srcMode = oldMode;
                    InvalidateRect(hw, nullptr, FALSE);
                    return;
                }
            }
            UpdateWiredSource();
            InvalidateRect(hw, nullptr, FALSE);
            return;
        }
        if (key == 46) { RefreshWindowList(); UpdateWiredSource(); return; }
        if (key == 47) {
            if (PickScreenRegion(hw)) {
                g_region = g_pickRect;
                g_regionSet = true;
                g_srcMode = 2;
                UpdateWiredSource();
            }
            InvalidateRect(hw, nullptr, FALSE);
            return;
        }
        if (key >= 300 && key < 500) {
            const int r = key - 300;
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            if (r >= 0 && r < MonListVisibleRows(l)) {
                const int idx = g_monScroll + r;
                if (idx >= 0 && idx < (int)g_mons.size()) {
                    g_monSel = idx;
                    g_wiredStatus.clear();
                    InvalidateRect(hw, nullptr, FALSE);
                }
            }
            return;
        }
        if (key >= 500) {
            const int r = key - 500;
            RECT cr = {};
            GetClientRect(hw, &cr);
            const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
            if (r >= 0 && r < WiredWinVisibleRows(l)) {
                const int idx = g_winScroll + r;
                if (idx >= 0 && idx < (int)g_wins.size()) {
                    g_winSel = idx;
                    g_srcMode = 1;
                    UpdateWiredSource();
                    InvalidateRect(hw, nullptr, FALSE);
                }
            }
            return;
        }
    }
}

LRESULT CALLBACK CastProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    {
        LRESULT capOut = 0;
        if (components::CaptionShortcutProc(hw, msg, wp, lp, 7, capOut)) return capOut;
    }
    switch (msg) {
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
        CreateCastUi(hw);
        StartDiscoveryResponder();
        SetTimer(hw, 1, 180, nullptr);
        // 打开即开始监听：接收端可直接搜索并连接，之后再选择/切换投屏内容
        g_srcMode = 0;
        PushSourceToWorker();
        g_sendPort = kDefaultPort;
        g_localAddr = LocalIPv4() + L":" + std::to_wstring(g_sendPort);
        StartSendThread();
        g_sendUiOn.store(true);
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
        SetTextColor(dc, RGB(38, 44, 78));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)g_uiEditBrush;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        const int code = HIWORD(wp);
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
        UpdateMouseHover(hw, x, y);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_trackingMouse = false;
        g_hot = 0; g_winHover = -1; g_devHover = -1; g_monHover = -1;
        InvalidateRect(hw, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        SetFocus(hw);
        const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
        RECT cr = {};
        GetClientRect(hw, &cr);
        const CastUiLayout l = UiLay((int)cr.right, (int)cr.bottom);
        const int key = CastHitKey(l, x, y, true);
        if (key > 0) {
            g_press = key;
            SetCapture(hw);
            InvalidateRect(hw, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (g_press) {
            ReleaseCapture();
            const int pressed = g_press;
            g_press = 0;
            const int x = GET_X_LPARAM(lp), y = GET_Y_LPARAM(lp);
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
        } else if (g_tabSel == 1 && FRHit(DevListRect(l), pt.x, pt.y)) {
            g_devScroll += (delta > 0 ? -3 : 3);
            ClampDevScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 2 && FRHit(MonListRect(l), pt.x, pt.y)) {
            g_monScroll += (delta > 0 ? -2 : 2);
            ClampMonScroll(l);
            InvalidateRect(hw, nullptr, FALSE);
        } else if (g_tabSel == 2 && g_srcMode == 1 && FRHit(WiredWinListRect(l), pt.x, pt.y)) {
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
            if (!hand && g_tabSel == 0 && g_srcMode == 1 && FRHit(WinListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 1 && FRHit(DevListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 2 && FRHit(MonListRect(l), pt.x, pt.y)) hand = true;
            if (!hand && g_tabSel == 2 && g_srcMode == 1 && FRHit(WiredWinListRect(l), pt.x, pt.y)) hand = true;
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    }
    case WM_TIMER:
        if (wp == 1) {
            bool dirty = false;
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
        if (g_standalone && wp == VK_ESCAPE) { DestroyWindow(hw); return 0; }
        return 0;
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    case WM_DESTROY:
        KillTimer(hw, 1);
        g_uiVisible.store(false);
        if (g_press) { g_press = 0; ReleaseCapture(); }
        StopWiredCast();
        StopSending();
        StopDiscoveryResponder();
        if (g_uiEditBrush) { DeleteObject(g_uiEditBrush); g_uiEditBrush = nullptr; }
        if (g_uiEditFont) { DeleteObject(g_uiEditFont); g_uiEditFont = nullptr; }
        g_editRecvIp = nullptr;
        g_editRecvPort = nullptr;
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
    HWND hw = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kViewerClass, L"3A屏幕投屏 · 接收端",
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
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW, kCastClass, L"3A屏幕投屏",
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
    if (!g_sendUiOn.load()) {
        g_srcMode = 0;
        StartSending(g_hwnd);
    }
}

void HideEmbedded() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    if (g_standalone) return;
    g_uiVisible.store(false);
    if (g_sendUiOn.load()) StopSending();
    ShowWindow(g_hwnd, SW_HIDE);
}

int RunStandalone() {
    EnsureCastClass();
    g_standalone = true;
    const int W = 840, H = 640;
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW, kCastClass, L"3A屏幕投屏",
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
