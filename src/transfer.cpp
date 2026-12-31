// transfer.cpp —— 局域网「文件互传」
//
// 设计：
//   · 进程内起一个极简 HTTP 服务（监听 0.0.0.0，端口优先 17898，被占用则自动分配）。
//   · 点击入口后用默认浏览器打开电脑端页面：页面显示二维码，手机连同一个 Wi-Fi 扫码
//     即可打开同一套页面（响应式，手机端自动隐藏二维码、突出上传按钮）。
//   · 手机上传的文件保存到「下载\3A互传」；电脑选给手机的文件放进程序自己的发送区，
//     手机页面点下载即可。全程只在局域网内直连，不经过外网。
//   · 二维码由本文件内置的 QR 编码器现场生成（Version 4-L / 字节模式 / 掩码 0），输出 SVG。
//   · 页面使用 4 位一次性口令（每次启动程序随机生成），不带口令的请求一律拒绝。

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include "transfer.h"
extern volatile int g_uiLang;

namespace {

// ---------------------------------------------------------------- 小工具

static std::wstring LowerW(std::wstring s)
{
    for (wchar_t& c : s) c = (wchar_t)towlower(c);
    return s;
}

static std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return std::string();
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string o((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &o[0], n, nullptr, nullptr);
    return o;
}

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring o((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &o[0], n);
    return o;
}

static std::string ReplaceAll(std::string s, const std::string& from, const std::string& to)
{
    size_t pos = 0;
    while ((pos = s.find(from, pos)) != std::string::npos) {
        s.replace(pos, from.size(), to);
        pos += to.size();
    }
    return s;
}

static std::string UrlEncode(const std::string& s)
{
    static const char* hex = "0123456789ABCDEF";
    std::string o;
    o.reserve(s.size() * 2);
    for (unsigned char c : s) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            o.push_back((char)c);
        } else {
            o.push_back('%');
            o.push_back(hex[c >> 4]);
            o.push_back(hex[c & 15]);
        }
    }
    return o;
}

static int HexVal(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static std::string UrlDecode(const std::string& s)
{
    std::string o;
    o.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        const char c = s[i];
        if (c == '+') {
            o.push_back(' ');
        } else if (c == '%' && i + 2 < s.size()) {
            const int a = HexVal(s[i + 1]), b = HexVal(s[i + 2]);
            if (a >= 0 && b >= 0) {
                o.push_back((char)((a << 4) | b));
                i += 2;
            } else {
                o.push_back(c);
            }
        } else {
            o.push_back(c);
        }
    }
    return o;
}

static std::wstring ExtOf(const std::wstring& name)
{
    const size_t dot = name.rfind(L'.');
    if (dot == std::wstring::npos || dot == 0) return std::wstring();
    return LowerW(name.substr(dot + 1));
}

// ---------------------------------------------------------------- 目录与配置路径

static std::wstring KnownFolderPath(REFKNOWNFOLDERID id, const wchar_t* envFallback, const wchar_t* rel)
{
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) {
        std::wstring r = p;
        CoTaskMemFree(p);
        return r;
    }
    wchar_t buf[MAX_PATH * 2] = {};
    if (envFallback && GetEnvironmentVariableW(envFallback, buf, MAX_PATH * 2))
        return std::wstring(buf) + rel;
    return std::wstring(L".");
}

static void MakeDirs(const std::wstring& path)
{
    std::wstring cur;
    for (size_t i = 0; i < path.size(); ++i) {
        const wchar_t c = path[i];
        cur.push_back(c);
        if (c == L'\\' || c == L'/') {
            if (cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
        }
    }
    CreateDirectoryW(cur.c_str(), nullptr);
}

// ---------------------------------------------------------------- 全局状态

const int kPrefPort = 17898;

std::mutex g_mu;
bool g_started = false;
std::atomic<bool> g_running(false);
SOCKET g_listen = INVALID_SOCKET;
int g_port = 0;
std::string g_token;
std::wstring g_lanIp;
std::wstring g_recvDir;
std::wstring g_sendDir;

static void TLog(const std::string& s)
{
    static std::mutex lm;
    std::lock_guard<std::mutex> lk(lm);
    const std::wstring local = KnownFolderPath(FOLDERID_LocalAppData, L"LOCALAPPDATA", L"");
    const std::wstring p = local + L"\\3A Wall Motion\\transfer_log.txt";
    FILE* f = _wfopen(p.c_str(), L"ab");
    if (!f) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, s.c_str());
    fclose(f);
}

static void EnsureRuntimeDirs()
{
    MakeDirs(g_recvDir);
    MakeDirs(g_sendDir);
}

static const std::wstring& SideDir(const std::string& side)
{
    return (side == "send") ? g_sendDir : g_recvDir;
}

static std::string MakeToken()
{
    static const char* chars = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    LARGE_INTEGER li = {};
    QueryPerformanceCounter(&li);
    uint64_t seed = (uint64_t)li.QuadPart ^ ((uint64_t)GetTickCount64() << 21) ^
                    ((uint64_t)GetCurrentProcessId() << 41) ^ (uintptr_t)&g_mu;
    std::mt19937_64 rng(seed);
    std::string t;
    for (int i = 0; i < 4; ++i) t.push_back(chars[rng() % 32]);
    return t;
}

// ---------------------------------------------------------------- 局域网 IP 选择

static std::wstring PickLanIp()
{
    std::string best;
    int bestScore = -99999;

    ULONG sz = 16 * 1024;
    std::vector<BYTE> buf;
    PIP_ADAPTER_ADDRESSES addrs = nullptr;
    for (int tries = 0; tries < 3; ++tries) {
        buf.resize(sz);
        const ULONG rc = GetAdaptersAddresses(
            AF_INET, GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER,
            nullptr, (PIP_ADAPTER_ADDRESSES)buf.data(), &sz);
        if (rc == NO_ERROR) {
            addrs = (PIP_ADAPTER_ADDRESSES)buf.data();
            break;
        }
        if (rc != ERROR_BUFFER_OVERFLOW) break;
    }

    if (addrs) {
        for (PIP_ADAPTER_ADDRESSES a = addrs; a; a = a->Next) {
            if (a->OperStatus != IfOperStatusUp) continue;
            if (a->IfType == IF_TYPE_SOFTWARE_LOOPBACK) continue;

            const std::wstring desc = LowerW(std::wstring(a->Description ? a->Description : L"") + L" " +
                                             (a->FriendlyName ? a->FriendlyName : L""));
            int score = a->FirstGatewayAddress ? 50 : 0;
            static const wchar_t* kVirtual[] = {
                L"virtual", L"vmware", L"vbox", L"virtualbox", L"hyper-v", L"wsl", L"tailscale",
                L"zerotier", L"bluetooth", L"loopback", L"vpn", L"clash", L"wireguard", L"radmin",
                L"hamachi", L"tap-", L"tun", L"docker", L"meta", L"mihomo", L"sing-box", L"flclash",
            };
            for (const wchar_t* kw : kVirtual) {
                if (desc.find(kw) != std::wstring::npos) { score -= 45; break; }
            }

            for (PIP_ADAPTER_UNICAST_ADDRESS u = a->FirstUnicastAddress; u; u = u->Next) {
                if (!u->Address.lpSockaddr || u->Address.lpSockaddr->sa_family != AF_INET) continue;
                const sockaddr_in* sin = (const sockaddr_in*)u->Address.lpSockaddr;
                const in_addr ia = sin->sin_addr;
                const unsigned char b0 = ia.S_un.S_un_b.s_b1;
                const unsigned char b1 = ia.S_un.S_un_b.s_b2;
                if (ia.s_addr == 0 || b0 == 127 || (b0 == 169 && b1 == 254)) continue;
                int s = score;
                if (b0 == 192 && b1 == 168) s += 30;
                else if (b0 == 10) s += 20;
                else if (b0 == 172 && b1 >= 16 && b1 <= 31) s += 20;
                else s += 5;
                if (s > bestScore) {
                    char ip[32] = {};
                    inet_ntop(AF_INET, &ia, ip, sizeof(ip));
                    best = ip;
                    bestScore = s;
                }
            }
        }
    }
    if (!best.empty()) return Utf8ToWide(best);

    // 回退：看默认路由出口的本机地址
    SOCKET s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s != INVALID_SOCKET) {
        sockaddr_in d = {};
        d.sin_family = AF_INET;
        d.sin_port = htons(53);
        inet_pton(AF_INET, "8.8.8.8", &d.sin_addr);
        if (connect(s, (sockaddr*)&d, sizeof(d)) == 0) {
            sockaddr_in loc = {};
            int ll = sizeof(loc);
            if (getsockname(s, (sockaddr*)&loc, &ll) == 0 && loc.sin_family == AF_INET) {
                char ip[32] = {};
                inet_ntop(AF_INET, &loc.sin_addr, ip, sizeof(ip));
                const std::string r = ip;
                closesocket(s);
                if (r.rfind("127.", 0) != 0) return Utf8ToWide(r);
                return std::wstring();
            }
        }
        closesocket(s);
    }
    return std::wstring();
}

// ---------------------------------------------------------------- 二维码（QR Version 4-L，字节模式，掩码 0）

struct QrMatrix {
    int size = 0;
    bool dark[40][40] = {};
};

static bool QrBit(long long x, int i) { return ((x >> i) & 1) != 0; }

static void QrSetFunc(QrMatrix& q, bool isFunc[40][40], int x, int y, bool dark)
{
    if (x < 0 || y < 0 || x >= q.size || y >= q.size) return;
    q.dark[y][x] = dark;
    isFunc[y][x] = true;
}

static void QrDrawFinder(QrMatrix& q, bool isFunc[40][40], int cx, int cy)
{
    for (int dy = -4; dy <= 4; ++dy) {
        for (int dx = -4; dx <= 4; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            QrSetFunc(q, isFunc, cx + dx, cy + dy, dist != 2 && dist != 4);
        }
    }
}

static void QrDrawAlignment(QrMatrix& q, bool isFunc[40][40], int cx, int cy)
{
    for (int dy = -2; dy <= 2; ++dy) {
        for (int dx = -2; dx <= 2; ++dx) {
            const int dist = std::max(std::abs(dx), std::abs(dy));
            QrSetFunc(q, isFunc, cx + dx, cy + dy, dist != 1);
        }
    }
}

static void QrDrawFormat(QrMatrix& q, bool isFunc[40][40])
{
    const int eclBits = 1;       // 纠错等级 L
    const int mask = 0;          // 掩码 0：(x + y) % 2 == 0
    const int data = (eclBits << 3) | mask;
    int rem = data;
    for (int i = 0; i < 10; ++i) rem = (rem << 1) ^ ((rem >> 9) * 0x537);
    const int bits = ((data << 10) | rem) ^ 0x5412;
    const int n = q.size;

    for (int i = 0; i <= 5; ++i) QrSetFunc(q, isFunc, 8, i, QrBit(bits, i));
    QrSetFunc(q, isFunc, 8, 7, QrBit(bits, 6));
    QrSetFunc(q, isFunc, 8, 8, QrBit(bits, 7));
    QrSetFunc(q, isFunc, 7, 8, QrBit(bits, 8));
    for (int i = 9; i < 15; ++i) QrSetFunc(q, isFunc, 14 - i, 8, QrBit(bits, i));

    for (int i = 0; i < 8; ++i) QrSetFunc(q, isFunc, n - 1 - i, 8, QrBit(bits, i));
    for (int i = 8; i < 15; ++i) QrSetFunc(q, isFunc, 8, n - 15 + i, QrBit(bits, i));
    QrSetFunc(q, isFunc, 8, n - 8, true);     // 暗模块
}

static uint8_t GfMul(uint8_t x, uint8_t y)
{
    int z = 0;
    for (int i = 7; i >= 0; --i) {
        z = (z << 1) ^ ((z >> 7) * 0x11D);
        z ^= ((y >> i) & 1) * x;
    }
    return (uint8_t)z;
}

static std::vector<uint8_t> RsRemainder(const std::vector<uint8_t>& data, int degree)
{
    std::vector<uint8_t> gen((size_t)degree, 0);
    gen[(size_t)degree - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; ++i) {
        for (int j = 0; j < degree; ++j) {
            gen[(size_t)j] = GfMul(gen[(size_t)j], root);
            if (j + 1 < degree) gen[(size_t)j] ^= gen[(size_t)j + 1];
        }
        root = GfMul(root, 0x02);
    }
    std::vector<uint8_t> rem((size_t)degree, 0);
    for (uint8_t b : data) {
        const uint8_t factor = (uint8_t)(b ^ rem[0]);
        for (int i = 0; i < degree - 1; ++i) rem[(size_t)i] = rem[(size_t)i + 1];
        rem[(size_t)degree - 1] = 0;
        for (int i = 0; i < degree; ++i) rem[(size_t)i] ^= GfMul(gen[(size_t)i], factor);
    }
    return rem;
}

static QrMatrix QrEncodeText(const std::string& text)
{
    const int version = 4;
    const int kDataCodewords = 80;    // v4-L：80 数据码字 + 20 纠错码字，单块
    const int kEcCodewords = 20;

    QrMatrix q;
    q.size = 17 + 4 * version;        // 33

    // 1) 位流：字节模式（0100）+ 8 位长度 + 数据 + 终止符 + 补齐
    std::vector<uint8_t> bits;
    auto pushBits = [&](uint32_t v, int len) {
        for (int i = len - 1; i >= 0; --i) bits.push_back((uint8_t)((v >> i) & 1));
    };
    pushBits(0x4, 4);
    pushBits((uint32_t)text.size(), 8);
    for (unsigned char c : text) pushBits(c, 8);
    const int cap = kDataCodewords * 8;
    for (int i = 0; i < 4 && (int)bits.size() < cap; ++i) bits.push_back(0);
    while ((int)bits.size() % 8 != 0) bits.push_back(0);
    std::vector<uint8_t> data;
    for (size_t i = 0; i + 8 <= bits.size(); i += 8) {
        uint8_t b = 0;
        for (int j = 0; j < 8; ++j) b = (uint8_t)((b << 1) | bits[i + (size_t)j]);
        data.push_back(b);
    }
    bool padToggle = true;
    while ((int)data.size() < kDataCodewords) {
        data.push_back(padToggle ? 0xEC : 0x11);
        padToggle = !padToggle;
    }

    // 2) 纠错码 + 交织（单块，直接拼接）
    std::vector<uint8_t> ecc = RsRemainder(data, kEcCodewords);
    std::vector<uint8_t> all = data;
    all.insert(all.end(), ecc.begin(), ecc.end());

    // 3) 功能图案
    bool isFunc[40][40] = {};
    for (int i = 0; i < q.size; ++i) {
        QrSetFunc(q, isFunc, 6, i, i % 2 == 0);
        QrSetFunc(q, isFunc, i, 6, i % 2 == 0);
    }
    QrDrawFinder(q, isFunc, 3, 3);
    QrDrawFinder(q, isFunc, q.size - 4, 3);
    QrDrawFinder(q, isFunc, 3, q.size - 4);
    QrDrawAlignment(q, isFunc, 26, 26);       // v4 只保留右下这一个对齐图案
    QrDrawFormat(q, isFunc);

    // 4) 数据模块：从右往左两列一组蛇形填充，跳过功能模块，应用掩码 0
    const int dataBits = (int)all.size() * 8;
    int bitIdx = 0;
    for (int right = q.size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int vert = 0; vert < q.size; ++vert) {
            for (int j = 0; j < 2; ++j) {
                const int x = right - j;
                const bool upward = ((right + 1) & 2) == 0;
                const int y = upward ? q.size - 1 - vert : vert;
                if (isFunc[y][x]) continue;
                bool dark = false;
                if (bitIdx < dataBits) dark = QrBit(all[(size_t)(bitIdx >> 3)], 7 - (bitIdx & 7));
                if ((x + y) % 2 == 0) dark = !dark;
                q.dark[y][x] = dark;
                ++bitIdx;
            }
        }
    }
    return q;
}

static std::string QrSvg(const std::string& text)
{
    const QrMatrix q = QrEncodeText(text);
    const int border = 4;
    const int n = q.size + border * 2;
    std::string d;
    for (int y = 0; y < q.size; ++y) {
        int x = 0;
        while (x < q.size) {
            if (!q.dark[y][x]) { ++x; continue; }
            int x2 = x;
            while (x2 < q.size && q.dark[y][x2]) ++x2;
            char buf[48];
            snprintf(buf, sizeof(buf), "M%d,%d h%d v1 h-%d z", x + border, y + border, x2 - x, x2 - x);
            d += buf;
            x = x2;
        }
    }
    char head[256];
    snprintf(head, sizeof(head),
             "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"0 0 %d %d\" width=\"%d\" height=\"%d\" "
             "shape-rendering=\"crispEdges\"><rect width=\"%d\" height=\"%d\" fill=\"#ffffff\"/>"
             "<path d=\"",
             n, n, n * 8, n * 8, n, n);
    std::string svg = head;
    svg += d;
    svg += "\" fill=\"#111827\"/></svg>";
    return svg;
}

// ---------------------------------------------------------------- HTTP 基础

static bool SendAll(SOCKET s, const void* data, size_t len)
{
    const char* p = (const char*)data;
    while (len > 0) {
        const int chunk = (int)std::min<size_t>(len, 1u << 20);
        const int n = send(s, p, chunk, 0);
        if (n <= 0) return false;
        p += n;
        len -= (size_t)n;
    }
    return true;
}

static void SendResponse(SOCKET cs, int code, const char* reason, const std::string& ctype,
                         const std::string& body, const std::string& extra = std::string())
{
    std::string h = "HTTP/1.1 " + std::to_string(code) + " " + reason + "\r\n";
    h += "Content-Type: " + ctype + "\r\n";
    h += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    h += "Cache-Control: no-store\r\n";
    h += "X-Content-Type-Options: nosniff\r\n";
    if (!extra.empty()) h += extra;
    h += "Connection: close\r\n\r\n";
    if (SendAll(cs, h.data(), h.size()) && !body.empty()) SendAll(cs, body.data(), body.size());
}

static void SendJson(SOCKET cs, int code, const char* reason, const std::string& json)
{
    SendResponse(cs, code, reason, "application/json; charset=utf-8", json);
}

static void SendErr(SOCKET cs, int code, const char* reason, const std::string& msgUtf8)
{
    SendJson(cs, code, reason, std::string("{\"ok\":false,\"error\":") + "\"" + msgUtf8 + "\"}");
}

static std::string JsonStr(const std::wstring& w)
{
    const std::string u = WideToUtf8(w);
    std::string o = "\"";
    for (unsigned char c : u) {
        switch (c) {
        case '"':  o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\b': o += "\\b"; break;
        case '\f': o += "\\f"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                snprintf(b, sizeof(b), "\\u%04x", (unsigned)c);
                o += b;
            } else {
                o.push_back((char)c);
            }
        }
    }
    o += "\"";
    return o;
}

// ---------------------------------------------------------------- 文件名与文件操作

// 上传文件名清洗：只保留最后一段、替换非法字符、去尾部空格/点、限制长度
static std::wstring SanitizeFileName(const std::wstring& raw)
{
    std::wstring s;
    for (wchar_t c : raw) {
        if (c == L'\\' || c == L'/') {
            s.clear();                                   // 只留最后一段
        } else if (c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' ||
                   c == L'|' || c < 0x20) {
            s.push_back(L'_');
        } else {
            s.push_back(c);
        }
    }
    while (!s.empty() && (s.back() == L' ' || s.back() == L'.')) s.pop_back();
    if (s.empty() || s == L"." || s == L"..") s = L"未命名文件";
    if (s.size() > 160) {
        const std::wstring ext = ExtOf(s);
        const size_t keep = (ext.size() <= 16 ? ext.size() + 1 : 0);
        const size_t baseLen = 160 - keep;
        if (baseLen > 0) {
            std::wstring cut = s.substr(0, baseLen);
            if (keep) cut += L"." + ext;
            s = cut;
        } else {
            s = s.substr(0, 160);
        }
    }
    return s;
}

// 下载/删除时校验：用户给的必须是单纯文件名，不允许路径成分
static bool SafeExistingName(const std::wstring& raw, std::wstring& out)
{
    if (raw.empty() || raw == L"." || raw == L".." || raw.size() > 250) return false;
    if (raw.find_first_of(L"\\/:*?\"<>|\r\n") != std::wstring::npos) return false;
    if (raw.front() == L' ' || raw.back() == L' ' || raw.back() == L'.') return false;
    out = raw;
    return true;
}

static std::wstring AddNameSuffix(const std::wstring& name, int n)
{
    const size_t dot = name.rfind(L'.');
    const bool hasExt = (dot != std::wstring::npos && dot > 0);
    const std::wstring base = hasExt ? name.substr(0, dot) : name;
    const std::wstring ext = hasExt ? name.substr(dot) : std::wstring();
    return base + L" (" + std::to_wstring(n) + L")" + ext;
}

// 新建唯一文件（CREATE_NEW 原子占位，避免并发上传同名互相覆盖）
static HANDLE OpenUniqueFile(const std::wstring& dir, const std::wstring& name,
                             std::wstring& outName, std::wstring& outPath)
{
    for (int i = 0; i < 500; ++i) {
        const std::wstring cand = (i == 0) ? name : AddNameSuffix(name, i);
        const std::wstring p = dir + L"\\" + cand;
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) {
            outName = cand;
            outPath = p;
            return h;
        }
        const DWORD e = GetLastError();
        if (e != ERROR_FILE_EXISTS && e != ERROR_ALREADY_EXISTS) break;
    }
    return INVALID_HANDLE_VALUE;
}

static std::string MimeFor(const std::wstring& name)
{
    const std::wstring e = ExtOf(name);
    if (e == L"png") return "image/png";
    if (e == L"jpg" || e == L"jpeg") return "image/jpeg";
    if (e == L"gif") return "image/gif";
    if (e == L"webp") return "image/webp";
    if (e == L"bmp") return "image/bmp";
    if (e == L"svg") return "image/svg+xml";
    if (e == L"mp4" || e == L"m4v") return "video/mp4";
    if (e == L"webm") return "video/webm";
    if (e == L"mov") return "video/quicktime";
    if (e == L"mp3") return "audio/mpeg";
    if (e == L"wav") return "audio/wav";
    if (e == L"m4a") return "audio/mp4";
    if (e == L"pdf") return "application/pdf";
    if (e == L"txt" || e == L"md" || e == L"csv" || e == L"log" || e == L"json")
        return "text/plain; charset=utf-8";
    return "application/octet-stream";
}

static bool IsSafeInlineImage(const std::wstring& name)
{
    const std::wstring e = ExtOf(name);
    return e == L"png" || e == L"jpg" || e == L"jpeg" || e == L"gif" || e == L"webp" || e == L"bmp";
}

static std::string AsciiFallbackName(const std::wstring& name)
{
    std::string o;
    for (wchar_t c : name) {
        if (c >= 0x20 && c < 0x7F && c != L'"' && c != L'\\' && c != L'%') o.push_back((char)c);
        else o.push_back('_');
    }
    if (o.empty()) o = "file";
    return o;
}

// ---------------------------------------------------------------- 请求上下文

struct HttpReq {
    std::string method;
    std::string path;
    std::map<std::string, std::string> hdr;
    std::string body;    // 首次 recv 时已读到的请求体（后续由处理器继续 recv）
};

static std::map<std::string, std::string> ParseQuery(const std::string& q)
{
    std::map<std::string, std::string> out;
    size_t pos = 0;
    while (pos <= q.size()) {
        const size_t amp = q.find('&', pos);
        const std::string kv = q.substr(pos, amp == std::string::npos ? std::string::npos : amp - pos);
        if (!kv.empty()) {
            const size_t eq = kv.find('=');
            if (eq == std::string::npos) {
                out[UrlDecode(kv)] = std::string();
            } else {
                out[UrlDecode(kv.substr(0, eq))] = UrlDecode(kv.substr(eq + 1));
            }
        }
        if (amp == std::string::npos) break;
        pos = amp + 1;
    }
    return out;
}

static std::string QGet(const std::map<std::string, std::string>& q, const char* key, const std::string& def = std::string())
{
    auto it = q.find(key);
    return (it == q.end()) ? def : it->second;
}

// ---------------------------------------------------------------- 接口处理

static void HandleUpload(SOCKET cs, const HttpReq& req, const std::map<std::string, std::string>& q)
{
    const std::string side = QGet(q, "side", "recv");
    if (side != "recv" && side != "send") {
        SendErr(cs, 400, "Bad Request", "无效的传输方向");
        return;
    }
    const std::wstring rawName = Utf8ToWide(QGet(q, "name"));
    if (rawName.empty()) {
        SendErr(cs, 400, "Bad Request", "缺少文件名");
        return;
    }
    long long clen = -1;
    auto cl = req.hdr.find("content-length");
    if (cl != req.hdr.end()) clen = strtoll(cl->second.c_str(), nullptr, 10);
    if (clen < 0) {
        SendErr(cs, 411, "Length Required", "上传请求缺少 Content-Length");
        return;
    }
    auto ex = req.hdr.find("expect");
    if (ex != req.hdr.end() && ex->second.find("100-continue") != std::string::npos) {
        const char* cont = "HTTP/1.1 100 Continue\r\n\r\n";
        SendAll(cs, cont, strlen(cont));
    }

    const std::wstring& dir = SideDir(side);
    CreateDirectoryW(dir.c_str(), nullptr);
    const std::wstring safeName = SanitizeFileName(rawName);
    std::wstring finalName, finalPath;
    HANDLE f = OpenUniqueFile(dir, safeName, finalName, finalPath);
    if (f == INVALID_HANDLE_VALUE) {
        SendErr(cs, 500, "Internal Server Error", "无法在目标目录创建文件");
        return;
    }

    long long remaining = clen;
    std::string chunk = req.body;
    size_t off = 0;
    char tmp[65536];
    bool ok = true;
    while (remaining > 0) {
        if (off >= chunk.size()) {
            const int n = recv(cs, tmp, (int)sizeof(tmp), 0);
            if (n <= 0) { ok = false; break; }
            chunk.assign(tmp, (size_t)n);
            off = 0;
        }
        const size_t take = (size_t)std::min<long long>(remaining, (long long)(chunk.size() - off));
        DWORD wrote = 0;
        if (!WriteFile(f, chunk.data() + off, (DWORD)take, &wrote, nullptr) || wrote != take) {
            ok = false;
            break;
        }
        off += take;
        remaining -= (long long)take;
    }
    CloseHandle(f);
    if (!ok || remaining != 0) {
        DeleteFileW(finalPath.c_str());
        SendErr(cs, 500, "Internal Server Error", "文件传输中断");
        return;
    }
    TLog("upload side=" + side + " name=" + WideToUtf8(finalName) + " bytes=" + std::to_string(clen));
    SendJson(cs, 200, "OK", "{\"ok\":true,\"name\":" + JsonStr(finalName) + "}");
}

static void HandleDownload(SOCKET cs, const std::map<std::string, std::string>& q)
{
    const std::string side = QGet(q, "side", "recv");
    if (side != "recv" && side != "send") {
        SendErr(cs, 400, "Bad Request", "无效的传输方向");
        return;
    }
    std::wstring name;
    if (!SafeExistingName(Utf8ToWide(QGet(q, "name")), name)) {
        SendErr(cs, 400, "Bad Request", "无效的文件名");
        return;
    }
    const std::wstring full = SideDir(side) + L"\\" + name;
    const DWORD attr = GetFileAttributesW(full.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        SendErr(cs, 404, "Not Found", "文件不存在");
        return;
    }
    HANDLE f = CreateFileW(full.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) {
        SendErr(cs, 404, "Not Found", "文件无法读取");
        return;
    }
    LARGE_INTEGER sz = {};
    GetFileSizeEx(f, &sz);
    const bool inlineMode = QGet(q, "inline") == "1" && IsSafeInlineImage(name);
    const std::string ctype = MimeFor(name);
    const std::string disp = inlineMode ? "inline" : "attachment";
    std::string h = "HTTP/1.1 200 OK\r\n";
    h += "Content-Type: " + ctype + "\r\n";
    h += "Content-Length: " + std::to_string(sz.QuadPart) + "\r\n";
    h += "Content-Disposition: " + disp + "; filename=\"" + AsciiFallbackName(name) +
         "\"; filename*=UTF-8''" + UrlEncode(WideToUtf8(name)) + "\r\n";
    h += "Cache-Control: no-store\r\n";
    h += "X-Content-Type-Options: nosniff\r\n";
    h += "Connection: close\r\n\r\n";
    if (!SendAll(cs, h.data(), h.size())) { CloseHandle(f); return; }

    std::vector<char> buf(256 * 1024);
    long long left = sz.QuadPart;
    while (left > 0) {
        DWORD got = 0;
        const DWORD want = (DWORD)std::min<long long>(left, (long long)buf.size());
        if (!ReadFile(f, buf.data(), want, &got, nullptr) || got == 0) break;
        if (!SendAll(cs, buf.data(), got)) break;
        left -= got;
    }
    CloseHandle(f);
}

static void HandleList(SOCKET cs)
{
    EnsureRuntimeDirs();
    auto listDir = [](const std::wstring& dir) {
        std::string out = "[";
        struct Ent { std::wstring name; long long size; long long mtime; };
        std::vector<Ent> v;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                if (fd.cFileName[0] == L'.') continue;            // 跳过隐藏/临时文件
                Ent e;
                e.name = fd.cFileName;
                ULARGE_INTEGER sz;
                sz.LowPart = fd.nFileSizeLow;
                sz.HighPart = fd.nFileSizeHigh;
                e.size = (long long)sz.QuadPart;
                ULARGE_INTEGER mt;
                mt.LowPart = fd.ftLastWriteTime.dwLowDateTime;
                mt.HighPart = fd.ftLastWriteTime.dwHighDateTime;
                const long long secs = (long long)(mt.QuadPart / 10000000ULL) - 11644473600LL;
                e.mtime = secs > 0 ? secs : 0;
                v.push_back(e);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        std::sort(v.begin(), v.end(), [](const Ent& a, const Ent& b) {
            if (a.mtime != b.mtime) return a.mtime > b.mtime;
            return a.name < b.name;
        });
        bool first = true;
        for (const Ent& e : v) {
            if (!first) out += ",";
            first = false;
            out += "{\"name\":" + JsonStr(e.name) + ",\"size\":" + std::to_string(e.size) +
                   ",\"mtime\":" + std::to_string(e.mtime) + "}";
        }
        out += "]";
        return out;
    };
    std::string json = "{\"send\":" + listDir(g_sendDir) + ",\"recv\":" + listDir(g_recvDir) +
                       ",\"sendDir\":" + JsonStr(g_sendDir) + ",\"recvDir\":" + JsonStr(g_recvDir) + "}";
    SendJson(cs, 200, "OK", json);
}

static void HandleDelete(SOCKET cs, const std::map<std::string, std::string>& q)
{
    const std::string side = QGet(q, "side", "recv");
    if (side != "recv" && side != "send") {
        SendErr(cs, 400, "Bad Request", "无效的传输方向");
        return;
    }
    std::wstring name;
    if (!SafeExistingName(Utf8ToWide(QGet(q, "name")), name)) {
        SendErr(cs, 400, "Bad Request", "无效的文件名");
        return;
    }
    const std::wstring full = SideDir(side) + L"\\" + name;
    const DWORD attr = GetFileAttributesW(full.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        SendErr(cs, 404, "Not Found", "文件不存在");
        return;
    }
    if (!DeleteFileW(full.c_str())) {
        SetFileAttributesW(full.c_str(), FILE_ATTRIBUTE_NORMAL);
        if (!DeleteFileW(full.c_str())) {
            SendErr(cs, 500, "Internal Server Error", "删除失败（文件可能正被占用）");
            return;
        }
    }
    TLog("delete side=" + side + " name=" + WideToUtf8(name));
    SendJson(cs, 200, "OK", "{\"ok\":true}");
}

static void HandleOpenFolder(SOCKET cs, const std::map<std::string, std::string>& q)
{
    const std::string side = QGet(q, "side", "recv");
    if (side != "recv" && side != "send") {
        SendErr(cs, 400, "Bad Request", "无效的传输方向");
        return;
    }
    const std::wstring& dir = SideDir(side);
    MakeDirs(dir);
    ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    SendJson(cs, 200, "OK", "{\"ok\":true}");
}

// ---------------------------------------------------------------- 页面

static const char* kPageHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1,viewport-fit=cover">
<meta name="color-scheme" content="light">
<title>3A 文件互传</title>
<style>
:root{
  --ink:#0f172a; --ink2:#475569; --ink3:#94a3b8;
  --line:#e5eaf3; --card:#ffffff;
  --brand:#3b6cf6; --brand2:#6a5af9; --ok:#16a34a; --danger:#e11d48;
  --shadow:0 10px 30px rgba(15,23,42,.08), 0 1px 3px rgba(15,23,42,.05);
}
*{box-sizing:border-box}
html,body{margin:0;padding:0}
body{
  font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","Microsoft YaHei","PingFang SC","Hiragino Sans GB",sans-serif;
  color:var(--ink);
  background:
    radial-gradient(1100px 500px at 8% -10%, #dfe9ff 0%, rgba(223,233,255,0) 60%),
    radial-gradient(900px 500px at 105% 0%, #e9e2ff 0%, rgba(233,226,255,0) 55%),
    linear-gradient(180deg,#f3f7ff,#eef2fa);
  min-height:100vh;
  -webkit-font-smoothing:antialiased;
}
.app{max-width:1120px;margin:0 auto;padding:28px 22px 40px}
.top{display:flex;align-items:center;justify-content:space-between;gap:12px;margin-bottom:22px;flex-wrap:wrap}
.brand{display:flex;align-items:center;gap:14px;min-width:0;flex:1 1 auto}
.logo{width:48px;height:48px;border-radius:15px;flex:none;display:grid;place-items:center;
  background:linear-gradient(135deg,var(--brand),var(--brand2));color:#fff;font-size:24px;font-weight:700;
  box-shadow:0 8px 20px rgba(59,108,246,.35)}
h1{font-size:22px;margin:0;letter-spacing:.2px}
.sub{margin:3px 0 0;color:var(--ink2);font-size:13px;overflow-wrap:anywhere}
.pill{display:inline-flex;align-items:center;gap:7px;padding:7px 13px;border-radius:999px;background:#ecfdf3;
  color:#15803d;font-size:12.5px;font-weight:600;border:1px solid #c9f2d9;white-space:nowrap}
.dot{width:7px;height:7px;border-radius:50%;background:var(--ok);box-shadow:0 0 0 3px rgba(22,163,74,.15)}
.grid{display:grid;grid-template-columns:340px minmax(0,1fr);gap:20px;align-items:start}
.card{background:var(--card);border:1px solid var(--line);border-radius:22px;box-shadow:var(--shadow);padding:22px}
h2{font-size:16px;margin:0}
.desc{margin:5px 0 0;color:var(--ink2);font-size:12.5px;line-height:1.55;overflow-wrap:anywhere}
.qr-card{display:flex;flex-direction:column;align-items:center;text-align:center;gap:14px;
  background:linear-gradient(180deg,#ffffff 0%,#f8faff 100%);position:sticky;top:24px}
.qr-wrap{padding:14px;border-radius:20px;background:#fff;border:1px solid var(--line);
  box-shadow:0 6px 18px rgba(59,108,246,.10)}
.qr-wrap img{display:block;width:228px;height:228px;image-rendering:pixelated}
.addr{font-family:ui-monospace,SFMono-Regular,Consolas,monospace;font-size:13px;color:var(--ink);
  background:#f1f5ff;border:1px dashed #c7d5ff;border-radius:10px;padding:8px 12px;word-break:break-all}
.steps{margin:2px 0 0;padding:0;list-style:none;text-align:left;width:100%;display:flex;flex-direction:column;gap:8px}
.steps li{display:flex;gap:9px;align-items:flex-start;font-size:13px;color:var(--ink2);line-height:1.45}
.steps li i{flex:none;width:19px;height:19px;border-radius:50%;background:#eef3ff;color:var(--brand);
  font-style:normal;font-size:11.5px;font-weight:700;display:grid;place-items:center;margin-top:1px}
.hint{margin:0;font-size:11.5px;color:var(--ink3);line-height:1.55}
.col{display:flex;flex-direction:column;gap:20px;min-width:0}
.card-head{display:flex;align-items:flex-start;justify-content:space-between;gap:12px;flex-wrap:wrap}
.card-head>div{min-width:0}
.actions{display:flex;gap:8px;flex-wrap:wrap;align-items:center}
.btn{appearance:none;border:1px solid transparent;border-radius:11px;padding:9px 14px;font-size:13px;font-weight:600;
  cursor:pointer;font-family:inherit;transition:transform .06s ease, background .15s ease, box-shadow .15s ease;
  display:inline-flex;align-items:center;justify-content:center;gap:6px;white-space:nowrap}
.btn:active{transform:scale(.97)}
.btn.primary{background:linear-gradient(135deg,var(--brand),var(--brand2));color:#fff;box-shadow:0 6px 16px rgba(59,108,246,.28)}
.btn.primary:hover{box-shadow:0 8px 20px rgba(59,108,246,.36)}
.btn.ghost{background:#f4f6fb;color:var(--ink2);border-color:var(--line)}
.btn.ghost:hover{background:#eef1f8;color:var(--ink)}
.dropzone{margin-top:14px;border:1.5px dashed #cdd8ec;border-radius:14px;padding:14px;text-align:center;
  color:var(--ink3);font-size:12.5px;background:#fafcff;transition:all .15s ease}
.dropzone.over{border-color:var(--brand);background:#eef4ff;color:var(--brand)}
.dirbar{display:flex;align-items:center;justify-content:space-between;gap:10px;margin-top:16px;flex-wrap:wrap}
.tabs{display:inline-flex;align-items:center;gap:4px;background:#f1f5fb;border:1px solid var(--line);padding:4px;border-radius:12px;max-width:100%}
.tab{appearance:none;border:0;background:transparent;color:var(--ink2);font:inherit;font-size:12.5px;font-weight:600;
  padding:7px 11px;border-radius:9px;cursor:pointer;display:inline-flex;align-items:center;gap:6px;white-space:nowrap;
  transition:background .12s ease,color .12s ease,box-shadow .12s ease}
.tab:hover{color:var(--ink)}
.tab.on{background:#fff;color:var(--brand);box-shadow:0 1px 4px rgba(15,23,42,.12)}
.tab em{font-style:normal;font-size:11px;background:#e2e8f5;color:var(--ink2);border-radius:99px;padding:1px 7px;min-width:20px;text-align:center}
.tab.on em{background:#e7efff;color:var(--brand)}
.savehint{font-size:11.5px;color:var(--ink3);word-break:break-all;overflow-wrap:anywhere}
.files{list-style:none;margin:14px 0 0;padding:0;display:flex;flex-direction:column;gap:8px}
.file{display:flex;align-items:center;gap:12px;padding:10px 12px;border:1px solid var(--line);border-radius:14px;
  background:#fff;transition:border-color .12s ease, background .12s ease}
.file:hover{border-color:#cfdcff;background:#fbfcff}
.fic{flex:none;width:38px;height:38px;border-radius:11px;display:grid;place-items:center;font-size:12px;font-weight:700;color:#fff}
.fic.img{background:linear-gradient(135deg,#22c55e,#0ea5e9)}
.fic.vid{background:linear-gradient(135deg,#f97316,#ec4899)}
.fic.doc{background:linear-gradient(135deg,#3b82f6,#6366f1)}
.fic.zip{background:linear-gradient(135deg,#f59e0b,#d97706)}
.fic.aud{background:linear-gradient(135deg,#8b5cf6,#d946ef)}
.fic.other{background:linear-gradient(135deg,#64748b,#94a3b8)}
.meta{flex:1;min-width:0}
.name{font-size:13.5px;font-weight:600;white-space:nowrap;overflow:hidden;text-overflow:ellipsis}
.name.link{cursor:zoom-in}
.name.link:hover{color:var(--brand);text-decoration:underline}
.sub2{font-size:11.5px;color:var(--ink3);margin-top:3px;display:flex;align-items:center;gap:6px;min-width:0;overflow:hidden}
.subtxt{min-width:0;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.dir{flex:none;display:inline-flex;align-items:center;padding:2px 7px;border-radius:99px;font-size:10.5px;font-weight:700;letter-spacing:.1px}
.dir.recv{background:#e9f9ef;color:#15803d}
.dir.send{background:#eef0ff;color:#5646d8}
.ops{display:flex;gap:6px;flex:none}
.icbtn{appearance:none;border:1px solid var(--line);background:#f8fafc;color:var(--ink2);border-radius:9px;
  padding:6px 10px;font-size:12px;font-weight:600;cursor:pointer;text-decoration:none;font-family:inherit;white-space:nowrap}
.icbtn:hover{background:#eef3ff;border-color:#cfdcff;color:var(--brand)}
.icbtn.danger:hover{background:#fff1f2;border-color:#fecdd3;color:var(--danger)}
.empty{padding:26px 10px;text-align:center;color:var(--ink3);font-size:13px;border:1px dashed var(--line);border-radius:14px;line-height:1.6}
.xfer{display:flex;flex-direction:column;gap:8px;margin-top:12px}
.xrow{border:1px solid #dbe6ff;background:#f5f9ff;border-radius:12px;padding:9px 12px}
.xrow .xt{display:flex;justify-content:space-between;gap:10px;font-size:12.5px;color:var(--ink2);margin-bottom:6px}
.xrow .xt b{font-weight:600;color:var(--ink);overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.xrow .xt span{flex:none;color:var(--brand);font-weight:600}
.bar{height:5px;border-radius:99px;background:#e2ebff;overflow:hidden}
.bar i{display:block;height:100%;width:0;border-radius:99px;background:linear-gradient(90deg,var(--brand),var(--brand2));transition:width .12s linear}
.xrow.bad{border-color:#fecdd3;background:#fff5f6}
.xrow.bad .xt span{color:var(--danger)}
.xrow.bad .bar i{background:var(--danger)}
footer{text-align:center;color:var(--ink3);font-size:11.5px;margin-top:26px}
.lightbox{position:fixed;inset:0;background:rgba(10,15,30,.86);display:none;align-items:center;justify-content:center;z-index:50;padding:24px}
.lightbox.on{display:flex}
.lightbox img{max-width:100%;max-height:100%;border-radius:12px;box-shadow:0 20px 60px rgba(0,0,0,.5);background:#fff}
.lightbox button{position:absolute;top:18px;right:22px;width:38px;height:38px;border-radius:50%;border:0;
  background:rgba(255,255,255,.16);color:#fff;font-size:22px;cursor:pointer;line-height:1}
.toast{position:fixed;left:50%;bottom:26px;transform:translate(-50%,18px);background:#0f172a;color:#fff;
  padding:10px 18px;border-radius:999px;font-size:13px;opacity:0;pointer-events:none;transition:all .2s ease;z-index:60;
  max-width:calc(100vw - 40px);white-space:nowrap;overflow:hidden;text-overflow:ellipsis;box-shadow:0 10px 30px rgba(0,0,0,.25)}
.toast.on{opacity:.95;transform:translate(-50%,0)}
@media (max-width: 860px){
  .app{padding:16px 14px 30px}
  .top{margin-bottom:14px}
  .logo{width:42px;height:42px;border-radius:13px;font-size:21px}
  h1{font-size:19px}
  .pill{padding:6px 11px;font-size:12px}
  .grid{grid-template-columns:1fr;gap:14px}
  .col{width:100%;min-width:0}
  .qr-card{display:none}
  .pill{display:none}
  .top{flex-wrap:nowrap}
  .brand{flex:1 1 auto}
  .card-head>div{flex:1 1 100%}
  .card-head .actions{width:100%}
  .card-head .actions .btn{flex:1 1 auto}
  .pc-only{display:none !important}
  .card{width:100%;min-width:0;padding:16px;border-radius:18px}
  .btn{padding:10px 14px;font-size:14px}
  .dropzone{display:none}
  .name{font-size:14px}
  .icbtn{padding:8px 11px;font-size:13px}
  .dirbar{align-items:stretch;gap:8px;width:100%;min-width:0}
  .tabs{width:100%;max-width:100%;justify-content:flex-start;overflow-x:auto;scrollbar-width:none;-webkit-overflow-scrolling:touch}
  .tabs::-webkit-scrollbar{display:none}
  .tab{flex:1 0 auto;justify-content:center;padding:8px 6px;font-size:11.5px;gap:4px}
  .tab em{padding:1px 5px;min-width:17px;font-size:10px}
  .savehint{width:100%;max-width:100%}
  .file{width:100%;min-width:0;gap:10px;padding:9px 10px}
  .fic{width:34px;height:34px;border-radius:10px;font-size:11px}
  footer{margin-top:18px}
}
</style>
</head>
<body>
<div class="app">
  <header class="top">
    <div class="brand">
      <div class="logo">&#8644;</div>
      <div>
        <h1 data-zh="3A 文件互传" data-en="3A File Transfer">3A 文件互传</h1>
        <p class="sub" id="subtitle">同一 Wi-Fi 下，手机与电脑直接互传</p>
      </div>
    </div>
    <span class="pill"><span class="dot"></span><span data-zh="互传已开启" data-en="Transfer is on">互传已开启</span></span>
  </header>

  <main class="grid">
    <section class="card qr-card">
      <h2 data-zh="手机扫码互传" data-en="Scan with your phone">手机扫码互传</h2>
      <div class="qr-wrap"><img id="qrImg" alt="手机扫码二维码"></div>
      <div class="addr" id="addr">__PHONEURL__</div>
      <button class="btn ghost" id="copyBtn" type="button" data-zh="复制地址" data-en="Copy Address">复制地址</button>
      <ol class="steps">
        <li><i>1</i><span data-zh="手机和电脑连接同一个 Wi-Fi" data-en="Connect your phone and PC to the same Wi-Fi">手机和电脑连接同一个 Wi-Fi</span></li>
        <li><i>2</i><span data-zh="用手机相机或微信「扫一扫」扫描二维码" data-en="Scan the QR code with your phone camera or WeChat">用手机相机或微信「扫一扫」扫描二维码</span></li>
        <li><i>3</i><span data-zh="在手机页面选文件发给电脑，电脑发来的文件也在「传输」里直接下载" data-en="Choose files on your phone to send to the PC, and download PC files from the same Transfer list">在手机页面选文件发给电脑，电脑发来的文件也在「传输」里直接下载</span></li>
      </ol>
      <p class="hint" data-zh="打不开？请确认手机与电脑在同一局域网；首次使用时若 Windows 防火墙弹窗，请点「允许访问」。" data-en="Cannot open it? Make sure both devices are on the same network. If Windows Firewall asks on first use, click Allow access.">打不开？请确认手机与电脑在同一局域网；首次使用时若 Windows 防火墙弹窗，请点「允许访问」。</p>
    </section>

    <div class="col">
      <section class="card transfer-card">
        <div class="card-head">
          <div>
            <h2 data-zh="传输" data-en="Transfer">传输</h2>
            <p class="desc" id="transferDesc">手机上传和电脑发送的文件都在这里：手机上传保存在电脑，添加的文件可让手机下载。</p>
          </div>
          <div class="actions">
            <button class="btn primary" id="pickBtn" type="button">&#65291; 添加文件发给手机</button>
            <button class="btn ghost pc-only" id="openRecvBtn" type="button">打开接收文件夹</button>
          </div>
        </div>
        <div class="dropzone pc-only" id="dropZone">把文件拖到这里，添加给手机下载</div>
        <div class="dirbar">
          <div class="tabs" role="tablist" aria-label="传输方向">
            <button class="tab on" data-filter="all" type="button" role="tab"><span data-zh="全部" data-en="All">全部</span><em id="cntAll">0</em></button>
            <button class="tab" data-filter="recv" type="button" role="tab"><span data-zh="手机 → 电脑" data-en="Phone → PC">手机 → 电脑</span><em id="cntRecv">0</em></button>
            <button class="tab" data-filter="send" type="button" role="tab"><span data-zh="电脑 → 手机" data-en="PC → Phone">电脑 → 手机</span><em id="cntSend">0</em></button>
          </div>
          <span class="savehint" id="saveHint"></span>
        </div>
        <div class="xfer" id="xfer"></div>
        <ul class="files" id="files"></ul>
      </section>
    </div>
  </main>

  <footer data-zh="3A 动态桌面 · 文件互传 · 只在局域网内可用，传输不经过外网" data-en="3A Dynamic Desktop · File Transfer · Works on your local network only, never over the internet">3A 动态桌面 · 文件互传 · 只在局域网内可用，传输不经过外网</footer>
</div>

<div class="lightbox" id="lightbox">
  <img id="lightboxImg" alt="">
  <button id="lightboxClose" type="button" aria-label="关闭">&#215;</button>
</div>
<div class="toast" id="toast"></div>
<input type="file" id="filePick" multiple hidden>

<script>
(function(){
  'use strict';

  var TOKEN = "__TOKEN__";
  var PHONE_URL = "__PHONEURL__";
  var EN = "__LANGEN__" === "1";
  function L(zh, en){ return EN ? en : zh; }
  function $(id){ return document.getElementById(id); }

  function localizeStatic(){
    var els = document.querySelectorAll('[data-zh]');
    for (var i = 0; i < els.length; i++){
      var e = els[i];
      e.textContent = EN ? e.getAttribute('data-en') : e.getAttribute('data-zh');
    }
    document.documentElement.lang = EN ? 'en' : 'zh-CN';
    document.title = EN ? '3A File Transfer' : '3A 文件互传';
    var lc = $('lightboxClose');
    if (lc) lc.setAttribute('aria-label', EN ? 'Close' : '关闭');
  }
  localizeStatic();

  var isPhoneUA = /Android|iPhone|iPad|iPod|Mobile|HarmonyOS|OpenHarmony/i.test(navigator.userAgent);
  var isTouch = (navigator.maxTouchPoints || 0) > 0;
  var isPhone = isPhoneUA || (isTouch && window.innerWidth < 1024);
  var isMobile = isPhone || window.innerWidth < 860;
  var SEND_SIDE = isPhone ? 'recv' : 'send';
  var filter = 'all';

  function api(p){
    return p + (p.indexOf('?') >= 0 ? '&' : '?') + 't=' + encodeURIComponent(TOKEN);
  }
  function toast(msg){
    var t = $('toast');
    t.textContent = msg;
    t.classList.add('on');
    clearTimeout(toast._tm);
    toast._tm = setTimeout(function(){ t.classList.remove('on'); }, 2600);
  }
  function fmtSize(n){
    if (n < 1024) return n + ' B';
    var u = ['KB','MB','GB','TB'], i = -1;
    do { n /= 1024; i++; } while (n >= 1024 && i < u.length - 1);
    return (n >= 100 ? n.toFixed(0) : n >= 10 ? n.toFixed(1) : n.toFixed(2)) + ' ' + u[i];
  }
  function fmtTime(sec){
    if (!sec) return '';
    var d = new Date(sec * 1000), now = new Date();
    var pad = function(x){ return x < 10 ? '0' + x : '' + x; };
    var hm = pad(d.getHours()) + ':' + pad(d.getMinutes());
    if (d.toDateString() === now.toDateString()) return L('今天 ', 'Today ') + hm;
    return EN ? ((d.getMonth() + 1) + '/' + d.getDate() + ' ' + hm) : ((d.getMonth() + 1) + '月' + d.getDate() + '日 ' + hm);
  }
  function extOf(name){
    var i = name.lastIndexOf('.');
    return i > 0 ? name.slice(i + 1).toLowerCase() : '';
  }
  var IMG = /^(png|jpe?g|gif|webp|bmp)$/;
  var VID = /^(mp4|mov|mkv|avi|wmv|flv|webm|m4v|3gp|ts)$/;
  var DOC = /^(pdf|docx?|xlsx?|pptx?|txt|md|csv|rtf|wps|et|dps)$/;
  var ZIP = /^(zip|rar|7z|tar|gz|bz2|xz)$/;
  var AUD = /^(mp3|wav|flac|aac|m4a|ogg|wma|ape)$/;
  function badgeOf(name){
    var e = extOf(name);
    if (IMG.test(e)) return { cls: 'img', label: L('图', 'IMG') };
    if (VID.test(e)) return { cls: 'vid', label: L('视', 'VID') };
    if (DOC.test(e)) return { cls: 'doc', label: L('文', 'DOC') };
    if (ZIP.test(e)) return { cls: 'zip', label: L('压', 'ZIP') };
    if (AUD.test(e)) return { cls: 'aud', label: L('音', 'AUD') };
    return { cls: 'other', label: L('档', 'FILE') };
  }
  function isImg(name){ return IMG.test(extOf(name)); }
  function sideLabel(side){
    return side === 'recv' ? L('手机 → 电脑', 'Phone → PC') : L('电脑 → 手机', 'PC → Phone');
  }

  var state = { send: [], recv: [], sendDir: '', recvDir: '' };
  var lastSig = '';

  function updateChrome(){
    $('subtitle').textContent = isPhone
      ? L('选择文件发给电脑，或下载电脑发来的文件', 'Choose files to send to your PC, or download files from your PC')
      : L('同一 Wi-Fi 下，手机与电脑直接互传', 'Phone and PC transfer files directly on the same Wi-Fi');
    $('transferDesc').textContent = isPhone
      ? L('选择文件直接发给电脑；电脑发来的文件也在下面，点「下载」即可保存到手机。', 'Pick files to send straight to your PC; files from your PC also appear below — tap Download to save.')
      : L('手机上传和电脑发送的文件都汇总在这里：手机上传保存在电脑，添加的文件可让手机下载。', 'Phone uploads and PC sends are in one list: incoming files are saved on your PC, and added files can be downloaded on your phone.');
    $('pickBtn').textContent = isPhone
      ? L('＋ 选择文件发给电脑', '+ Choose Files for PC')
      : L('＋ 添加文件发给手机', '+ Add Files for Phone');
    $('dropZone').textContent = L('把文件拖到这里，添加给手机下载', 'Drag files here to add them for your phone to download');
    $('openRecvBtn').textContent = L('打开接收文件夹', 'Open Received Folder');
  }

  function combinedItems(){
    var all = [];
    (state.recv || []).forEach(function(it){
      var c = {};
      for (var k in it) if (Object.prototype.hasOwnProperty.call(it, k)) c[k] = it[k];
      c._side = 'recv';
      all.push(c);
    });
    (state.send || []).forEach(function(it){
      var c = {};
      for (var k in it) if (Object.prototype.hasOwnProperty.call(it, k)) c[k] = it[k];
      c._side = 'send';
      all.push(c);
    });
    all.sort(function(a, b){ return (b.mtime || 0) - (a.mtime || 0); });
    return all;
  }

  function renderList(items){
    var ul = $('files');
    ul.textContent = '';
    if (!items.length){
      var li0 = document.createElement('li');
      li0.className = 'empty';
      if (filter === 'all'){
        li0.textContent = isPhone
          ? L('还没有文件，点上方「选择文件发给电脑」开始传输', 'No files yet. Tap “Choose Files for PC” above to start.')
          : L('还没有文件，点上方「添加文件发给手机」，或用手机扫码上传', 'No files yet. Add files for your phone above, or scan the QR code with your phone.');
      } else if (filter === 'recv'){
        li0.textContent = isPhone
          ? L('还没有文件，选择文件发给电脑试试', 'No files yet. Choose some files to send to your PC.')
          : L('还没有手机发来的文件', 'No files from your phone yet.');
      } else {
        li0.textContent = isPhone
          ? L('电脑还没有发来文件', 'No files from your PC yet.')
          : L('还没有发给手机的文件', 'No files for your phone yet.');
      }
      ul.appendChild(li0);
      return;
    }
    for (var i = 0; i < items.length; i++){
      var it = items[i];
      var side = it._side;
      var li = document.createElement('li');
      li.className = 'file';
      var b = badgeOf(it.name);
      var ic = document.createElement('span');
      ic.className = 'fic ' + b.cls;
      ic.textContent = b.label;
      var meta = document.createElement('div');
      meta.className = 'meta';
      var nm = document.createElement('div');
      nm.className = 'name';
      nm.textContent = it.name;
      nm.title = it.name;
      var sub = document.createElement('div');
      sub.className = 'sub2';
      var chip = document.createElement('span');
      chip.className = 'dir ' + side;
      chip.textContent = sideLabel(side);
      sub.appendChild(chip);
      var st = document.createElement('span');
      st.className = 'subtxt';
      st.textContent = fmtSize(it.size) + (it.mtime ? ' · ' + fmtTime(it.mtime) : '');
      sub.appendChild(st);
      meta.appendChild(nm);
      meta.appendChild(sub);
      var ops = document.createElement('div');
      ops.className = 'ops';
      if (isImg(it.name)){
        nm.classList.add('link');
        nm.addEventListener('click', function(name, s){ return function(){ openPreview(s, name); }; }(it.name, side));
      }
      if (side === 'send'){
        var a = document.createElement('a');
        a.className = 'icbtn';
        a.textContent = L('下载', 'Download');
        a.href = api('/api/download?side=' + side + '&name=' + encodeURIComponent(it.name));
        a.setAttribute('download', it.name);
        ops.appendChild(a);
      }
      var del = document.createElement('button');
      del.className = 'icbtn danger';
      del.type = 'button';
      del.textContent = L('删除', 'Delete');
      del.addEventListener('click', function(name, s){ return function(){ removeItem(s, name); }; }(it.name, side));
      ops.appendChild(del);
      li.appendChild(ic);
      li.appendChild(meta);
      li.appendChild(ops);
      ul.appendChild(li);
    }
  }

  function render(){
    var all = combinedItems();
    var rc = (state.recv || []).length, sc = (state.send || []).length;
    $('cntAll').textContent = String(rc + sc);
    $('cntRecv').textContent = String(rc);
    $('cntSend').textContent = String(sc);
    var items = filter === 'all' ? all : all.filter(function(it){ return it._side === filter; });
    renderList(items);
  }

  function loadList(){
    return fetch(api('/api/list'), { cache: 'no-store' }).then(function(r){
      if (!r.ok) throw new Error('HTTP ' + r.status);
      return r.json();
    }).then(function(j){
      state.send = j.send || [];
      state.recv = j.recv || [];
      state.sendDir = j.sendDir || '';
      state.recvDir = j.recvDir || '';
      if (state.recvDir){
        $('saveHint').textContent = isPhone
          ? L('电脑接收目录：', 'Saved on PC: ') + state.recvDir
          : L('接收目录：', 'Received folder: ') + state.recvDir;
      }
      var sig = JSON.stringify([state.send, state.recv]);
      if (sig !== lastSig){
        lastSig = sig;
        render();
      }
    }).catch(function(){});
  }

  function refresh(force){
    if (force) lastSig = '';
    return loadList();
  }

  /* ---- 上传（XHR 以便显示进度） ---- */
  function xferRow(name){
    var box = $('xfer');
    var row = document.createElement('div');
    row.className = 'xrow';
    var xt = document.createElement('div');
    xt.className = 'xt';
    var b = document.createElement('b');
    b.textContent = name;
    var sp = document.createElement('span');
    sp.textContent = L('准备上传…', 'Preparing…');
    xt.appendChild(b); xt.appendChild(sp);
    var bar = document.createElement('div');
    bar.className = 'bar';
    var fill = document.createElement('i');
    bar.appendChild(fill);
    row.appendChild(xt); row.appendChild(bar);
    box.insertBefore(row, box.firstChild);
    return {
      progress: function(p){
        fill.style.width = Math.round(p * 100) + '%';
        sp.textContent = Math.round(p * 100) + '%';
      },
      finish: function(ok, msg){
        if (ok){
          sp.textContent = msg || L('完成', 'Done');
          if (row.parentNode) row.parentNode.removeChild(row);
        } else {
          row.classList.add('bad');
          sp.textContent = msg || L('失败', 'Failed');
          fill.style.width = '100%';
          setTimeout(function(){ if (row.parentNode) row.parentNode.removeChild(row); }, 4000);
        }
      }
    };
  }

  function uploadOne(side, file){
    var row = xferRow(file.name);
    var xhr = new XMLHttpRequest();
    xhr.open('PUT', api('/api/upload?side=' + side + '&name=' + encodeURIComponent(file.name)));
    xhr.upload.onprogress = function(e){
      if (e.lengthComputable && e.total > 0) row.progress(e.loaded / e.total);
    };
    xhr.onload = function(){
      var r = {};
      try { r = JSON.parse(xhr.responseText || '{}'); } catch (e) {}
      if (xhr.status === 200 && r.ok){
        row.finish(true);
        toast(side === 'recv'
          ? (L('已发送到电脑：', 'Sent to PC: ') + (r.name || file.name))
          : (L('已添加给手机：', 'Added for your phone: ') + (r.name || file.name)));
      } else {
        row.finish(false, r.error || (L('失败 ', 'Failed ') + xhr.status));
        toast(L('上传失败：', 'Upload failed: ') + file.name);
      }
      refresh(true);
    };
    xhr.onerror = function(){
      row.finish(false, L('网络中断', 'Network interrupted'));
      toast(L('上传失败：', 'Upload failed: ') + file.name);
    };
    xhr.send(file);
  }

  function uploadFiles(side, files){
    if (!files || !files.length) return;
    for (var i = 0; i < files.length; i++) uploadOne(side, files[i]);
  }

  function removeItem(side, name){
    if (!window.confirm(L('删除「' + name + '」？此操作不可恢复。', 'Delete “' + name + '”? This cannot be undone.'))) return;
    fetch(api('/api/item?side=' + side + '&name=' + encodeURIComponent(name)), { method: 'DELETE' })
      .then(function(r){ return r.json(); })
      .then(function(j){
        if (j.ok) { toast(L('已删除：', 'Deleted: ') + name); refresh(true); }
        else toast(j.error || L('删除失败', 'Delete failed'));
      }).catch(function(){ toast(L('删除失败', 'Delete failed')); });
  }

  function openPreview(side, name){
    $('lightboxImg').src = api('/api/download?side=' + side + '&name=' + encodeURIComponent(name) + '&inline=1');
    $('lightbox').classList.add('on');
  }
  function closePreview(){
    $('lightbox').classList.remove('on');
    $('lightboxImg').removeAttribute('src');
  }

  function openFolder(side){
    fetch(api('/api/open?side=' + side), { method: 'POST' }).then(function(r){
      if (!r.ok) toast(L('打开文件夹失败', 'Failed to open folder'));
    }).catch(function(){ toast(L('打开文件夹失败', 'Failed to open folder')); });
  }

  function bindDrop(zone, side){
    if (!zone) return;
    var depth = 0;
    zone.addEventListener('dragenter', function(e){ e.preventDefault(); depth++; zone.classList.add('over'); });
    zone.addEventListener('dragover', function(e){ e.preventDefault(); e.dataTransfer.dropEffect = 'copy'; });
    zone.addEventListener('dragleave', function(e){
      e.preventDefault();
      depth = Math.max(0, depth - 1);
      if (!depth) zone.classList.remove('over');
    });
    zone.addEventListener('drop', function(e){
      e.preventDefault();
      depth = 0;
      zone.classList.remove('over');
      if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files.length)
        uploadFiles(side, e.dataTransfer.files);
    });
  }

  function fallbackCopy(text){
    var ta = document.createElement('textarea');
    ta.value = text;
    ta.style.position = 'fixed'; ta.style.left = '-9999px';
    document.body.appendChild(ta);
    ta.select();
    try { document.execCommand('copy'); } catch (e) {}
    document.body.removeChild(ta);
  }

  /* ---- 初始化 ---- */
  updateChrome();
  if (isMobile) document.body.classList.add('mobile');
  if (!isMobile){
    $('qrImg').src = api('/qr.svg');
    $('addr').textContent = PHONE_URL;
    $('copyBtn').addEventListener('click', function(){
      var done = function(){ toast(L('地址已复制', 'Address copied')); };
      if (navigator.clipboard && navigator.clipboard.writeText){
        navigator.clipboard.writeText(PHONE_URL).then(done, function(){ fallbackCopy(PHONE_URL); done(); });
      } else {
        fallbackCopy(PHONE_URL); done();
      }
    });
  }

  var tabEls = document.querySelectorAll('.tab');
  for (var ti = 0; ti < tabEls.length; ti++){
    (function(tab){
      tab.addEventListener('click', function(){
        filter = tab.getAttribute('data-filter') || 'all';
        for (var j = 0; j < tabEls.length; j++)
          tabEls[j].classList.toggle('on', tabEls[j] === tab);
        render();
      });
    })(tabEls[ti]);
  }

  $('pickBtn').addEventListener('click', function(){ $('filePick').click(); });
  $('filePick').addEventListener('change', function(){
    uploadFiles(SEND_SIDE, this.files);
    this.value = '';
  });
  $('openRecvBtn').addEventListener('click', function(){ openFolder('recv'); });
  $('lightbox').addEventListener('click', function(e){ if (e.target === $('lightbox') || e.target === $('lightboxClose')) closePreview(); });
  document.addEventListener('keydown', function(e){ if (e.key === 'Escape') closePreview(); });

  bindDrop($('dropZone'), SEND_SIDE);

  refresh(true);
  setInterval(function(){ loadList(); }, 1500);
})();
</script>
</body>
</html>)HTML";

static void SendPage(SOCKET cs)
{
    std::string phoneUrl = "http://" + WideToUtf8(g_lanIp) + ":" + std::to_string(g_port) + "/?t=" + g_token;
    std::string html = kPageHtml;
    html = ReplaceAll(html, "__TOKEN__", g_token);
    html = ReplaceAll(html, "__PHONEURL__", phoneUrl);
    html = ReplaceAll(html, "__LANGEN__", (g_uiLang == 1) ? "1" : "0");
    SendResponse(cs, 200, "OK", "text/html; charset=utf-8", html);
}

// ---------------------------------------------------------------- 连接处理

static void HandleClient(SOCKET cs)
{
    DWORD tv = 20000;
    setsockopt(cs, SOL_SOCKET, SO_RCVTIMEO, (const char*)&tv, sizeof(tv));
    setsockopt(cs, SOL_SOCKET, SO_SNDTIMEO, (const char*)&tv, sizeof(tv));

    std::string raw;
    char tmp[8192];
    size_t hdrEnd = std::string::npos;
    while (raw.size() < 64 * 1024) {
        const int n = recv(cs, tmp, (int)sizeof(tmp), 0);
        if (n <= 0) break;
        raw.append(tmp, (size_t)n);
        hdrEnd = raw.find("\r\n\r\n");
        if (hdrEnd != std::string::npos) break;
    }
    if (hdrEnd == std::string::npos) {
        closesocket(cs);
        return;
    }

    const std::string head = raw.substr(0, hdrEnd);
    HttpReq req;
    req.body = raw.substr(hdrEnd + 4);

    const size_t lineEnd = head.find("\r\n");
    const std::string line = head.substr(0, lineEnd == std::string::npos ? head.size() : lineEnd);
    const size_t sp1 = line.find(' ');
    const size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) {
        closesocket(cs);
        return;
    }
    req.method = line.substr(0, sp1);
    const std::string target = line.substr(sp1 + 1, sp2 - sp1 - 1);

    if (lineEnd != std::string::npos) {
        size_t pos = lineEnd + 2;
        while (pos < head.size()) {
            const size_t e = head.find("\r\n", pos);
            const std::string l = head.substr(pos, e == std::string::npos ? std::string::npos : e - pos);
            pos = (e == std::string::npos) ? head.size() : e + 2;
            const size_t colon = l.find(':');
            if (colon == std::string::npos) continue;
            std::string k = l.substr(0, colon);
            for (char& ch : k) ch = (char)tolower((unsigned char)ch);
            size_t vs = colon + 1;
            while (vs < l.size() && (l[vs] == ' ' || l[vs] == '\t')) ++vs;
            std::string v = l.substr(vs);
            while (!v.empty() && (v.back() == ' ' || v.back() == '\t')) v.pop_back();
            req.hdr[k] = v;
        }
    }

    std::string query;
    const size_t qm = target.find('?');
    if (qm == std::string::npos) {
        req.path = target;
    } else {
        req.path = target.substr(0, qm);
        query = target.substr(qm + 1);
    }
    const std::map<std::string, std::string> q = ParseQuery(query);

    bool tokenOk = false;
    auto qt = q.find("t");
    if (qt != q.end() && qt->second == g_token) tokenOk = true;
    auto ht = req.hdr.find("x-token");
    if (ht != req.hdr.end() && ht->second == g_token) tokenOk = true;

    if (req.path == "/favicon.ico") {
        SendResponse(cs, 204, "No Content", "image/x-icon", std::string());
    } else if (req.method == "GET" && (req.path == "/" || req.path == "/index.html" || req.path == "/m")) {
        if (!tokenOk) {
            SendResponse(cs, 403, "Forbidden", "text/html; charset=utf-8",
                         (g_uiLang == 1) ?
                         "<!doctype html><meta charset=\"utf-8\"><title>3A File Transfer</title>"
                         "<body style=\"font-family:sans-serif;padding:40px;text-align:center;color:#334155\">"
                         "<h2>QR code expired</h2><p>Reopen File Transfer on your PC and scan the new QR code.</p></body>"
                         :
                         "<!doctype html><meta charset=\"utf-8\"><title>3A 文件互传</title>"
                         "<body style=\"font-family:sans-serif;padding:40px;text-align:center;color:#334155\">"
                         "<h2>二维码已失效</h2><p>请在电脑上重新打开「文件互传」面板，用最新的二维码扫码。</p></body>");
        } else {
            SendPage(cs);
        }
    } else if (req.method == "GET" && req.path == "/qr.svg") {
        if (!tokenOk) {
            SendErr(cs, 403, "Forbidden", "二维码已失效");
        } else {
            const std::string phoneUrl = "http://" + WideToUtf8(g_lanIp) + ":" + std::to_string(g_port) + "/?t=" + g_token;
            SendResponse(cs, 200, "OK", "image/svg+xml", QrSvg(phoneUrl));
        }
    } else if (req.method == "GET" && req.path == "/api/list") {
        if (!tokenOk) SendErr(cs, 403, "Forbidden", "二维码已失效，请重新打开互传面板");
        else HandleList(cs);
    } else if (req.method == "PUT" && req.path == "/api/upload") {
        if (!tokenOk) SendErr(cs, 403, "Forbidden", "二维码已失效，请重新打开互传面板");
        else HandleUpload(cs, req, q);
    } else if (req.method == "GET" && req.path == "/api/download") {
        if (!tokenOk) SendErr(cs, 403, "Forbidden", "二维码已失效，请重新打开互传面板");
        else HandleDownload(cs, q);
    } else if (req.method == "DELETE" && req.path == "/api/item") {
        if (!tokenOk) SendErr(cs, 403, "Forbidden", "二维码已失效，请重新打开互传面板");
        else HandleDelete(cs, q);
    } else if (req.method == "POST" && req.path == "/api/open") {
        if (!tokenOk) SendErr(cs, 403, "Forbidden", "二维码已失效，请重新打开互传面板");
        else HandleOpenFolder(cs, q);
    } else {
        SendErr(cs, 404, "Not Found", "页面不存在");
    }
    closesocket(cs);
}

static void ListenLoop()
{
    while (g_running.load()) {
        SOCKET c = accept(g_listen, nullptr, nullptr);
        if (c == INVALID_SOCKET) {
            if (!g_running.load()) break;
            Sleep(10);
            continue;
        }
        std::thread(HandleClient, c).detach();
    }
}

// ---------------------------------------------------------------- 启动 / 停止

static bool StartLocked(std::wstring* err)
{
    if (g_started) return true;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        if (err) *err = L"网络组件初始化失败";
        return false;
    }
    g_lanIp = PickLanIp();
    if (g_lanIp.empty()) {
        WSACleanup();
        if (err) *err = L"没有找到可用的局域网地址，请先连接 Wi-Fi 或网线";
        return false;
    }
    g_token = MakeToken();

    // 目录：手机 → 电脑直接落地在「下载\3A互传」；电脑 → 手机放程序发送区
    const std::wstring downloads = KnownFolderPath(FOLDERID_Downloads, L"USERPROFILE", L"\\Downloads");
    const std::wstring local = KnownFolderPath(FOLDERID_LocalAppData, L"LOCALAPPDATA", L"");
    g_recvDir = downloads + L"\\3A互传";
    g_sendDir = local + L"\\3A Wall Motion\\transfer\\send";
    EnsureRuntimeDirs();

    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        WSACleanup();
        if (err) *err = L"创建网络套接字失败";
        return false;
    }

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    bool bound = false;
    for (int attempt = 0; attempt < 2; ++attempt) {
        addr.sin_port = htons((u_short)(attempt == 0 ? kPrefPort : 0));
        if (bind(s, (sockaddr*)&addr, sizeof(addr)) == 0) {
            bound = true;
            break;
        }
    }
    if (!bound) {
        closesocket(s);
        WSACleanup();
        if (err) *err = L"本地端口监听失败";
        return false;
    }
    int alen = sizeof(addr);
    if (getsockname(s, (sockaddr*)&addr, &alen) != 0) {
        closesocket(s);
        WSACleanup();
        if (err) *err = L"无法获取监听端口";
        return false;
    }
    g_port = ntohs(addr.sin_port);
    if (listen(s, 16) == SOCKET_ERROR) {
        closesocket(s);
        WSACleanup();
        if (err) *err = L"端口监听失败（可能被防火墙拦截）";
        return false;
    }

    g_listen = s;
    g_started = true;
    g_running.store(true);
    std::thread(ListenLoop).detach();

    TLog("server started port=" + std::to_string(g_port) + " lan=" + WideToUtf8(g_lanIp) +
         " recv=" + WideToUtf8(g_recvDir) + " send=" + WideToUtf8(g_sendDir));
    return true;
}

}  // namespace

namespace transfer {

bool OpenPanel(std::wstring* err)
{
    std::string url;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (!g_started) {
            std::wstring e;
            if (!StartLocked(&e)) {
                if (err) *err = e;
                TLog("start failed: " + WideToUtf8(e));
                return false;
            }
        }
        url = "http://127.0.0.1:" + std::to_string(g_port) + "/?t=" + g_token;
    }
    TLog("open browser url=" + url);
    const std::wstring wurl = Utf8ToWide(url);
    HINSTANCE r = ShellExecuteW(nullptr, L"open", wurl.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    if ((INT_PTR)r <= 32) {
        ShellExecuteW(nullptr, L"open", L"rundll32.exe",
                      (L"url.dll,FileProtocolHandler " + wurl).c_str(), nullptr, SW_SHOWNORMAL);
    }
    return true;
}

bool Running()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_started;
}

int Port()
{
    std::lock_guard<std::mutex> lk(g_mu);
    return g_started ? g_port : 0;
}

std::wstring PhoneUrl()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_started) return std::wstring();
    return Utf8ToWide("http://" + WideToUtf8(g_lanIp) + ":" + std::to_string(g_port) + "/?t=" + g_token);
}

void Shutdown()
{
    std::lock_guard<std::mutex> lk(g_mu);
    if (!g_started) return;
    g_running.store(false);
    if (g_listen != INVALID_SOCKET) {
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
    }
    g_started = false;
    TLog("server stopped");
}

}  // namespace transfer

