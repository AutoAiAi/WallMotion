// onlinephotos.cpp —— 必应每日壁纸抓取 / 缓存 / 轮换（WinINet + 后台线程）
//
// 流程：
//   1. 后台线程请求 Bing HPImageArchive 接口，拿到最近 8 张每日壁纸（标题 + 原图 URL）
//   2. 索引写入 online_cache\index.txt，随后逐张下载缺失图片到 online_cache\bing_<id>.jpg
//   3. 主线程每 30 秒从已下载完成的图片里挑下一张显示；下载与网络全部不阻塞界面
//   4. 网络不可用时：有缓存就继续轮换缓存，没缓存则回退到内置动态壁纸

#include "onlinephotos.h"
#include "config.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <wininet.h>
#include <mutex>
#include <thread>
#include <vector>
#include <string>
#include <cstdio>
#include <cstring>

namespace onlinephotos {

namespace {

const char* kListUrl =
    "https://www.bing.com/HPImageArchive.aspx?format=js&idx=0&n=8&mkt=zh-CN";
const wchar_t* kAgent =
    L"Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 "
    L"(KHTML, like Gecko) Chrome/120.0 Safari/537.36";

struct Entry {
    std::string file;
    std::string url;
    std::string title;
    std::string caption;
};

struct State {
    std::mutex mu;
    std::wstring dir;
    bool  inited = false;
    bool  busy = false;
    bool  everAttempted = false;
    bool  lastOk = false;
    DWORD lastAttemptTick = 0;
    DWORD lastOkTick = 0;
    std::vector<Entry> entries;
    std::string lastError;

    // 在线壁纸库（壁纸选择器）
    std::vector<Entry> gallery;
    bool  galleryBusy = false;
    bool  galleryAttempted = false;
    bool  galleryLastOk = false;
    DWORD galleryAttemptTick = 0;
    DWORD galleryOkTick = 0;
    // 原图按需下载（一次只下一个）
    std::wstring dlFile;
    std::string  dlUrl;
    bool         dlBusy = false;
    std::wstring dlDone;
    std::string  dlError;
};

State& S()
{
    static State* s = new State();   // 故意不析构：后台线程退出时进程已结束
    return *s;
}

bool FileExistsW(const std::wstring& p)
{
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring JoinW(const std::wstring& dir, const std::wstring& name)
{
    return JoinPath(dir, name);
}

std::wstring FileNameOf(const std::wstring& path)
{
    const size_t p = path.find_last_of(L"\\/");
    return (p == std::wstring::npos) ? path : path.substr(p + 1);
}

bool EqualsNoCase(const std::wstring& a, const std::wstring& b)
{
    if (a.size() != b.size()) return false;
    return CompareStringOrdinal(a.c_str(), (int)a.size(), b.c_str(), (int)b.size(), TRUE) == CSTR_EQUAL;
}

bool StartsWithNoCase(const std::wstring& s, const std::wstring& prefix)
{
    if (s.size() < prefix.size()) return false;
    return CompareStringOrdinal(s.c_str(), (int)prefix.size(), prefix.c_str(), (int)prefix.size(), TRUE) == CSTR_EQUAL;
}

// ---- 极简 JSON 字符串解析（处理转义与 \uXXXX）----
void AppendUtf8(std::string& out, unsigned cp)
{
    if (cp <= 0x7F) out += (char)cp;
    else if (cp <= 0x7FF) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp <= 0xFFFF) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

bool ParseHex4(const std::string& s, size_t pos, unsigned& cp)
{
    if (pos + 3 >= s.size()) return false;
    cp = 0;
    for (int k = 0; k < 4; ++k) {
        const char h = s[pos + (size_t)k];
        cp <<= 4;
        if (h >= '0' && h <= '9') cp |= (unsigned)(h - '0');
        else if (h >= 'a' && h <= 'f') cp |= (unsigned)(h - 'a' + 10);
        else if (h >= 'A' && h <= 'F') cp |= (unsigned)(h - 'A' + 10);
        else return false;
    }
    return true;
}

bool JsonStringAt(const std::string& s, size_t quotePos, std::string& out)
{
    if (quotePos >= s.size() || s[quotePos] != '"') return false;
    out.clear();
    for (size_t i = quotePos + 1; i < s.size(); ++i) {
        const unsigned char c = (unsigned char)s[i];
        if (c == '"') return true;
        if (c == '\\' && i + 1 < s.size()) {
            const char e = s[++i];
            switch (e) {
            case '"':  out += '"';  break;
            case '\\': out += '\\'; break;
            case '/':  out += '/';  break;
            case 'b':  out += '\b'; break;
            case 'f':  out += '\f'; break;
            case 'n':  out += '\n'; break;
            case 'r':  out += '\r'; break;
            case 't':  out += '\t'; break;
            case 'u': {
                unsigned cp = 0;
                if (ParseHex4(s, i + 1, cp)) {
                    i += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < s.size() &&
                        s[i + 1] == '\\' && s[i + 2] == 'u') {
                        unsigned lo = 0;
                        if (ParseHex4(s, i + 3, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            i += 6;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                        }
                    }
                    AppendUtf8(out, cp);
                }
                break;
            }
            default: out += e; break;
            }
        } else {
            out += (char)c;
        }
    }
    return false;
}

bool JsonField(const std::string& obj, const char* key, std::string& out)
{
    const std::string pat = std::string("\"") + key + "\":\"";
    const size_t p = obj.find(pat);
    if (p == std::string::npos) return false;
    return JsonStringAt(obj, p + pat.size() - 1, out);
}

std::string SanitizeId(const std::string& raw)
{
    std::string out;
    for (char c : raw) {
        const unsigned char u = (unsigned char)c;
        const bool ok = (u >= '0' && u <= '9') || (u >= 'a' && u <= 'z') ||
                        (u >= 'A' && u <= 'Z') || u == '.' || u == '_' || u == '-';
        out += ok ? c : '_';
        if (out.size() >= 96) break;
    }
    return out;
}

void ParseEntry(const std::string& obj, std::vector<Entry>& out)
{
    std::string url, urlbase, title, copyright, startdate;
    JsonField(obj, "url", url);
    JsonField(obj, "urlbase", urlbase);
    JsonField(obj, "title", title);
    JsonField(obj, "copyright", copyright);
    JsonField(obj, "startdate", startdate);
    if (url.empty()) return;

    // 去掉可能的 HTML 实体
    size_t amp = 0;
    while ((amp = url.find("&amp;")) != std::string::npos) url.replace(amp, 5, "&");
    if (!url.empty() && url[0] == '/') url = "https://www.bing.com" + url;

    std::string id;
    size_t q = urlbase.find("id=");
    if (q != std::string::npos) {
        id = urlbase.substr(q + 3);
        const size_t e = id.find('&');
        if (e != std::string::npos) id.resize(e);
    }
    if (id.empty()) {
        q = url.find("id=");
        if (q != std::string::npos) {
            id = url.substr(q + 3);
            const size_t e = id.find('&');
            if (e != std::string::npos) id.resize(e);
        }
    }
    if (id.empty()) id = startdate;
    id = SanitizeId(id);
    if (id.empty()) return;

    Entry e;
    e.file = "bing_" + id + ".jpg";
    e.url = url;
    e.title = title;
    e.caption = copyright;
    for (const Entry& old : out)
        if (old.file == e.file) return;
    out.push_back(std::move(e));
}

std::vector<Entry> ParseList(const std::string& json)
{
    std::vector<Entry> res;
    size_t p = json.find("\"images\"");
    if (p == std::string::npos) return res;
    p = json.find('[', p);
    if (p == std::string::npos) return res;

    bool inStr = false;
    int depth = 0;
    size_t objStart = std::string::npos;
    for (size_t i = p + 1; i < json.size(); ++i) {
        const char c = json[i];
        if (inStr) {
            if (c == '\\') { ++i; continue; }
            if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; continue; }
        if (c == '{') {
            if (depth == 0) objStart = i;
            ++depth;
        } else if (c == '}') {
            if (depth > 0 && --depth == 0 && objStart != std::string::npos) {
                ParseEntry(json.substr(objStart, i - objStart + 1), res);
                objStart = std::string::npos;
            }
        } else if (c == ']' && depth == 0) {
            break;
        }
    }
    return res;
}

// ---- HTTP（WinINet）----
bool HttpGet(const std::wstring& url, std::string& out, size_t maxBytes, DWORD timeoutMs)
{
    out.clear();
    HINTERNET hNet = InternetOpenW(kAgent, INTERNET_OPEN_TYPE_PRECONFIG, nullptr, nullptr, 0);
    if (!hNet) return false;

    DWORD t = timeoutMs;
    InternetSetOptionW(hNet, INTERNET_OPTION_CONNECT_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(hNet, INTERNET_OPTION_SEND_TIMEOUT, &t, sizeof(t));
    InternetSetOptionW(hNet, INTERNET_OPTION_RECEIVE_TIMEOUT, &t, sizeof(t));

    DWORD flags = INTERNET_FLAG_RELOAD | INTERNET_FLAG_NO_CACHE_WRITE | INTERNET_FLAG_PRAGMA_NOCACHE;
    if (url.rfind(L"https://", 0) == 0) flags |= INTERNET_FLAG_SECURE;

    HINTERNET hUrl = InternetOpenUrlW(hNet, url.c_str(), nullptr, 0, flags, 0);
    bool ok = false;
    if (hUrl) {
        DWORD status = 0;
        DWORD slen = sizeof(status);
        if (HttpQueryInfoW(hUrl, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &slen, nullptr) &&
            status == 200) {
            ok = true;
            char buf[16384];
            for (;;) {
                DWORD got = 0;
                if (!InternetReadFile(hUrl, buf, sizeof(buf), &got)) { ok = false; break; }
                if (!got) break;
                out.append(buf, got);
                if (out.size() > maxBytes) { ok = false; break; }
            }
            if (ok && out.empty()) ok = false;
        }
        InternetCloseHandle(hUrl);
    }
    InternetCloseHandle(hNet);
    return ok;
}

bool IsImageBytes(const std::string& d)
{
    if (d.size() < 16) return false;
    const unsigned char* p = (const unsigned char*)d.data();
    if (p[0] == 0xFF && p[1] == 0xD8 && p[2] == 0xFF) return true;                 // JPEG
    if (p[0] == 0x89 && p[1] == 'P' && p[2] == 'N' && p[3] == 'G') return true;     // PNG
    if (p[0] == 'B' && p[1] == 'M') return true;                                    // BMP
    return false;
}

bool WriteFileAtomic(const std::wstring& path, const std::string& data)
{
    const std::wstring tmp = path + L".part";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    const size_t wr = fwrite(data.data(), 1, data.size(), f);
    fclose(f);
    if (wr != data.size()) { _wremove(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        _wremove(tmp.c_str());
        return false;
    }
    return true;
}

std::string OneLine(const std::string& s)
{
    std::string out = s;
    for (char& c : out) if (c == '\t' || c == '\r' || c == '\n') c = ' ';
    return out;
}

// 以下 Save/Load/Cleanup 都要求已持有 s.mu
void SaveIndexLocked(State& s)
{
    if (s.dir.empty()) return;
    const std::wstring path = JoinW(s.dir, L"index.txt");
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    for (const Entry& e : s.entries) {
        const std::string line = OneLine(e.file) + "\t" + OneLine(e.url) + "\t" +
                                 OneLine(e.title) + "\t" + OneLine(e.caption) + "\n";
        fwrite(line.data(), 1, line.size(), f);
    }
    fclose(f);
}

void ScanCacheLocked(State& s)
{
    if (!s.dir.empty()) {
        WIN32_FIND_DATAW fd = {};
        const std::wstring pat = JoinW(s.dir, L"bing_*.jpg");
        HANDLE h = FindFirstFileW(pat.c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
                    Entry e;
                    e.file = WideToUtf8(fd.cFileName);
                    if (!e.file.empty()) s.entries.push_back(std::move(e));
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
    }
}

void LoadIndexLocked(State& s)
{
    s.entries.clear();
    if (s.dir.empty()) return;
    const std::wstring path = JoinW(s.dir, L"index.txt");
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) { ScanCacheLocked(s); return; }
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        std::string ln(line);
        while (!ln.empty() && (ln.back() == '\r' || ln.back() == '\n')) ln.pop_back();
        if (ln.empty()) continue;
        Entry e;
        // file \t url \t title \t caption
        size_t p1 = ln.find('\t');
        if (p1 == std::string::npos) { e.file = ln; }
        else {
            e.file = ln.substr(0, p1);
            size_t p2 = ln.find('\t', p1 + 1);
            if (p2 == std::string::npos) e.url = ln.substr(p1 + 1);
            else {
                e.url = ln.substr(p1 + 1, p2 - p1 - 1);
                size_t p3 = ln.find('\t', p2 + 1);
                if (p3 == std::string::npos) e.title = ln.substr(p2 + 1);
                else {
                    e.title = ln.substr(p2 + 1, p3 - p2 - 1);
                    e.caption = ln.substr(p3 + 1);
                }
            }
        }
        if (!e.file.empty() && e.file.find("..") == std::string::npos) s.entries.push_back(std::move(e));
    }
    fclose(f);
    if (s.entries.empty()) ScanCacheLocked(s);
}

void CleanupCache(const std::wstring& dir, const std::vector<Entry>& keep)
{
    if (dir.empty()) return;
    WIN32_FIND_DATAW fd = {};
    const std::wstring pat = JoinW(dir, L"bing_*.jpg");
    HANDLE h = FindFirstFileW(pat.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::string name = WideToUtf8(fd.cFileName);
        bool found = false;
        for (const Entry& e : keep)
            if (e.file == name) { found = true; break; }
        if (!found) {
            const std::wstring full = JoinW(dir, fd.cFileName);
            DeleteFileW(full.c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void WorkerRun()
{
    State& s = S();
    std::wstring dir;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        dir = s.dir;
    }

    std::string body;
    const bool listOk = HttpGet(Utf8ToWide(kListUrl), body, 2 * 1024 * 1024, 12000);
    std::vector<Entry> fresh;
    if (listOk) fresh = ParseList(body);

    if (fresh.empty()) {
        std::lock_guard<std::mutex> lk(s.mu);
        s.busy = false;
        s.lastOk = false;
        s.lastError = listOk ? "empty image list" : "list request failed";
        return;
    }

    {
        std::lock_guard<std::mutex> lk(s.mu);
        s.entries = fresh;
        s.lastOkTick = GetTickCount();
        SaveIndexLocked(s);
    }
    // 注意：不再删除旧 bing_*.jpg —— 壁纸选择器里用户从在线壁纸库下载的原图也缓存在这里，
    // 删掉会让正在使用的在线壁纸下次启动打不开。缓存总量很小（约十几张 × 300KB）。

    int ready = 0;
    for (const Entry& e : fresh) {
        const std::wstring path = JoinW(dir, Utf8ToWide(e.file));
        if (FileExistsW(path)) { ++ready; continue; }
        if (e.url.empty()) continue;
        std::string img;
        if (HttpGet(Utf8ToWide(e.url), img, 16 * 1024 * 1024, 20000) &&
            IsImageBytes(img) && WriteFileAtomic(path, img)) {
            ++ready;
        }
    }

    std::lock_guard<std::mutex> lk(s.mu);
    s.busy = false;
    s.lastOk = (ready > 0);
    s.lastOkTick = GetTickCount();
    s.lastError = s.lastOk ? "" : "download failed";
}


// ---------------------------------------------------------------- 在线壁纸库
std::wstring GalleryThumbDir(const std::wstring& dir)
{
    return dir.empty() ? std::wstring() : JoinW(dir, L"thumbs");
}

void SaveGalleryIndexLocked(State& s)
{
    if (s.dir.empty()) return;
    const std::wstring path = JoinW(s.dir, L"gallery_index.txt");
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    for (const Entry& e : s.gallery) {
        const std::string line = OneLine(e.file) + "\t" + OneLine(e.url) + "\t" +
                                 OneLine(e.title) + "\t" + OneLine(e.caption) + "\n";
        fwrite(line.data(), 1, line.size(), f);
    }
    fclose(f);
}

void LoadGalleryIndexLocked(State& s)
{
    s.gallery.clear();
    if (s.dir.empty()) return;
    const std::wstring path = JoinW(s.dir, L"gallery_index.txt");
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return;
    char line[2048];
    while (fgets(line, sizeof(line), f)) {
        std::string ln(line);
        while (!ln.empty() && (ln.back() == '\r' || ln.back() == '\n')) ln.pop_back();
        if (ln.empty()) continue;
        Entry e;
        size_t p1 = ln.find('\t');
        if (p1 == std::string::npos) { e.file = ln; }
        else {
            e.file = ln.substr(0, p1);
            size_t p2 = ln.find('\t', p1 + 1);
            if (p2 == std::string::npos) e.url = ln.substr(p1 + 1);
            else {
                e.url = ln.substr(p1 + 1, p2 - p1 - 1);
                size_t p3 = ln.find('\t', p2 + 1);
                if (p3 == std::string::npos) e.title = ln.substr(p2 + 1);
                else {
                    e.title = ln.substr(p2 + 1, p3 - p2 - 1);
                    e.caption = ln.substr(p3 + 1);
                }
            }
        }
        if (!e.file.empty() && e.file.find("..") == std::string::npos) s.gallery.push_back(std::move(e));
    }
    fclose(f);
}

std::string AbsBingUrl(std::string url)
{
    size_t amp = 0;
    while ((amp = url.find("&amp;")) != std::string::npos) url.replace(amp, 5, "&");
    if (url.empty()) return url;
    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) return url;
    return std::string("https://www.bing.com") + (url[0] == '/' ? url : "/" + url);
}

void GalleryWorkerRun(bool reuseList)
{
    State& s = S();
    std::wstring dir;
    std::vector<Entry> merged;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        dir = s.dir;
        if (reuseList) merged = s.gallery;      // 列表还新鲜：不重抓列表，只补缺失的缩略图
    }

    if (!reuseList) {
        // 必应每日壁纸历史：idx=0..7 每组 8 张，相邻组有重叠，按文件名去重后最多 15 张
        for (int idx = 0; idx < 8; ++idx) {
            wchar_t urlBuf[160];
            swprintf_s(urlBuf, L"https://www.bing.com/HPImageArchive.aspx?format=js&idx=%d&n=8&mkt=zh-CN", idx);
            std::string body;
            if (!HttpGet(urlBuf, body, 2 * 1024 * 1024, 8000)) continue;
            const std::vector<Entry> part = ParseList(body);
            for (const Entry& e : part) {
                bool dup = false;
                for (const Entry& m : merged)
                    if (m.file == e.file) { dup = true; break; }
                if (!dup) merged.push_back(e);
            }
        }
    }

    if (!merged.empty()) {
        if (!reuseList) {
            std::lock_guard<std::mutex> lk(s.mu);
            s.gallery = merged;
            s.galleryLastOk = true;
            s.galleryOkTick = GetTickCount();
            SaveGalleryIndexLocked(s);
        }
        // 逐张下载缩略图到 online_cache\thumbs\（已存在的跳过）
        const std::wstring tdir = GalleryThumbDir(dir);
        if (!tdir.empty()) {
            CreateDirectoryW(tdir.c_str(), nullptr);
            for (const Entry& e : merged) {
                const std::wstring tp = JoinW(tdir, Utf8ToWide(e.file));
                if (FileExistsW(tp)) continue;
                std::string full = AbsBingUrl(e.url);
                if (full.empty()) continue;
                full += (full.find('?') == std::string::npos ? "?" : "&");
                full += "w=480&h=270&rs=1";
                std::string img;
                if (HttpGet(Utf8ToWide(full), img, 4 * 1024 * 1024, 15000) &&
                    IsImageBytes(img) && WriteFileAtomic(tp, img)) {
                    // ok
                }
            }
        }
    } else {
        std::lock_guard<std::mutex> lk(s.mu);
        s.galleryLastOk = false;
    }

    std::lock_guard<std::mutex> lk(s.mu);
    s.galleryBusy = false;
    s.galleryAttemptTick = GetTickCount();
}

} // namespace

void Init(const std::wstring& cacheDir)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.inited && s.dir == cacheDir) return;
    s.dir = cacheDir;
    s.inited = true;
    if (!cacheDir.empty()) CreateDirectoryW(cacheDir.c_str(), nullptr);
    LoadIndexLocked(s);
    LoadGalleryIndexLocked(s);
}

void Prefetch(bool force)
{
    State& s = S();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.inited || s.dir.empty() || s.busy) return;
        const DWORD now = GetTickCount();

        if (!force) {
            if (s.everAttempted && (DWORD)(now - s.lastAttemptTick) < 60000) return;
            bool allReady = !s.entries.empty();
            if (allReady) {
                for (const Entry& e : s.entries) {
                    if (!FileExistsW(JoinW(s.dir, Utf8ToWide(e.file)))) { allReady = false; break; }
                }
            }
            if (allReady && s.lastOkTick != 0 && (DWORD)(now - s.lastOkTick) < 6u * 3600u * 1000u)
                return;
        }

        s.busy = true;
        s.everAttempted = true;
        s.lastAttemptTick = now;
    }
    std::thread([] { WorkerRun(); }).detach();
}

bool IsFetching()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.busy;
}

bool RecentFailure()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    if (!s.everAttempted || s.busy || s.lastOk) return false;
    return (DWORD)(GetTickCount() - s.lastAttemptTick) < 60000;
}

int ReadyCount()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    int n = 0;
    for (const Entry& e : s.entries)
        if (FileExistsW(JoinW(s.dir, Utf8ToWide(e.file)))) ++n;
    return n;
}

bool NextReady(const std::wstring& currentPath, std::wstring& outPath)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    outPath.clear();
    const int n = (int)s.entries.size();
    if (n <= 0) return false;

    const std::wstring curName = currentPath.empty() ? std::wstring() : FileNameOf(currentPath);
    int cur = -1;
    if (!curName.empty()) {
        for (int i = 0; i < n; ++i) {
            if (EqualsNoCase(Utf8ToWide(s.entries[(size_t)i].file), curName)) { cur = i; break; }
        }
    }
    for (int step = 1; step <= n; ++step) {
        const int i = (cur < 0) ? (step - 1) : ((cur + step) % n);
        const std::wstring path = JoinW(s.dir, Utf8ToWide(s.entries[(size_t)i].file));
        if (FileExistsW(path)) { outPath = path; return true; }
    }
    return false;
}

bool IsOnlinePath(const std::wstring& path)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.dir.empty() || path.empty()) return false;
    std::wstring prefix = s.dir;
    if (!prefix.empty() && prefix.back() != L'\\' && prefix.back() != L'/') prefix += L"\\";
    return StartsWithNoCase(path, prefix);
}

std::wstring TitleFor(const std::wstring& path)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    if (path.empty()) return std::wstring();
    const std::wstring name = FileNameOf(path);
    for (const Entry& e : s.entries) {
        if (EqualsNoCase(Utf8ToWide(e.file), name)) {
            const std::string& t = e.title.empty() ? e.caption : e.title;
            return Utf8ToWide(t);
        }
    }
    for (const Entry& e : s.gallery) {
        if (EqualsNoCase(Utf8ToWide(e.file), name)) {
            const std::string& t = e.title.empty() ? e.caption : e.title;
            return Utf8ToWide(t);
        }
    }
    return std::wstring();
}

// ---------------------------------------------------------------- 在线壁纸库接口
void GalleryPrefetch(bool force)
{
    State& s = S();
    bool reuse = false;
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (!s.inited || s.dir.empty() || s.galleryBusy) return;
        const DWORD now = GetTickCount();
        if (!force) {
            if (s.galleryAttempted && (DWORD)(now - s.galleryAttemptTick) < 60000) return;
            if (s.galleryLastOk && s.galleryOkTick != 0 && !s.gallery.empty() &&
                (DWORD)(now - s.galleryOkTick) < 6u * 3600u * 1000u) {
                reuse = true;       // 列表还新鲜（6 小时内）：不重抓列表，只补缺失的缩略图
            }
        }
        s.galleryBusy = true;
        s.galleryAttempted = true;
        s.galleryAttemptTick = now;
    }
    std::thread([reuse] { GalleryWorkerRun(reuse); }).detach();
}

bool GalleryFetching()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.galleryBusy;
}

bool GalleryFailed()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return !s.galleryBusy && s.galleryAttempted && !s.galleryLastOk && s.gallery.empty();
}

std::vector<GalleryItem> GalleryList()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    std::vector<GalleryItem> out;
    if (s.dir.empty()) return out;
    const std::wstring tdir = GalleryThumbDir(s.dir);
    out.reserve(s.gallery.size());
    for (const Entry& e : s.gallery) {
        GalleryItem g;
        g.file = Utf8ToWide(e.file);
        g.title = Utf8ToWide(e.title.empty() ? e.caption : e.title);
        g.cached = FileExistsW(JoinW(s.dir, g.file));
        g.thumb = !tdir.empty() && FileExistsW(JoinW(tdir, g.file));
        out.push_back(std::move(g));
    }
    return out;
}

std::wstring GalleryDir()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.dir;
}

std::wstring ThumbPathFor(const std::wstring& file)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return JoinW(GalleryThumbDir(s.dir), file);
}

void RequestGalleryFull(const std::wstring& file)
{
    State& s = S();
    {
        std::lock_guard<std::mutex> lk(s.mu);
        if (s.dlBusy || s.dir.empty()) return;
        std::string url;
        for (const Entry& e : s.gallery) {
            if (EqualsNoCase(Utf8ToWide(e.file), file)) { url = AbsBingUrl(e.url); break; }
        }
        if (url.empty()) return;
        s.dlFile = file;
        s.dlUrl = url;
        s.dlBusy = true;
        s.dlDone.clear();
        s.dlError.clear();
    }
    std::thread([] {
        State& s = S();
        std::wstring dir, file;
        std::string url;
        {
            std::lock_guard<std::mutex> lk(s.mu);
            dir = s.dir;
            file = s.dlFile;
            url = s.dlUrl;
        }
        std::string img;
        bool ok = HttpGet(Utf8ToWide(url), img, 24 * 1024 * 1024, 30000) && IsImageBytes(img);
        std::wstring path = JoinW(dir, file);
        if (ok) ok = WriteFileAtomic(path, img);
        std::lock_guard<std::mutex> lk(s.mu);
        s.dlBusy = false;
        if (ok) { s.dlDone = path; s.dlError.clear(); }
        else    { s.dlError = "download failed"; }
    }).detach();
}

bool GalleryDownloading()
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    return s.dlBusy;
}

bool TakeGalleryDownloaded(std::wstring& outPath)
{
    State& s = S();
    std::lock_guard<std::mutex> lk(s.mu);
    if (s.dlDone.empty()) return false;
    outPath = s.dlDone;
    s.dlDone.clear();
    return true;
}

} // namespace onlinephotos
