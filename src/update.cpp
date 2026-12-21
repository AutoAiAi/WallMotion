// update.cpp —— 「关于」里的软件更新：检查官网版本 + 多线程分段下载 + 断点续传 + 自替换重启
//
// 参考 AiPhoto 的下载思路（换源 / 断点续传）与全能看图王 updater.cpp 的实现：
//   · 探测：GET Range: bytes=0-0 → 206 Content-Range 里拿总大小，是否支持 Range，Last-Modified
//   · 下载：按 Range 切块（128KB~4MB），8 个线程并发抢块，各自写到同一个 .part 文件的对应偏移
//   · 断点续传：每块已落盘字节记在 .part.state（.tmp 原子替换）；取消 / 断网 / 重启程序后
//     再点下载会从已下载的位置接着下（服务器不支持 Range 时退回单连接续传）
//   · 完成后校验 PE 头（MZ）与总大小，再把 .part 改名成正式文件
//   · 「立即更新」：启动新 exe 的 --apply-update 模式 → 等旧进程退出 → 覆盖旧 exe → 重启

#include "update.h"
#include <wininet.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdarg>
#include <vector>
#include <deque>

namespace wmupd {

static const wchar_t* kAgent = L"WallMotion-Updater/1.0";

std::wstring UpdatesDir()
{
    wchar_t appdata[MAX_PATH] = {};
    std::wstring dir;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata)))
        dir = std::wstring(appdata) + L"\\3A WallMotion\\updates";
    else
        dir = L".\\updates";
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

std::wstring NewExePath() { return UpdatesDir() + L"\\3A-WallMotion.exe"; }

static void LogLine(const wchar_t* fmt, ...)
{
    wchar_t msg[1024] = {};
    va_list ap;
    va_start(ap, fmt);
    vswprintf(msg, 1024, fmt, ap);
    va_end(ap);
    SYSTEMTIME st = {};
    GetLocalTime(&st);
    wchar_t line[1200] = {};
    swprintf(line, 1200, L"%02d-%02d %02d:%02d:%02d [%lu] %ls\r\n", st.wMonth, st.wDay, st.wHour,
             st.wMinute, st.wSecond, (unsigned long)GetCurrentProcessId(), msg);
    std::wstring path = UpdatesDir() + L"\\update.log";
    HANDLE h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return;
    LARGE_INTEGER sz = {};
    if (GetFileSizeEx(h, &sz) && sz.QuadPart > 256 * 1024) {
        CloseHandle(h);
        DeleteFileW(path.c_str());
        h = CreateFileW(path.c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE,
                        nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
    }
    LARGE_INTEGER zero = {};
    if (GetFileSizeEx(h, &zero) && zero.QuadPart == 0) {
        const unsigned char bom[2] = { 0xFF, 0xFE };
        DWORD w = 0;
        WriteFile(h, bom, 2, &w, nullptr);
    }
    DWORD w = 0;
    WriteFile(h, line, (DWORD)(wcslen(line) * sizeof(wchar_t)), &w, nullptr);
    CloseHandle(h);
}

// ---------------------------------------------------------------- URL 与请求

namespace {

struct UrlParts {
    std::wstring host;
    std::wstring path;
    INTERNET_PORT port = 0;
    bool https = false;
};

bool CrackUrl(const std::wstring& url, UrlParts& u)
{
    URL_COMPONENTSW uc = {};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256] = {};
    wchar_t path[1024] = {};
    uc.lpszHostName = host;
    uc.dwHostNameLength = 255;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 1023;
    if (!InternetCrackUrlW(url.c_str(), 0, 0, &uc)) return false;
    u.host = host;
    u.path = path;
    u.port = uc.nPort;
    u.https = (uc.nScheme == INTERNET_SCHEME_HTTPS);
    return !u.host.empty();
}

const wchar_t* kGetHdr = L"Accept-Encoding: identity\r\n";

}  // namespace

// ---------------------------------------------------------------- 探测

RemoteInfo CheckRemote(const std::wstring& url)
{
    RemoteInfo r;
    HINTERNET net = InternetOpenW(kAgent, INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!net) { r.err = L"无法初始化网络"; return r; }
    DWORD t = 10000;
    InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_SEND_TIMEOUT, &t, sizeof(t));

    // GitHub Release 下载地址会 302 跳转到 CDN；WinINet 自动跟随会丢掉 Range 头，
    // 所以这里手动跟重定向（最多 6 跳），并把最终地址交给下载线程。
    std::wstring cur = url;
    bool done = false;
    for (int hop = 0; hop < 6 && !done; ++hop) {
        UrlParts u;
        if (!CrackUrl(cur, u)) { r.err = L"更新地址格式不对"; break; }
        HINTERNET con = InternetConnectW(net, u.host.c_str(), u.port, nullptr, nullptr,
                                         INTERNET_SERVICE_HTTP, 0, 0);
        if (!con) { r.err = L"连不上官网"; break; }
        DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
                      INTERNET_FLAG_PRAGMA_NOCACHE | INTERNET_FLAG_NO_UI |
                      INTERNET_FLAG_NO_AUTO_REDIRECT;
        if (u.https) flags |= INTERNET_FLAG_SECURE;
        HINTERNET req = HttpOpenRequestW(con, L"GET", u.path.c_str(), nullptr, nullptr, nullptr,
                                         flags, 0);
        if (!req) { r.err = L"请求官网失败"; InternetCloseHandle(con); break; }
        const wchar_t* hdr = L"Range: bytes=0-0\r\nAccept-Encoding: identity\r\n";
        if (HttpSendRequestW(req, hdr, (DWORD)-1, nullptr, 0)) {
            DWORD code = 0, cl = sizeof(code);
            HttpQueryInfoW(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &cl, nullptr);
            if ((code == 301 || code == 302 || code == 303 || code == 307 || code == 308)) {
                wchar_t loc[2048] = {};
                DWORD lb = sizeof(loc);
                if (HttpQueryInfoW(req, HTTP_QUERY_LOCATION, loc, &lb, nullptr) && loc[0]) {
                    // GitHub Release：/releases/download/v1.0.1/xxx.exe → 解析出版本标签
                    const wchar_t* rp = wcsstr(loc, L"/releases/download/");
                    if (rp) {
                        rp += wcslen(L"/releases/download/");
                        std::wstring tag;
                        while (*rp && *rp != L'/' && *rp != L'?') tag.push_back(*rp++);
                        if (!tag.empty()) r.remoteTag = tag;
                    }
                    std::wstring next = loc;
                    if (next[0] == L'/') {
                        // 相对地址：拼回当前 host
                        std::wstring base = u.https ? L"https://" : L"http://";
                        base += u.host;
                        if ((u.https && u.port != 443) || (!u.https && u.port != 80)) {
                            wchar_t pb[16] = {};
                            swprintf(pb, 16, L":%u", (unsigned)u.port);
                            base += pb;
                        }
                        next = base + next;
                    } else if (next.rfind(L"http://", 0) != 0 && next.rfind(L"https://", 0) != 0) {
                        next = L"https://" + u.host + L"/" + next;
                    }
                    cur = next;
                } else {
                    r.err = L"HTTP 重定向地址缺失";
                    done = true;
                }
            } else if (code == 206) {
                wchar_t cr[128] = {};
                DWORD cb = sizeof(cr);
                if (HttpQueryInfoW(req, HTTP_QUERY_CONTENT_RANGE, cr, &cb, nullptr)) {
                    const wchar_t* slash = wcschr(cr, L'/');
                    if (slash) r.total = _wtoi64(slash + 1);
                }
                r.ranges = (r.total > 0);
                r.ok = (r.total > 0);
                done = true;
            } else if (code == 200) {
                wchar_t lb2[64] = {};
                DWORD ll = sizeof(lb2);
                if (HttpQueryInfoW(req, HTTP_QUERY_CONTENT_LENGTH, lb2, &ll, nullptr))
                    r.total = _wtoi64(lb2);
                r.ok = (r.total > 0);
                r.ranges = false;
                done = true;
            } else if (code != 0) {
                wchar_t b[64] = {};
                swprintf(b, 64, L"HTTP %lu", (unsigned long)code);
                r.err = b;
                done = true;
            }
            if (r.ok) {
                SYSTEMTIME st = {};
                DWORD sl = sizeof(st);
                FILETIME rft = {};
                bool haveRemote = false;
                if (HttpQueryInfoW(req, HTTP_QUERY_LAST_MODIFIED | HTTP_QUERY_FLAG_SYSTEMTIME,
                                   &st, &sl, nullptr) &&
                    SystemTimeToFileTime(&st, &rft)) {
                    r.remoteTime = st;
                    haveRemote = true;
                }
                if (haveRemote) {
                    wchar_t exe[MAX_PATH] = {};
                    GetModuleFileNameW(nullptr, exe, MAX_PATH);
                    WIN32_FILE_ATTRIBUTE_DATA fad = {};
                    if (GetFileAttributesExW(exe, GetFileExInfoStandard, &fad))
                        r.newer = (CompareFileTime(&rft, &fad.ftLastWriteTime) > 0);
                }
            }
        } else {
            r.err = L"请求官网失败";
            done = true;
        }
        InternetCloseHandle(req);
        InternetCloseHandle(con);
    }
    InternetCloseHandle(net);
    if (r.ok) r.finalUrl = cur;
    LogLine(L"check: ok=%d newer=%d total=%I64d ranges=%d time=%04d-%02d-%02d %02d:%02d err=%ls",
            r.ok ? 1 : 0, r.newer ? 1 : 0, r.total, r.ranges ? 1 : 0,
            r.remoteTime.wYear, r.remoteTime.wMonth, r.remoteTime.wDay,
            r.remoteTime.wHour, r.remoteTime.wMinute, r.err.c_str());
    return r;
}

// ---------------------------------------------------------------- 断点续传状态
// 多线程模式下每块单独记已落盘字节，写 `.part.state`（.tmp 原子替换）。
// 参考 AiPhoto 的 ai/download.mjs / 看图王 updater.cpp：断点无效（大小变了、块布局变了、
// .part 长度不对）就丢弃旧进度从头下。

namespace {

struct DlStateHeader {
    unsigned int magic;
    unsigned int version;
    unsigned long long urlHash;
    long long total;
    long long chunk;
    long long count;
};
static const unsigned int kDlStateMagic = 0x31444D57u;  // 'WMD1'
static const unsigned int kDlStateVer = 1;

unsigned long long HashUrl(const std::wstring& s)
{
    unsigned long long h = 1469598103934665603ULL;
    for (wchar_t c : s) {
        h ^= (unsigned long long)(unsigned short)c;
        h *= 1099511628211ULL;
    }
    return h;
}

bool SaveDlState(const std::wstring& statePath, const DlStateHeader& h,
                 const std::vector<LONG64>& got)
{
    if (got.size() != (size_t)h.count) return false;
    std::wstring tmp = statePath + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    bool ok = WriteFile(f, &h, sizeof(h), &w, nullptr) && w == sizeof(h);
    if (ok) {
        std::vector<LONG64> vals(got.size());
        for (size_t i = 0; i < got.size(); ++i)
            vals[i] = InterlockedCompareExchange64((volatile LONG64*)&got[i], 0, 0);
        const DWORD bytes = (DWORD)(vals.size() * sizeof(LONG64));
        ok = WriteFile(f, vals.data(), bytes, &w, nullptr) && w == bytes;
    }
    CloseHandle(f);
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    return MoveFileExW(tmp.c_str(), statePath.c_str(),
                       MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != FALSE;
}

bool LoadDlState(const std::wstring& statePath, const DlStateHeader& want,
                 std::vector<LONG64>* got)
{
    HANDLE f = CreateFileW(statePath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DlStateHeader h = {};
    DWORD rd = 0;
    bool ok = ReadFile(f, &h, sizeof(h), &rd, nullptr) && rd == sizeof(h) &&
              h.magic == want.magic && h.version == want.version &&
              h.urlHash == want.urlHash && h.total == want.total &&
              h.chunk == want.chunk && h.count == want.count &&
              h.count > 0 && h.count <= 100000;
    std::vector<LONG64> vals;
    if (ok) {
        vals.resize((size_t)h.count);
        const DWORD bytes = (DWORD)(vals.size() * sizeof(LONG64));
        ok = ReadFile(f, vals.data(), bytes, &rd, nullptr) && rd == bytes;
    }
    CloseHandle(f);
    if (!ok) return false;
    for (long long i = 0; i < h.count; ++i) {
        const long long start = i * h.chunk;
        long long len = h.total - start;
        if (len > h.chunk) len = h.chunk;
        if (len <= 0) { vals[(size_t)i] = 0; continue; }
        if (vals[(size_t)i] < 0) vals[(size_t)i] = 0;
        if (vals[(size_t)i] > len) vals[(size_t)i] = len;
    }
    *got = vals;
    return true;
}

// ---------------------------------------------------------------- 单线程顺序续传（服务器不支持 Range 时）

bool DownloadSingleResume(const std::wstring& url, const std::wstring& path,
                          volatile LONG* pct, volatile LONG64* doneOut, volatile LONG64* totalOut,
                          volatile LONG* cancel, std::wstring* err)
{
    UrlParts u;
    if (!CrackUrl(url, u)) { if (err) *err = L"下载地址格式不对"; return false; }
    const std::wstring part = path + L".part";
    const std::wstring state = part + L".state";
    if (GetFileAttributesW(state.c_str()) != INVALID_FILE_ATTRIBUTES) {
        DeleteFileW(part.c_str());
        DeleteFileW(state.c_str());
    }
    for (int round = 0; round < 2; ++round) {
        long long have = 0;
        {
            HANDLE pf = CreateFileW(part.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (pf != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER sz = {};
                if (GetFileSizeEx(pf, &sz) && sz.QuadPart > 0) have = sz.QuadPart;
                CloseHandle(pf);
            }
        }
        HINTERNET net = InternetOpenW(kAgent, INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
        if (!net) { if (err) *err = L"无法初始化下载"; return false; }
        DWORD t = 15000;
        InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
        InternetSetOptionW(net, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
        InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_SEND_TIMEOUT, &t, sizeof(t));

        bool got416 = false, finished = false, failed = false;
        HINTERNET con = InternetConnectW(net, u.host.c_str(), u.port, nullptr, nullptr,
                                         INTERNET_SERVICE_HTTP, 0, 0);
        if (con) {
            DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
                          INTERNET_FLAG_PRAGMA_NOCACHE | INTERNET_FLAG_NO_UI;
            if (u.https) flags |= INTERNET_FLAG_SECURE;
            HINTERNET req = HttpOpenRequestW(con, L"GET", u.path.c_str(), nullptr, nullptr,
                                             nullptr, flags, 0);
            if (req) {
                std::wstring hdr = L"Accept-Encoding: identity\r\n";
                if (have > 0) {
                    wchar_t rb[64] = {};
                    swprintf(rb, 64, L"Range: bytes=%I64d-\r\n", have);
                    hdr += rb;
                }
                if (HttpSendRequestW(req, hdr.c_str(), (DWORD)hdr.size(), nullptr, 0)) {
                    DWORD code = 0, cl = sizeof(code);
                    HttpQueryInfoW(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &cl, nullptr);
                    if (code == 416) {
                        got416 = true;
                    } else if (code == 200 || code == 206) {
                        const bool more = (code == 206 && have > 0);
                        if (!more) have = 0;
                        long long total = 0;
                        wchar_t cr[128] = {};
                        DWORD cb = sizeof(cr);
                        if (HttpQueryInfoW(req, HTTP_QUERY_CONTENT_RANGE, cr, &cb, nullptr)) {
                            const wchar_t* slash = wcschr(cr, L'/');
                            if (slash) total = _wtoi64(slash + 1);
                        }
                        if (!total) {
                            wchar_t lb[64] = {};
                            DWORD ll = sizeof(lb);
                            if (HttpQueryInfoW(req, HTTP_QUERY_CONTENT_LENGTH, lb, &ll, nullptr)) {
                                long long clen = _wtoi64(lb);
                                if (clen > 0) total = clen + (more ? have : 0);
                            }
                        }
                        if (totalOut) InterlockedExchange64(totalOut, total);
                        if (total && have > total) {
                            got416 = true;
                        } else {
                            HANDLE f = CreateFileW(part.c_str(), GENERIC_WRITE,
                                                   FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                                                   more ? OPEN_EXISTING : CREATE_ALWAYS,
                                                   FILE_ATTRIBUTE_NORMAL, nullptr);
                            if (f == INVALID_HANDLE_VALUE) {
                                failed = true;
                                if (err) *err = L"无法写入下载文件";
                            } else {
                                if (more) {
                                    LARGE_INTEGER off;
                                    off.QuadPart = have;
                                    SetFilePointerEx(f, off, nullptr, FILE_BEGIN);
                                }
                                long long done = more ? have : 0;
                                if (doneOut) InterlockedExchange64(doneOut, done);
                                if (pct) InterlockedExchange(pct, total ? (LONG)(done * 100 / total) : 0);
                                std::vector<char> buf(131072);
                                bool ioOk = true;
                                DWORD got = 0;
                                for (;;) {
                                    if (cancel && *cancel) { ioOk = false; break; }
                                    if (!InternetReadFile(req, buf.data(), (DWORD)buf.size(), &got)) {
                                        ioOk = false;
                                        break;
                                    }
                                    if (got == 0) break;
                                    DWORD wrote = 0;
                                    if (!WriteFile(f, buf.data(), got, &wrote, nullptr) || wrote != got) {
                                        ioOk = false;
                                        if (err) *err = L"写磁盘失败";
                                        break;
                                    }
                                    done += got;
                                    if (doneOut) InterlockedExchange64(doneOut, done);
                                    if (pct && total) {
                                        LONG p = (LONG)(done * 100 / total);
                                        if (p > 99) p = 99;
                                        InterlockedExchange(pct, p);
                                    }
                                }
                                CloseHandle(f);
                                if (cancel && *cancel) {
                                    if (err) *err = L"已取消";
                                    failed = true;
                                } else if (!ioOk) {
                                    if (err) *err = L"下载中断，重试会从断点继续";
                                    failed = true;
                                } else if (total && done != total) {
                                    if (err) *err = L"下载不完整，重试会从断点继续";
                                    failed = true;
                                } else {
                                    finished = true;
                                }
                            }
                        }
                    } else {
                        failed = true;
                        if (err) {
                            wchar_t b[64] = {};
                            swprintf(b, 64, L"HTTP %lu", (unsigned long)code);
                            *err = b;
                        }
                    }
                } else {
                    failed = true;
                    if (err) *err = L"下载请求失败，重试会从断点继续";
                }
                InternetCloseHandle(req);
            } else {
                failed = true;
            }
            InternetCloseHandle(con);
        } else {
            failed = true;
            if (err) *err = L"连不上下载服务器";
        }
        InternetCloseHandle(net);

        if (got416) {
            DeleteFileW(part.c_str());
            if (pct) InterlockedExchange(pct, 0);
            continue;   // .part 比远端还长 / 续传位置无效：清掉从头下
        }
        if (failed || !finished) return false;

        // 校验 PE 头 + 改名
        HANDLE vf = CreateFileW(part.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        unsigned char magic[2] = {};
        DWORD rd = 0;
        bool valid = vf != INVALID_HANDLE_VALUE && ReadFile(vf, magic, 2, &rd, nullptr) &&
                     rd == 2 && magic[0] == 'M' && magic[1] == 'Z';
        if (vf != INVALID_HANDLE_VALUE) CloseHandle(vf);
        if (!valid) {
            DeleteFileW(part.c_str());
            if (pct) InterlockedExchange(pct, 0);
            if (err) *err = L"下载到的不是可执行文件";
            return false;
        }
        if (!MoveFileExW(part.c_str(), path.c_str(),
                         MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            if (err) *err = L"无法保存下载文件";
            return false;
        }
        if (pct) InterlockedExchange(pct, 100);
        LogLine(L"dl-single: 完成 -> %ls", path.c_str());
        return true;
    }
    if (err) *err = L"续传位置无效";
    return false;
}

// ---------------------------------------------------------------- 多线程分块下载

struct DlWorkerCtx {
    UrlParts u;
    std::wstring partPath;
    long long chunk = 0;
    std::vector<long long>* first = nullptr;
    std::vector<long long>* len = nullptr;
    std::vector<LONG64>* gotChunk = nullptr;
    std::vector<int>* ctry = nullptr;
    std::deque<size_t>* q = nullptr;
    CRITICAL_SECTION* qcs = nullptr;
    volatile LONG* remaining = nullptr;
    volatile LONG* abortNow = nullptr;
    volatile LONG64* done = nullptr;
    volatile LONG* cancel = nullptr;
};

// 单次请求拉 [from,end]，返回这次真正写进文件的字节数（0 = 这轮没拿到）
long long PullChunkOnce(HINTERNET con, const UrlParts& u, HANDLE file, long long from,
                        long long end, volatile LONG64* shared, volatile LONG* cancel,
                        volatile LONG* badStatus, volatile LONG* abortNow)
{
    if (from > end) return 0;
    DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE |
                  INTERNET_FLAG_PRAGMA_NOCACHE | INTERNET_FLAG_NO_UI;
    if (u.https) flags |= INTERNET_FLAG_SECURE;
    HINTERNET req = HttpOpenRequestW(con, L"GET", u.path.c_str(), nullptr, nullptr, nullptr,
                                     flags, 0);
    if (!req) return 0;
    wchar_t hdr[256] = {};
    swprintf(hdr, 256, L"Accept-Encoding: identity\r\nRange: bytes=%I64d-%I64d\r\n", from, end);
    long long written = 0;
    if (HttpSendRequestW(req, hdr, (DWORD)-1, nullptr, 0)) {
        DWORD code = 0, cl = sizeof(code);
        HttpQueryInfoW(req, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &code, &cl, nullptr);
        if (code == 206) {
            LARGE_INTEGER off;
            off.QuadPart = from;
            SetFilePointerEx(file, off, nullptr, FILE_BEGIN);
            std::vector<char> buf(131072);
            DWORD got = 0;
            while (from + written <= end) {
                long long left = end - (from + written) + 1;
                DWORD ask = (DWORD)(left < (long long)buf.size() ? left : (long long)buf.size());
                if (!InternetReadFile(req, buf.data(), ask, &got) || got == 0) break;
                if ((cancel && *cancel) || (abortNow && *abortNow)) break;
                DWORD wrote = 0;
                // 用显式偏移写盘：多个下载线程共用同一个文件句柄，不能依赖共享的文件指针
                OVERLAPPED ov = {};
                const long long at = from + written;
                ov.Offset = (DWORD)(at & 0xFFFFFFFFull);
                ov.OffsetHigh = (DWORD)((unsigned long long)at >> 32);
                if (!WriteFile(file, buf.data(), got, &wrote, &ov) || wrote != got) break;
                written += got;
                InterlockedExchangeAdd64(shared, (LONG64)got);
            }
            InternetCloseHandle(req);
            return written;
        }
        InterlockedExchange(badStatus, code ? (LONG)code : 1);
    }
    InternetCloseHandle(req);
    return written;
}

DWORD WINAPI DlWorker(LPVOID p)
{
    DlWorkerCtx* c = (DlWorkerCtx*)p;
    HANDLE file = CreateFileW(c->partPath.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, nullptr);
    HINTERNET net = InternetOpenW(kAgent, INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (file == INVALID_HANDLE_VALUE || !net) {
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (net) InternetCloseHandle(net);
        InterlockedExchange(c->abortNow, 1);
        return 0;
    }
    DWORD t = 12000;
    InternetSetOptionW(net, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_RECEIVE_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(net, INTERNET_OPTION_DATA_SEND_TIMEOUT, &t, sizeof(t));
    HINTERNET con = nullptr;
    volatile LONG badStatus = 0;

    while (*c->remaining > 0) {
        if ((c->cancel && *c->cancel) || *c->abortNow) break;
        size_t idx = 0;
        bool took = false;
        EnterCriticalSection(c->qcs);
        if (!c->q->empty()) { idx = c->q->front(); c->q->pop_front(); took = true; }
        LeaveCriticalSection(c->qcs);
        if (!took) { Sleep(20); continue; }

        const long long first = (*c->first)[idx];
        const long long clen = (*c->len)[idx];
        const long long last = first + clen - 1;
        bool full = false;
        for (int attempt = 0; attempt < 4 && !full; ++attempt) {
            if ((c->cancel && *c->cancel) || *c->abortNow) break;
            long long curGot = InterlockedCompareExchange64((volatile LONG64*)&(*c->gotChunk)[idx], 0, 0);
            long long from = first + curGot;
            if (from > last) { full = true; break; }
            if (!con)
                con = InternetConnectW(net, c->u.host.c_str(), c->u.port, nullptr, nullptr,
                                       INTERNET_SERVICE_HTTP, 0, 0);
            if (!con) { Sleep(200); continue; }
            long long n = PullChunkOnce(con, c->u, file, from, last, c->done, c->cancel,
                                        &badStatus, c->abortNow);
            if (n > 0) {
                LONG64 ng = InterlockedExchangeAdd64((volatile LONG64*)&(*c->gotChunk)[idx], (LONG64)n) + (LONG64)n;
                if (ng >= clen) full = true;
                continue;
            }
            // 这条连接废了（超时/断流）：关掉重开，稍等一会
            InternetCloseHandle(con);
            con = nullptr;
            Sleep(300);
        }
        if ((c->cancel && *c->cancel) || *c->abortNow) break;
        if (full) {
            InterlockedDecrement(c->remaining);
        } else {
            int cc = 0;
            EnterCriticalSection(c->qcs);
            cc = ++(*c->ctry)[idx];
            if (cc <= 12) c->q->push_back(idx);
            LeaveCriticalSection(c->qcs);
            if (cc > 12) {
                LogLine(L"dl: 块 %u 本轮放弃（重试 %d 次），已下部分保留", (unsigned)idx, cc);
                InterlockedDecrement(c->remaining);
            }
        }
    }
    if (con) InternetCloseHandle(con);
    InternetCloseHandle(net);
    CloseHandle(file);
    return 0;
}

}  // namespace

bool Download(const std::wstring& url, const std::wstring& path, volatile LONG* pct,
              volatile LONG64* doneOut, volatile LONG64* totalOut, volatile LONG* cancel,
              std::wstring* err, int threads, const std::wstring& resumeKey)
{
    if (threads <= 0) threads = 8;
    RemoteInfo info = CheckRemote(url);
    if (!info.ok || info.total <= 0) {
        if (err) *err = info.err.empty() ? L"连不上更新服务器" : info.err;
        return false;
    }
    const long long total = info.total;
    if (totalOut) InterlockedExchange64(totalOut, total);
    // 重定向跟随后的实际地址（GitHub Release → CDN）；Range 分块必须直接打 CDN
    const std::wstring dlUrl = info.finalUrl.empty() ? url : info.finalUrl;
    if (!info.ranges || total < 64 * 1024 || threads < 2) {
        LogLine(L"dl: 退回单连接续传 total=%I64d ranges=%d", total, info.ranges ? 1 : 0);
        return DownloadSingleResume(dlUrl, path, pct, doneOut, totalOut, cancel, err);
    }

    if (threads > 24) threads = 24;
    long long chunk = total / (long long)(threads * 4);
    if (chunk < (128LL << 10)) chunk = 128LL << 10;
    if (chunk > (4LL << 20)) chunk = 4LL << 20;
    const long long count = (total + chunk - 1) / chunk;
    std::vector<long long> first((size_t)count), len((size_t)count);
    for (long long i = 0; i < count; ++i) {
        first[(size_t)i] = i * chunk;
        long long l = total - i * chunk;
        len[(size_t)i] = l > chunk ? chunk : l;
    }

    const std::wstring partPath = path + L".part";
    const std::wstring statePath = partPath + L".state";
    std::vector<LONG64> gotChunk((size_t)count, 0);
    DlStateHeader sh = {};
    sh.magic = kDlStateMagic;
    sh.version = kDlStateVer;
    sh.urlHash = HashUrl(resumeKey.empty() ? url : resumeKey);
    sh.total = total;
    sh.chunk = chunk;
    sh.count = count;

    bool resumed = false;
    {
        HANDLE pf = CreateFileW(partPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        bool partSizeOk = false;
        if (pf != INVALID_HANDLE_VALUE) {
            LARGE_INTEGER sz = {};
            partSizeOk = GetFileSizeEx(pf, &sz) && sz.QuadPart == total;
            CloseHandle(pf);
        }
        if (partSizeOk) resumed = LoadDlState(statePath, sh, &gotChunk);
        if (!resumed) {
            DeleteFileW(partPath.c_str());
            DeleteFileW(statePath.c_str());
            gotChunk.assign((size_t)count, 0);
            HANDLE nf = CreateFileW(partPath.c_str(), GENERIC_READ | GENERIC_WRITE,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, CREATE_ALWAYS,
                                    FILE_ATTRIBUTE_NORMAL, nullptr);
            if (nf == INVALID_HANDLE_VALUE) {
                if (err) *err = L"无法写入下载文件";
                return false;
            }
            LARGE_INTEGER sz;
            sz.QuadPart = total;
            SetFilePointerEx(nf, sz, nullptr, FILE_BEGIN);
            SetEndOfFile(nf);
            CloseHandle(nf);
        }
    }

    long long resumedBytes = 0;
    for (long long i = 0; i < count; ++i) {
        long long g = (long long)InterlockedCompareExchange64(
            (volatile LONG64*)&gotChunk[(size_t)i], 0, 0);
        if (g < 0) g = 0;
        if (g > len[(size_t)i]) g = len[(size_t)i];
        InterlockedExchange64((volatile LONG64*)&gotChunk[(size_t)i], g);
        resumedBytes += g;
    }
    volatile LONG64 done = resumedBytes;
    if (doneOut) InterlockedExchange64(doneOut, resumedBytes);
    if (pct) InterlockedExchange(pct, total ? (LONG)(resumedBytes * 100 / total) : 0);
    if (resumedBytes > 0)
        LogLine(L"dl: 断点续传，已有 %I64d/%I64d 字节（%I64d%%）", resumedBytes, total,
                total ? resumedBytes * 100 / total : 0);

    UrlParts u;
    if (!CrackUrl(dlUrl, u)) { if (err) *err = L"下载地址解析失败"; return false; }

    std::deque<size_t> q;
    for (long long k = 0; k < count; ++k) {
        long long g = (long long)InterlockedCompareExchange64((volatile LONG64*)&gotChunk[(size_t)k], 0, 0);
        if (g < len[(size_t)k]) q.push_back((size_t)k);
    }
    std::vector<int> ctry((size_t)count, 0);
    volatile LONG remaining = (LONG)q.size();
    volatile LONG abortNow = 0;
    CRITICAL_SECTION qcs;
    InitializeCriticalSection(&qcs);

    DlWorkerCtx ctx;
    ctx.u = u;
    ctx.partPath = partPath;
    ctx.chunk = chunk;
    ctx.first = &first;
    ctx.len = &len;
    ctx.gotChunk = &gotChunk;
    ctx.ctry = &ctry;
    ctx.q = &q;
    ctx.qcs = &qcs;
    ctx.remaining = &remaining;
    ctx.abortNow = &abortNow;
    ctx.done = &done;
    ctx.cancel = cancel;

    int workers = threads;
    if ((long long)workers > (long long)q.size()) workers = (int)q.size();
    if (workers < 1) workers = 1;
    std::vector<HANDLE> ths;
    if (remaining > 0) {
        for (int i = 0; i < workers; ++i) {
            HANDLE th = CreateThread(nullptr, 0, DlWorker, &ctx, 0, nullptr);
            if (th) ths.push_back(th);
        }
    }
    if (remaining > 0 && ths.empty()) InterlockedExchange(&abortNow, 1);

    LogLine(L"dl: 多线程下载 total=%I64d chunk=%I64d 块数=%I64d 线程=%d 续传=%d",
            total, chunk, count, workers, resumedBytes > 0 ? 1 : 0);

    {
        DWORD lastSave = GetTickCount();
        DWORD lastMove = lastSave;
        long long lastD = resumedBytes;
        while (remaining > 0 && !abortNow) {
            Sleep(120);
            const long long d = (long long)InterlockedCompareExchange64(&done, 0, 0);
            if (doneOut) InterlockedExchange64(doneOut, d);
            LONG p = total ? (LONG)(d * 100 / total) : 0;
            if (p > 99) p = 99;
            if (pct) InterlockedExchange(pct, p);
            const DWORD now = GetTickCount();
            if (now - lastSave >= 500) {
                SaveDlState(statePath, sh, gotChunk);
                lastSave = now;
            }
            if (d > lastD) { lastD = d; lastMove = now; }
            else if (now - lastMove > 15000) {
                LogLine(L"dl: 15 秒没有新数据（连接卡住），保留进度退出本轮");
                InterlockedExchange(&abortNow, 1);
                break;
            }
            if (cancel && *cancel) { InterlockedExchange(&abortNow, 1); break; }
        }
    }
    for (HANDLE th : ths) { WaitForSingleObject(th, INFINITE); CloseHandle(th); }
    SaveDlState(statePath, sh, gotChunk);
    DeleteCriticalSection(&qcs);

    if (cancel && *cancel) {
        if (err) *err = L"已取消";
        LogLine(L"dl: 已取消，保留 .part 进度");
        return false;
    }
    bool allFull = true;
    long long have = 0;
    for (long long k = 0; k < count; ++k) {
        long long g = (long long)InterlockedCompareExchange64((volatile LONG64*)&gotChunk[(size_t)k], 0, 0);
        if (g < len[(size_t)k]) { allFull = false; break; }
        have += g;
    }
    if (allFull && have != total) allFull = false;
    if (!allFull) {
        LogLine(L"dl: 本轮未完成，保留 .part 与进度");
        if (err) *err = L"下载中断，已保留进度，重试会从断点继续";
        return false;
    }
    if (pct) InterlockedExchange(pct, 100);
    if (doneOut) InterlockedExchange64(doneOut, total);

    // 校验：PE 头（MZ） + 大小
    {
        HANDLE vf = CreateFileW(partPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        unsigned char magic[2] = {};
        DWORD rd = 0;
        bool valid = vf != INVALID_HANDLE_VALUE && ReadFile(vf, magic, 2, &rd, nullptr) &&
                     rd == 2 && magic[0] == 'M' && magic[1] == 'Z';
        LARGE_INTEGER fsz = {};
        bool sizeOk = vf != INVALID_HANDLE_VALUE && GetFileSizeEx(vf, &fsz) && fsz.QuadPart == total;
        if (vf != INVALID_HANDLE_VALUE) CloseHandle(vf);
        if (!valid || !sizeOk) {
            LogLine(L"dl: 校验失败 valid=%d size=%I64d/%I64d", valid ? 1 : 0,
                    (long long)fsz.QuadPart, total);
            DeleteFileW(partPath.c_str());
            DeleteFileW(statePath.c_str());
            if (err) *err = L"下载文件校验失败";
            if (pct) InterlockedExchange(pct, 0);
            return false;
        }
    }
    if (!MoveFileExW(partPath.c_str(), path.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        if (err) *err = L"无法保存下载文件";
        LogLine(L"dl: 保存失败 %ls -> %ls", partPath.c_str(), path.c_str());
        return false;
    }
    DeleteFileW(statePath.c_str());
    LogLine(L"dl: 完成 %I64d 字节 -> %ls", total, path.c_str());
    return true;
}

// ---------------------------------------------------------------- 自替换重启（--apply-update）

namespace {

bool CopyOver(const std::wstring& src, const std::wstring& dst)
{
    std::wstring tmp = dst + L".new";
    if (!CopyFileW(src.c_str(), tmp.c_str(), FALSE)) return false;
    for (int i = 0; i < 40; ++i) {
        if (MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        Sleep(250);
    }
    DeleteFileW(tmp.c_str());
    return false;
}

}  // namespace

int RunApplyUpdate(const std::wstring& args)
{
    // 参数：<目标 exe> <旧进程 pid>
    std::vector<std::wstring> a;
    size_t i = 0;
    while (i < args.size()) {
        while (i < args.size() && args[i] == L' ') ++i;
        if (i >= args.size()) break;
        std::wstring s;
        if (args[i] == L'"') {
            ++i;
            while (i < args.size() && args[i] != L'"') s.push_back(args[i++]);
            if (i < args.size()) ++i;
        } else {
            while (i < args.size() && args[i] != L' ') s.push_back(args[i++]);
        }
        a.push_back(s);
    }
    if (a.size() < 2) return 2;

    const std::wstring target = a[0];
    const DWORD pid = (DWORD)_wtoi(a[1].c_str());
    LogLine(L"apply: 目标=%ls 等旧进程=%lu", target.c_str(), (unsigned long)pid);

    HANDLE old = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (old) {
        WaitForSingleObject(old, 60000);
        CloseHandle(old);
    }
    Sleep(400);

    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);

    bool ok = false;
    for (int t = 0; t < 6 && !ok; ++t) {
        ok = CopyOver(self, target);
        if (!ok) Sleep(700);
    }
    LogLine(L"apply: 覆盖=%d", ok ? 1 : 0);
    if (ok) {
        std::wstring dir = target;
        size_t slash = dir.find_last_of(L"\\/");
        if (slash != std::wstring::npos) dir.resize(slash); else dir.clear();
        std::wstring cmd = L"\"" + target + L"\"";
        STARTUPINFOW si = {};
        si.cb = sizeof(si);
        PROCESS_INFORMATION pi = {};
        std::vector<wchar_t> buf(cmd.begin(), cmd.end());
        buf.push_back(0);
        if (CreateProcessW(nullptr, buf.data(), nullptr, nullptr, FALSE, 0, nullptr,
                           dir.empty() ? nullptr : dir.c_str(), &si, &pi)) {
            LogLine(L"apply: 已重启 %ls", target.c_str());
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
    } else {
        LogLine(L"apply: 覆盖失败");
    }
    return ok ? 0 : 1;
}

}  // namespace wmupd