#include "search.h"
#include "config.h"
#include "icons.h"

#include <windows.h>
#include <windowsx.h>
#include <commctrl.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <uxtheme.h>
#include <cstdio>
#include <ctime>
#include <algorithm>
#include <cmath>
#include <thread>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "uxtheme.lib")

namespace dwsearch {

// ---------------------------------------------------------------- 索引

// 索引条目（内部用）：所有路径按 UTF-8 拼进同一个连续缓冲区（arena），每条记录只存 12 字节元数据。
// 之前是用 std::vector<Rec>（每条一个 std::wstring 单独堆分配，~190 字节/条），120 万条约 230MB
// 常驻私有内存。现在缓存文件本身就是「头 + Idx 数组 + arena」，启动时 mmap 只读映射、零拷贝直接查，
// 常驻私有内存 ≈ 0（文件页是干净的共享页，系统随时可回收）。
// 8 字节压缩成 12 字节定长 + 每条路径后带 '\0'，查询时代码按指针遍历，构建/查询共用同一套逻辑。
struct Idx {
    uint32_t off;       // 路径在 arena 里的字节偏移
    uint16_t len;       // 路径 UTF-8 字节数（不含结尾 0）
    uint16_t nameLen;   // 名字（路径最后一段）的字节数
    uint8_t  cat;
    uint8_t  isDir;
    uint8_t  onDesk;    // 保留位（查询时按当前桌面目录实时判断，避免改写只读映射）
    uint8_t  pad;
};
static_assert(sizeof(Idx) == 12, "Idx must be 12 bytes");

static CRITICAL_SECTION g_cs;
static bool   g_csInit = false;
static volatile LONG g_ready = 0;
static volatile LONG g_started = 0;
static volatile LONG g_busy = 0;         // 正在扫描
static volatile LONG g_scanned = 0;      // 已扫描条目数（状态栏显示）
static const size_t kMaxItems = 1200000;

// 索引在内存里的视图：正常来自 mmap 的只读缓存文件；缓存写盘失败时退化成 ownIdx/ownArena 两块堆内存
struct IndexStore {
    const Idx*  idx = nullptr;
    size_t      count = 0;
    const char* arena = nullptr;
    std::vector<Idx> ownIdx;
    std::string      ownArena;
    HANDLE hFile = INVALID_HANDLE_VALUE;
    HANDLE hMap  = nullptr;
    void*  mapBase = nullptr;

    void Reset() {
        idx = nullptr; count = 0; arena = nullptr;
        if (mapBase) { UnmapViewOfFile(mapBase); mapBase = nullptr; }
        if (hMap) { CloseHandle(hMap); hMap = nullptr; }
        if (hFile != INVALID_HANDLE_VALUE) { CloseHandle(hFile); hFile = INVALID_HANDLE_VALUE; }
        if (!ownIdx.empty()) { std::vector<Idx>().swap(ownIdx); }
        if (!ownArena.empty()) { std::string().swap(ownArena); }
    }
    void FromOwn() {
        if (ownIdx.empty()) { idx = nullptr; count = 0; arena = nullptr; return; }
        idx = ownIdx.data(); count = ownIdx.size(); arena = ownArena.c_str();
    }
};
static IndexStore g_store;
static std::string g_deskLowUtf8;        // 桌面目录（UTF-8、ASCII 小写、结尾带反斜杠）

static void Lock()   { if (!g_csInit) { InitializeCriticalSection(&g_cs); g_csInit = true; } EnterCriticalSection(&g_cs); }
static void Unlock() { LeaveCriticalSection(&g_cs); }

static inline int AsciiLower(int c) { return (c >= 'A' && c <= 'Z') ? c + 32 : c; }

// UTF-8 字节串的大小写不敏感子串/前缀匹配：只折叠 ASCII 字母（UTF-8 里 ASCII 字节永不作为多字节序列的
// 续字节出现，所以逐字节折叠对中文等非 ASCII 内容是精确匹配、不会误伤）。
static bool Utf8Contains(const char* s, size_t len, const std::string& needle)
{
    const size_t m = needle.size();
    if (m == 0) return true;
    if (len < m) return false;
    const char* end = s + len - m;
    const int first = AsciiLower((unsigned char)needle[0]);
    for (const char* p = s; p <= end; ++p) {
        if (AsciiLower((unsigned char)*p) != first) continue;
        size_t i = 1;
        for (; i < m; ++i)
            if (AsciiLower((unsigned char)p[i]) != AsciiLower((unsigned char)needle[i])) break;
        if (i == m) return true;
    }
    return false;
}
static inline bool Utf8StartsWith(const char* s, size_t len, const std::string& t)
{
    if (len < t.size()) return false;
    for (size_t i = 0; i < t.size(); ++i)
        if (AsciiLower((unsigned char)s[i]) != AsciiLower((unsigned char)t[i])) return false;
    return true;
}
static inline bool Utf8Equals(const char* s, size_t len, const std::string& t)
{
    return len == t.size() && Utf8StartsWith(s, len, t);
}

static std::string ToUtf8(const wchar_t* s, int n)
{
    if (!s || n <= 0) return std::string();
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, s, n, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return std::string();
    std::string out((size_t)bytes, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s, n, &out[0], bytes, nullptr, nullptr);
    return out;
}
static std::wstring FromUtf8(const char* s, int bytes)
{
    if (!s || bytes <= 0) return std::wstring();
    const int wn = MultiByteToWideChar(CP_UTF8, 0, s, bytes, nullptr, 0);
    if (wn <= 0) return std::wstring();
    std::wstring out((size_t)wn, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s, bytes, &out[0], wn);
    return out;
}

static inline const char* NameOf(const char* arena, const Idx& r)
{
    const char* p = arena + r.off;
    if (r.nameLen == 0 || r.nameLen > r.len) return p;
    return p + (r.len - r.nameLen);
}
static inline size_t NameLenOf(const Idx& r)
{
    return (r.nameLen == 0 || r.nameLen > r.len) ? (size_t)r.len : (size_t)r.nameLen;
}

static bool IsUnderDeskUtf8(const char* p, size_t len)
{
    const size_t n = g_deskLowUtf8.size();
    if (n == 0 || len < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (AsciiLower((unsigned char)p[i]) != (unsigned char)g_deskLowUtf8[i]) return false;
    return true;
}

static bool EndsWithNoCaseUtf8(const char* s, size_t len, const char* tail)
{
    const size_t n = strlen(tail);
    if (len < n) return false;
    return Utf8Equals(s + len - n, n, std::string(tail, n));
}

static int CatOf(const char* path, size_t len, bool isDir)
{
    if (isDir) return 7;
    static const char* kImg[] = { ".png", ".jpg", ".jpeg", ".gif", ".bmp", ".webp",
                                  ".psd", ".ai", ".tif", ".tiff", ".svg", ".ico", ".heic", nullptr };
    static const char* kMed[] = { ".mp4", ".mkv", ".avi", ".mov", ".wmv", ".flv", ".webm",
                                  ".mp3", ".wav", ".flac", ".m4a", ".aac", ".wma", nullptr };
    static const char* kDoc[] = { ".doc", ".docx", ".xls", ".xlsx", ".ppt", ".pptx", ".pdf",
                                  ".txt", ".md", ".csv", ".rtf", ".wps", ".et", ".dps", nullptr };
    static const char* kPrg[] = { ".exe", ".lnk", ".msi", ".bat", ".cmd", ".url", nullptr };
    static const char* kArc[] = { ".zip", ".rar", ".7z", ".tar", ".gz", ".bz2", ".xz", ".iso", nullptr };
    for (int i = 0; kImg[i]; ++i) if (EndsWithNoCaseUtf8(path, len, kImg[i])) return 4;
    for (int i = 0; kMed[i]; ++i) if (EndsWithNoCaseUtf8(path, len, kMed[i])) return 5;
    for (int i = 0; kDoc[i]; ++i) if (EndsWithNoCaseUtf8(path, len, kDoc[i])) return 2;
    for (int i = 0; kPrg[i]; ++i) if (EndsWithNoCaseUtf8(path, len, kPrg[i])) return 3;
    for (int i = 0; kArc[i]; ++i) if (EndsWithNoCaseUtf8(path, len, kArc[i])) return 6;
    return 8;
}

static bool SkipDir(const wchar_t* name)
{
    static const wchar_t* kSkip[] = {
        L"AppData", L"node_modules", L".git", L"$RECYCLE.BIN", L"System Volume Information",
        L"WindowsApps", L"Windows", L"WinSxS", L"DriverStore", L"Package Cache",
        L"Temp", L"tmp", L"Cache", L"CacheStorage", L"%TEMP%", nullptr
    };
    for (int i = 0; kSkip[i]; ++i) if (_wcsicmp(name, kSkip[i]) == 0) return true;
    return name[0] == L'.' && name[1] != 0;
}

// 扫描期的构建器：直接往 12 字节定长数组 + UTF-8 arena 追加，不再给每条路径做一次堆分配
struct IndexBuilder {
    std::vector<Idx> idx;
    std::string arena;

    void Add(const std::wstring& full, const wchar_t* name, bool isDir)
    {
        if (idx.size() >= kMaxItems) return;
        const std::string u8 = ToUtf8(full.c_str(), (int)full.size());
        if (u8.empty() || u8.size() > 60000) return;        // 极深路径（>60KB）不入索引，保证 uint16 不溢出
        const std::string nu8 = ToUtf8(name, (int)wcslen(name));
        Idx r = {};
        r.off = (uint32_t)arena.size();
        r.len = (uint16_t)u8.size();
        r.nameLen = (uint16_t)(nu8.size() > u8.size() ? u8.size() : nu8.size());
        r.isDir = isDir ? 1 : 0;
        r.cat = (uint8_t)CatOf(u8.c_str(), u8.size(), isDir);
        r.onDesk = IsUnderDeskUtf8(u8.c_str(), u8.size()) ? 1 : 0;
        arena.append(u8);
        arena.push_back('\0');
        idx.push_back(r);
    }
};

// 用显式栈扫整棵树（不递归：全盘扫描树深可能上万，递归会爆栈）
static void ScanTree(const std::wstring& root, IndexBuilder& out)
{
    struct Item { std::wstring dir; int depth; };
    std::vector<Item> stack;
    stack.push_back({ root, 0 });
    int tick = 0;
    while (!stack.empty()) {
        if (out.idx.size() >= kMaxItems) return;
        Item cur = std::move(stack.back());
        stack.pop_back();
        if (cur.depth > 16) continue;
        WIN32_FIND_DATAW fd = {};
        std::wstring pattern = cur.dir;
        if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
        pattern += L"*";
        HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch,
                                    nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (h == INVALID_HANDLE_VALUE) continue;
        std::wstring base = cur.dir;
        if (!base.empty() && base.back() == L'\\') base.pop_back();
        do {
            const wchar_t* nm = fd.cFileName;
            if (nm[0] == L'.' && (nm[1] == 0 || (nm[1] == L'.' && nm[2] == 0))) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // 符号链接/挂载点：跳过，免得绕圈
            const bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            if (isDir && SkipDir(nm)) continue;
            std::wstring full = base + L"\\" + nm;
            out.Add(full, nm, isDir);
            if (isDir) stack.push_back({ std::move(full), cur.depth + 1 });
            if ((++tick & 2047) == 0) InterlockedExchange(&g_scanned, (LONG)out.idx.size());
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
}

static std::wstring CachePath()
{
    wchar_t buf[MAX_PATH] = {};
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", buf, MAX_PATH)) return std::wstring();
    std::wstring dir = std::wstring(buf) + L"\\3A WallMotion";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir + L"\\search_index.bin";
}

static const unsigned kCacheMagic = 0x33415353;   // 'SSA3'
static const unsigned kCacheVer   = 2;            // v2：UTF-8 arena + 定长 Idx 数组，可整文件 mmap 直接查询
// 文件布局：[magic 4][ver 4][stamp 8][count 4][arenaBytes 8] [Idx × count] [arena（每条路径以 '\0' 结尾）]
static const unsigned long long kCacheHdr = 28;

static bool SaveCache(const std::vector<Idx>& idx, const std::string& arena)
{
    const std::wstring p = CachePath();
    if (p.empty()) return false;
    const std::wstring tmp = p + L".tmp";
    FILE* f = _wfopen(tmp.c_str(), L"wb");
    if (!f) return false;
    const unsigned long long stamp = (unsigned long long)time(nullptr);
    const unsigned count = (unsigned)idx.size();
    const unsigned long long arenaBytes = (unsigned long long)arena.size();
    bool ok = fwrite(&kCacheMagic, 4, 1, f) == 1 && fwrite(&kCacheVer, 4, 1, f) == 1 &&
              fwrite(&stamp, 8, 1, f) == 1 && fwrite(&count, 4, 1, f) == 1 &&
              fwrite(&arenaBytes, 8, 1, f) == 1;
    if (ok && count) ok = fwrite(idx.data(), sizeof(Idx), count, f) == count;
    if (ok && arenaBytes) ok = fwrite(arena.data(), 1, (size_t)arenaBytes, f) == (size_t)arenaBytes;
    if (fclose(f) != 0) ok = false;
    if (!ok) { DeleteFileW(tmp.c_str()); return false; }
    if (!MoveFileExW(tmp.c_str(), p.c_str(), MOVEFILE_REPLACE_EXISTING)) { DeleteFileW(tmp.c_str()); return false; }
    return true;
}

// 缓存是「开机就能搜」的关键：全盘扫一遍要几十秒到几分钟，不能每次启动都等。
// v2 直接 mmap 只读映射：不拷贝、不分配堆内存，文件页由系统按需读入、随时可回收（不计入私有内存）。
static bool LoadCache(int maxAgeHours)
{
    const std::wstring p = CachePath();
    if (p.empty()) return false;
    HANDLE hf = CreateFileW(p.c_str(), GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER fsz = {};
    if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart < (LONGLONG)kCacheHdr) { CloseHandle(hf); return false; }
    const unsigned long long size = (unsigned long long)fsz.QuadPart;
    HANDLE hm = CreateFileMappingW(hf, nullptr, PAGE_READONLY, 0, 0, nullptr);
    if (!hm) { CloseHandle(hf); return false; }
    const void* base = MapViewOfFile(hm, FILE_MAP_READ, 0, 0, 0);
    if (!base) { CloseHandle(hm); CloseHandle(hf); return false; }

    const char* b = (const char*)base;
    unsigned magic = 0, ver = 0, count = 0;
    unsigned long long stamp = 0, arenaBytes = 0;
    memcpy(&magic, b, 4); memcpy(&ver, b + 4, 4); memcpy(&stamp, b + 8, 8);
    memcpy(&count, b + 16, 4); memcpy(&arenaBytes, b + 20, 8);
    bool ok = magic == kCacheMagic && ver == kCacheVer && count > 0 && count <= kMaxItems;
    if (ok) {
        const unsigned long long now = (unsigned long long)time(nullptr);
        if (stamp > now || now - stamp > (unsigned long long)maxAgeHours * 3600ull) ok = false;
    }
    const unsigned long long idxBytes = (unsigned long long)count * sizeof(Idx);
    if (ok && (size - kCacheHdr < idxBytes || size - kCacheHdr - idxBytes < arenaBytes)) ok = false;
    const Idx* ix = ok ? (const Idx*)(b + kCacheHdr) : nullptr;
    const char* ar = ok ? (b + kCacheHdr + idxBytes) : nullptr;
    for (unsigned i = 0; ok && i < count; ++i) {
        const unsigned long long endOff = (unsigned long long)ix[i].off + ix[i].len + 1ull;
        if (!ix[i].len || (unsigned long long)ix[i].off > arenaBytes || endOff > arenaBytes ||
            ix[i].nameLen > ix[i].len || ar[ix[i].off + ix[i].len] != '\0') ok = false;
    }
    if (!ok) { UnmapViewOfFile(base); CloseHandle(hm); CloseHandle(hf); return false; }

    Lock();
    g_store.Reset();
    g_store.idx = ix; g_store.count = count; g_store.arena = ar;
    g_store.hFile = hf; g_store.hMap = hm; g_store.mapBase = (void*)base;
    Unlock();
    InterlockedExchange(&g_ready, 1);
    return true;
}

static void InitDesktopPrefix()
{
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &p)) && p) {
        std::wstring s = p;
        if (!s.empty() && s.back() != L'\\') s += L'\\';
        for (wchar_t& c : s) c = (wchar_t)towlower(c);
        g_deskLowUtf8 = ToUtf8(s.c_str(), (int)s.size());
        for (char& c : g_deskLowUtf8) if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
        CoTaskMemFree(p);
    }
}

static void BuildIndex()
{
    IndexBuilder fresh;
    fresh.idx.reserve(300000);
    if (g_deskLowUtf8.empty()) InitDesktopPrefix();
    InterlockedExchange(&g_scanned, 0);

    // 所有固定磁盘（Everything 那样全盘搜；Windows/AppData 这类噪声目录在 SkipDir 里跳过）
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        wchar_t root[8] = { (wchar_t)(L'A' + i), L':', L'\\', 0 };
        if (GetDriveTypeW(root) != DRIVE_FIXED) continue;
        ScanTree(std::wstring(root, 3), fresh);
        if (fresh.idx.size() >= kMaxItems) break;
    }

    // 开始菜单里的程序（AppData 被跳过了，这里补回来）
    wchar_t buf[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH)) {
        ScanTree(std::wstring(buf) + L"\\Microsoft\\Windows\\Start Menu\\Programs", fresh);
    }
    if (GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH)) {
        ScanTree(std::wstring(buf) + L"\\Microsoft\\Windows\\Start Menu\\Programs", fresh);
    }

    const bool saved = SaveCache(fresh.idx, fresh.arena);
    size_t total = 0;
    {
        Lock();
        g_store.Reset();
        g_store.ownIdx.swap(fresh.idx);
        g_store.ownArena.swap(fresh.arena);
        g_store.FromOwn();
        total = g_store.count;
        Unlock();
    }
    InterlockedExchange(&g_scanned, (LONG)total);
    InterlockedExchange(&g_ready, 1);
    // 写盘成功就改用 mmap 只读视图，把构建期这 ~90MB 堆内存立刻释放掉
    if (saved) LoadCache(24);
}

void EnsureIndex()
{
    if (InterlockedCompareExchange(&g_started, 1, 0) != 0) return;
    std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // 有缓存就直接用（24h 内），没有才全盘扫；都不用等，UI 先开
        if (!LoadCache(24)) {
            InterlockedExchange(&g_busy, 1);
            BuildIndex();
            InterlockedExchange(&g_busy, 0);
        }
        CoUninitialize();
    }).detach();
}

void RebuildIndex()
{
    if (InterlockedCompareExchange(&g_busy, 1, 0) != 0) return;   // 已经在扫
    DeleteFileW(CachePath().c_str());
    {
        Lock();
        g_store.Reset();
        Unlock();
    }
    InterlockedExchange(&g_ready, 0);
    InterlockedExchange(&g_started, 1);
    std::thread([] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        BuildIndex();
        InterlockedExchange(&g_busy, 0);
        CoUninitialize();
    }).detach();
}

bool IndexReady() { return g_ready != 0; }
bool IndexBusy()  { return g_busy != 0; }
int  ScannedCount() { return g_scanned; }

int IndexCount()
{
    Lock();
    const int n = (int)g_store.count;
    Unlock();
    return n;
}

// 空格分词：每个词都要命中（与匹配），和 Everything 的默认行为一致。
static void SplitTerms(const std::wstring& q, std::vector<std::wstring>& terms, bool& pathOnly)
{
    pathOnly = false;
    std::wstring cur;
    for (size_t i = 0; i <= q.size(); ++i) {
        if (i == q.size() || q[i] == L' ') {
            if (cur == L"path:" || cur == L"路径:") pathOnly = true;
            else if (cur.size() > 5 && (_wcsnicmp(cur.c_str(), L"path:", 5) == 0)) {
                pathOnly = true;
                cur = cur.substr(5);
                if (!cur.empty()) terms.push_back(cur);
            } else if (!cur.empty()) terms.push_back(cur);
            cur.clear();
        } else {
            cur += q[i];
        }
    }
}

std::vector<Entry> Query(const std::wstring& q, int filter, int maxN)
{
    std::vector<Entry> out;
    if (q.empty()) return out;

    std::vector<std::wstring> terms;
    bool pathOnly = false;
    SplitTerms(q, terms, pathOnly);
    if (terms.empty()) return out;
    std::vector<std::string> u8terms;
    u8terms.reserve(terms.size());
    for (const std::wstring& t : terms) u8terms.push_back(ToUtf8(t.c_str(), (int)t.size()));

    // 关键：不再整份拷贝索引。锁内只挑出命中下标，出锁后再组装结果。
    struct Hit { int score; uint16_t nl; unsigned idx; };
    std::vector<Hit> hits;
    hits.reserve(512);

    Lock();
    const Idx* ix = g_store.idx;
    const size_t total = g_store.count;
    const char* arena = g_store.arena;
    if (!ix || !arena || total == 0) { Unlock(); return out; }
    for (unsigned i = 0; i < total; ++i) {
        const Idx& r = ix[i];
        const char* p = arena + r.off;
        if (filter == 1 && !IsUnderDeskUtf8(p, r.len)) continue;
        if (filter == 2 && r.cat != 2) continue;
        if (filter == 3 && r.cat != 3) continue;
        if (filter == 4 && r.cat != 4) continue;
        if (filter == 5 && r.cat != 5) continue;
        if (filter == 6 && r.cat != 6) continue;
        if (filter == 7 && !r.isDir) continue;
        if (filter == 8 && r.cat != 8) continue;

        const char* nm = NameOf(arena, r);
        const size_t nmlen = NameLenOf(r);
        bool all = true;
        for (const std::string& t : u8terms) {
            if (!Utf8Contains(nm, nmlen, t)) { all = false; break; }
        }
        int score = -1;
        if (all) {
            const std::string& t0 = u8terms[0];
            if (nmlen == t0.size() && Utf8Equals(nm, nmlen, t0)) score = 0;
            else if (Utf8StartsWith(nm, nmlen, t0)) score = 1;
            else score = 2;
        }
        if (score < 0) {
            // 名字里没有：再按整条路径碰一次（path: 时必走这一支）
            bool allPath = true;
            for (const std::string& t : u8terms) {
                if (!Utf8Contains(p, r.len, t)) { allPath = false; break; }
            }
            if (allPath) score = 3;
            else continue;
        }
        hits.push_back({ score, (uint16_t)nmlen, i });
        if (hits.size() >= 8000) break;
    }
    Unlock();

    std::stable_sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.score != b.score) return a.score < b.score;
        if (a.nl != b.nl) return a.nl < b.nl;
        return a.idx < b.idx;
    });

    const int n = std::min((int)hits.size(), maxN);
    out.reserve(n);
    Lock();
    ix = g_store.idx; arena = g_store.arena;
    for (int i = 0; ix && arena && i < n; ++i) {
        if (hits[i].idx >= g_store.count) continue;
        const Idx& r = ix[hits[i].idx];
        const char* p = arena + r.off;
        const char* nm = NameOf(arena, r);
        Entry e;
        e.name = FromUtf8(nm, (int)NameLenOf(r));
        e.path = FromUtf8(p, (int)r.len);
        e.isDir = r.isDir != 0;
        e.onDesktop = IsUnderDeskUtf8(p, r.len);
        e.cat = r.cat;
        out.push_back(std::move(e));
    }
    Unlock();
    return out;
}

// ---------------------------------------------------------------- 搜索窗

static HWND  s_wnd = nullptr;
static HWND  s_edit = nullptr;
static HWND  s_list = nullptr;
static WNDPROC s_editProc = nullptr;
static HFONT s_font = nullptr, s_fontT = nullptr, s_fontBold = nullptr, s_fontSmall = nullptr;
static HBRUSH s_bg = nullptr, s_bgEdit = nullptr, s_bgPanel = nullptr;
static HIMAGELIST s_imgs = nullptr;
static std::vector<Entry> s_results;
static wchar_t s_initial[256] = {};
static volatile LONG s_open = 0;

static int   s_filter = 0;
static int   s_hoverPill = -1;
static bool  s_hoverClose = false;
static bool  s_tracking = false;
static std::wstring s_status;

enum { ID_EDIT = 1001, ID_LIST, ID_TIMER = 2001 };

static const wchar_t* kPillNames[] = {
    L"全部", L"桌面", L"文档", L"应用程序", L"图片", L"音视频", L"压缩包", L"文件夹", L"其他"
};
static const int kPillCount = 9;

static RECT s_rcField = {}, s_rcList = {}, s_rcClose = {}, s_rcCard = {}, s_rcHeader = {};
static RECT s_pillRect[9] = {};
static int  s_col0 = 320;

// ---------------------------------------------------------------- 浅色玻璃主题
// 说明：试过 SetWindowCompositionAttribute(ACCENT_ENABLE_ACRYLICBLURBEHIND) 让窗口真亚克力透出壁纸，
// 但亚克力窗口的红定向表面与 GDI 文字 / EDIT / ListView 子控件合成时文字会整片丢失（实测：子控件文字变透明/发白，
// PrimeAlpha 之类的补丁也不稳定）。这里改为不透明绘制：整窗铺浅色渐变底，再叠半透明白色圆角卡片做「玻璃」层次，
// 所有 GDI 文字与子控件都能稳定显示。

// 圆角矩形（支持半透明填充/描边、抗锯齿）：画到 32bpp 预乘 DIB 再 AlphaBlend 到 dc。
// 半透明元素叠在不透明浅色底上，得到柔和的毛玻璃层次。
// 圆角矩形（支持半透明填充/描边，抗锯齿）：画到 32bpp 预乘 DIB 再 AlphaBlend 到 dc。
// 半透明元素压在亚克力底上会透出模糊的背景色，得到“毛玻璃面板”的质感。
static void BlendRound(HDC dc, const RECT& r, int rad, COLORREF fill, int fillAlpha,
                       COLORREF border, int borderAlpha, int bw = 1)
{
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = -h;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); if (mem) DeleteDC(mem); return; }
    HGDIOBJ old = SelectObject(mem, bmp);
    memset(bits, 0, (size_t)w * h * 4);

    const float fr = (float)GetRValue(fill), fg = (float)GetGValue(fill), fb = (float)GetBValue(fill);
    const float br = (float)GetRValue(border), bg = (float)GetGValue(border), bb = (float)GetBValue(border);
    const float radF = (float)rad;
    const float cx = w * 0.5f, cy = h * 0.5f;
    const float hx = std::max(0.0f, w * 0.5f - radF), hy = std::max(0.0f, h * 0.5f - radF);
    const float fa = (float)fillAlpha / 255.0f, ba = (float)borderAlpha / 255.0f;
    BYTE* p = (BYTE*)bits;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            float qx = fabsf((float)x + 0.5f - cx) - hx;
            float qy = fabsf((float)y + 0.5f - cy) - hy;
            if (qx < 0) qx = 0;
            if (qy < 0) qy = 0;
            const float dist = sqrtf(qx * qx + qy * qy) - radF;      // 负值在内部
            float covO = 0.5f - dist;
            if (covO <= 0) continue;
            if (covO > 1) covO = 1;
            float covI = 0.5f - (dist + (float)bw);
            if (covI < 0) covI = 0;
            if (covI > 1) covI = 1;
            // 填充覆盖在「外」上，描边覆盖在「填充」上（都是 source-over 预乘合成）
            float a = covO * fa;
            float pr = fr * a, pg = fg * a, pb = fb * a;
            const float a2 = (covO - covI) * ba;
            if (a2 > 0.0f) {
                pr = br * a2 + pr * (1.0f - a2);
                pg = bg * a2 + pg * (1.0f - a2);
                pb = bb * a2 + pb * (1.0f - a2);
                a = a2 + a * (1.0f - a2);
            }
            if (a <= 0.0f) continue;
            BYTE* q = p + ((size_t)y * w + x) * 4;
            q[0] = (BYTE)(pb > 255 ? 255 : pb);
            q[1] = (BYTE)(pg > 255 ? 255 : pg);
            q[2] = (BYTE)(pr > 255 ? 255 : pr);
            q[3] = (BYTE)(a * 255.0f > 255 ? 255 : a * 255.0f);
        }
    }
    BLENDFUNCTION bf = { AC_SRC_OVER, 0, 255, AC_SRC_ALPHA };
    AlphaBlend(dc, r.left, r.top, w, h, mem, 0, 0, w, h, bf);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
}

static void FillRound(HDC dc, const RECT& r, int rad, COLORREF fill, COLORREF border, int bw = 1)
{
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, bw, border);
    HGDIOBJ ob = SelectObject(dc, br);
    HGDIOBJ op = SelectObject(dc, pen);
    RoundRect(dc, r.left, r.top, r.right, r.bottom, rad * 2, rad * 2);
    SelectObject(dc, ob);
    SelectObject(dc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static int ImgForCat(int cat)
{
    switch (cat) {
    case 2:  return 1;   // 文档
    case 3:  return 2;   // 程序
    case 4:  return 3;   // 图片
    case 5:  return 4;   // 音视频
    case 6:  return 5;   // 压缩
    case 7:  return 6;   // 文件夹
    default: return 7;   // 其他
    }
}

static void AddDot(HIMAGELIST himl, COLORREF c)
{
    BITMAPINFO bi = {};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = 16;
    bi.bmiHeader.biHeight      = -16;
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) { if (bmp) DeleteObject(bmp); return; }
    const int R = GetRValue(c), G = GetGValue(c), B = GetBValue(c);
    BYTE* p = (BYTE*)bits;
    for (int y = 0; y < 16; ++y) {
        for (int x = 0; x < 16; ++x) {
            const float dx = (float)x + 0.5f - 8.0f, dy = (float)y + 0.5f - 8.0f;
            const float d = dx * dx + dy * dy;
            BYTE* q = p + (y * 16 + x) * 4;
            if (d <= 26.0f) {
                const float a = (d > 18.0f) ? (26.0f - d) / 8.0f : 1.0f;
                q[0] = (BYTE)B; q[1] = (BYTE)G; q[2] = (BYTE)R;
                q[3] = (BYTE)(a * 255.0f);
            }
        }
    }
    ImageList_Add(himl, bmp, nullptr);
    DeleteObject(bmp);
}

static void RunQuery()
{
    wchar_t q[256] = {};
    GetWindowTextW(s_edit, q, 256);
    s_results = Query(q, s_filter, 500);

    SendMessageW(s_list, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(s_list);
    for (int i = 0; i < (int)s_results.size(); ++i) {
        LVITEMW it = {};
        it.mask    = LVIF_TEXT | LVIF_IMAGE;
        it.iItem   = i;
        it.pszText = (LPWSTR)s_results[i].name.c_str();
        it.iImage  = ImgForCat(s_results[i].cat);
        ListView_InsertItem(s_list, &it);
        std::wstring dir = s_results[i].path;
        const size_t p = dir.find_last_of(L'\\');
        if (p != std::wstring::npos) dir = dir.substr(0, p);
        ListView_SetItemText(s_list, i, 1, (LPWSTR)dir.c_str());
    }
    SendMessageW(s_list, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(s_list, nullptr, TRUE);

    wchar_t st[160] = {};
    if (IndexBusy())
        swprintf_s(st, L"正在建立全盘索引…（已扫描 %d 项，期间可继续搜已有结果）", ScannedCount());
    else if (!IndexReady())
        swprintf_s(st, L"索引准备中…");
    else if (q[0] == 0)
        swprintf_s(st, L"已索引 %d 个本地条目 · 输入关键字开始搜索（F5 重建索引）", IndexCount());
    else
        swprintf_s(st, L"找到 %d 个结果", (int)s_results.size());
    s_status = st;
    if (s_wnd) InvalidateRect(s_wnd, nullptr, FALSE);
}

static void OpenSelected()
{
    int sel = ListView_GetNextItem(s_list, -1, LVNI_SELECTED);
    if (sel < 0) sel = 0;
    if (sel < 0 || sel >= (int)s_results.size()) return;
    ShellExecuteW(nullptr, L"open", s_results[sel].path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// Ctrl+Enter：打开所在位置（Everything 的习惯操作）
static void LocateSelected()
{
    int sel = ListView_GetNextItem(s_list, -1, LVNI_SELECTED);
    if (sel < 0) sel = 0;
    if (sel < 0 || sel >= (int)s_results.size()) return;
    const std::wstring param = L"/select,\"" + s_results[sel].path + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", param.c_str(), nullptr, SW_SHOWNORMAL);
}

static LRESULT CALLBACK EditProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    if (m == WM_RBUTTONUP || m == WM_CONTEXTMENU) {   // 搜索框右键：剪切/复制/粘贴/全选
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (m == WM_CONTEXTMENU) {
            if (pt.x == -1 && pt.y == -1) { RECT rc; GetWindowRect(h, &rc); pt.x = rc.left + 8; pt.y = rc.bottom - 2; }
        } else {
            ClientToScreen(h, &pt);
        }
        WmShowTextEditMenu(h, pt);
        return 0;
    }
    if (m == WM_KEYDOWN) {
        const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (w == VK_RETURN) { if (ctrl) LocateSelected(); else OpenSelected(); return 0; }
        if (w == VK_F5) {
            RebuildIndex();
            SetTimer(s_wnd, ID_TIMER + 1, 500, nullptr);
            RunQuery();
            return 0;
        }
        if (w == VK_DOWN) {
            SetFocus(s_list);
            if (ListView_GetItemCount(s_list) > 0)
                ListView_SetItemState(s_list, 0, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
            return 0;
        }
        if (w == VK_ESCAPE) { DestroyWindow(s_wnd); return 0; }
    }
    if (m == WM_PAINT) {
        // 先让 EDIT 自绘背景与文字，再叠加占位提示（系统未启用视觉样式时 EM_SETCUEBANNER 不生效）
        const LRESULT r = CallWindowProcW(s_editProc, h, m, w, l);
        if (GetWindowTextLengthW(h) == 0) {
            HDC dc = GetDC(h);
            RECT rc = {};
            GetClientRect(h, &rc);
            HGDIOBJ of = SelectObject(dc, s_font);
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(148, 163, 184));
            RECT rt = { 4, 0, rc.right - 4, rc.bottom };
            DrawTextW(dc, L"搜索本地文件、文件夹、程序…", -1, &rt,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SelectObject(dc, of);
            ReleaseDC(h, dc);
        }
        return r;
    }
    if (m == WM_SETFOCUS || m == WM_KILLFOCUS) {
        if (s_wnd) InvalidateRect(s_wnd, nullptr, FALSE);
        InvalidateRect(h, nullptr, TRUE);
    }
    if (m == WM_CHAR && w == VK_RETURN) return 0;
    return CallWindowProcW(s_editProc, h, m, w, l);
}

static void Layout(HWND h)
{
    RECT rc = {};
    GetClientRect(h, &rc);
    const int W = rc.right, H = rc.bottom;
    const int pad = 24;

    s_rcHeader = { 0, 0, W, 64 };
    s_rcClose  = { W - 48, 16, W - 20, 44 };
    s_rcField  = { pad, 72, W - pad, 72 + 46 };
    MoveWindow(s_edit, s_rcField.left + 50, s_rcField.top + 11,
               (s_rcField.right - s_rcField.left) - 68, 24, TRUE);

    // 分类胶囊自适应宽度（按字体实际文字宽度）
    HDC dc = GetDC(h);
    HGDIOBJ of = SelectObject(dc, s_fontT);
    int x = pad;
    for (int i = 0; i < kPillCount; ++i) {
        SIZE sz = {};
        GetTextExtentPoint32W(dc, kPillNames[i], (int)wcslen(kPillNames[i]), &sz);
        int w = sz.cx + 28;
        if (w < 48) w = 48;
        s_pillRect[i] = { x, 134, x + w, 164 };
        x += w + 8;
    }
    SelectObject(dc, of);
    ReleaseDC(h, dc);

    s_rcCard = { pad, 178, W - pad, H - 56 };
    // 顶部 24px 留给自绘的深色表头（名称 / 位置），ListView 取消系统亮色表头
    s_rcList = { pad + 8, 210, W - pad - 8, H - 64 };
    MoveWindow(s_list, s_rcList.left, s_rcList.top,
               s_rcList.right - s_rcList.left, s_rcList.bottom - s_rcList.top, TRUE);
    const int lw = s_rcList.right - s_rcList.left;
    s_col0 = std::min(320, lw * 45 / 100);
    ListView_SetColumnWidth(s_list, 0, s_col0);
    ListView_SetColumnWidth(s_list, 1, std::max(120, lw - s_col0 - 22));
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
    case WM_CREATE: {
        s_bg      = CreateSolidBrush(RGB(244, 248, 253));
        s_bgEdit  = CreateSolidBrush(RGB(255, 255, 255));
        s_bgPanel = CreateSolidBrush(RGB(241, 245, 249));
        s_font      = CreateFontW(-16, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_fontT     = CreateFontW(-14, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_fontBold  = CreateFontW(-21, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");
        s_fontSmall = CreateFontW(-13, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0,
                                  CLEARTYPE_QUALITY, 0, L"Microsoft YaHei UI");

        s_edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_AUTOHSCROLL,
                                 0, 0, 10, 10, h, (HMENU)ID_EDIT, nullptr, nullptr);
        SendMessageW(s_edit, EM_SETCUEBANNER, TRUE,
                     (LPARAM)L"搜索本地文件、文件夹、程序…");
        SendMessageW(s_edit, WM_SETFONT, (WPARAM)s_font, TRUE);
        SendMessageW(s_edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
        s_editProc = (WNDPROC)SetWindowLongPtrW(s_edit, GWLP_WNDPROC, (LONG_PTR)EditProc);

        s_imgs = ImageList_Create(16, 16, ILC_COLOR32, 8, 0);
        if (s_imgs) {
            static const COLORREF kCols[8] = {
                RGB(70, 150, 255), RGB(255, 192, 86), RGB(84, 212, 222), RGB(255, 132, 182),
                RGB(172, 144, 255), RGB(255, 154, 86), RGB(124, 222, 154), RGB(152, 162, 178)
            };
            for (int i = 0; i < 8; ++i) AddDot(s_imgs, kCols[i]);
        }

        s_list = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                 WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOCOLUMNHEADER,
                                 0, 0, 10, 10, h, (HMENU)ID_LIST, nullptr, nullptr);
        SendMessageW(s_list, WM_SETFONT, (WPARAM)s_fontT, TRUE);
        ListView_SetExtendedListViewStyle(s_list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_INFOTIP);
        ListView_SetBkColor(s_list, RGB(255, 255, 255));
        ListView_SetTextBkColor(s_list, RGB(255, 255, 255));
        ListView_SetTextColor(s_list, RGB(30, 41, 59));
        if (s_imgs) ListView_SetImageList(s_list, s_imgs, LVSIL_SMALL);
        SetWindowTheme(s_list, L"Explorer", nullptr);   // 浅色滚动条 / 默认浅色交互
        {
            LVCOLUMNW c = {};
            c.mask = LVCF_TEXT | LVCF_WIDTH;
            c.pszText = (LPWSTR)L"名称"; c.cx = 320;
            ListView_InsertColumn(s_list, 0, &c);
            c.pszText = (LPWSTR)L"位置"; c.cx = 360;
            ListView_InsertColumn(s_list, 1, &c);
        }

        Layout(h);
        if (s_initial[0]) SetWindowTextW(s_edit, s_initial);
        SetFocus(s_edit);
        RunQuery();
        SetTimer(h, ID_TIMER + 1, 700, nullptr);   // 索引建立中刷新状态
        return 0;
    }
    case WM_SIZE: Layout(h); return 0;
    case WM_NCHITTEST: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &pt);
        if (pt.y < 64 && !PtInRect(&s_rcClose, pt)) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc = {};
        GetClientRect(h, &rc);
        const int W = rc.right, H = rc.bottom;

        // 铺浅色渐变底（不透明：保证所有 GDI 文字/子控件正常显示），再在上面叠半透明圆角卡片
        {
            TRIVERTEX v[2] = {};
            v[0].x = 0; v[0].y = 0; v[0].Red = 0xF7 << 8; v[0].Green = 0xFA << 8; v[0].Blue = 0xFD << 8;
            v[1].x = W; v[1].y = H; v[1].Red = 0xE6 << 8; v[1].Green = 0xEE << 8; v[1].Blue = 0xF9 << 8;
            GRADIENT_RECT gr = { 0, 1 };
            GradientFill(dc, v, 2, &gr, 1, GRADIENT_FILL_RECT_V);
        }

        SetBkMode(dc, TRANSPARENT);

        // 顶栏：蓝色放大镜徽标 + 标题 + 说明
        {
            RECT lg = { 24, 16, 54, 46 };
            FillRound(dc, lg, 9, RGB(37, 99, 235), RGB(96, 165, 250));
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(255, 255, 255));
            HPEN old = (HPEN)SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, 32, 23, 43, 34);
            MoveToEx(dc, 41, 32, nullptr);
            LineTo(dc, 46, 37);
            SelectObject(dc, ob);
            SelectObject(dc, old);
            DeleteObject(pen);

            HGDIOBJ of = SelectObject(dc, s_fontBold);
            SetTextColor(dc, RGB(23, 32, 46));
            RECT rt = { 64, 10, W - 60, 38 };
            DrawTextW(dc, L"本地搜索", -1, &rt, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, s_fontSmall);
            SetTextColor(dc, RGB(82, 96, 118));
            RECT rs = { 65, 38, W - 60, 58 };
            DrawTextW(dc, L"桌面 · 文档 · 下载 · 图片 · 视频 · 应用程序", -1, &rs,
                      DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, of);
        }

        // 关闭按钮（手绘 ×，避免字体缺字）
        if (s_hoverClose)
            BlendRound(dc, s_rcClose, 8, RGB(255, 255, 255), 190, RGB(255, 255, 255), 235);
        {
            const int cx = (s_rcClose.left + s_rcClose.right) / 2;
            const int cy = (s_rcClose.top + s_rcClose.bottom) / 2;
            HPEN pen = CreatePen(PS_SOLID, 2, s_hoverClose ? RGB(15, 23, 42) : RGB(71, 85, 105));
            HPEN old = (HPEN)SelectObject(dc, pen);
            MoveToEx(dc, cx - 5, cy - 5, nullptr);
            LineTo(dc, cx + 6, cy + 6);
            MoveToEx(dc, cx + 5, cy - 5, nullptr);
            LineTo(dc, cx - 6, cy + 6);
            SelectObject(dc, old);
            DeleteObject(pen);
        }

        // 搜索输入框：浅白圆角胶囊 + 放大镜（批复给 EDIT 的纯色底与胶囊内部一致）
        {
            const bool focus = (GetFocus() == s_edit);
            FillRound(dc, s_rcField, 14, RGB(255, 255, 255),
                      focus ? RGB(59, 130, 246) : RGB(214, 222, 233), 1);
            const int cx = s_rcField.left + 27, cy = s_rcField.top + 23;
            HPEN pen = CreatePen(PS_SOLID, 2, RGB(100, 116, 139));
            HPEN old = (HPEN)SelectObject(dc, pen);
            HGDIOBJ ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Ellipse(dc, cx - 7, cy - 7, cx + 5, cy + 5);
            MoveToEx(dc, cx + 4, cy + 4, nullptr);
            LineTo(dc, cx + 9, cy + 9);
            SelectObject(dc, ob);
            SelectObject(dc, old);
            DeleteObject(pen);
        }

        // 分类胶囊（半透明玻璃片，透出底下的模糊背景）
        {
            HGDIOBJ of = SelectObject(dc, s_fontT);
            for (int i = 0; i < kPillCount; ++i) {
                const bool active = (i == s_filter);
                const bool hot = (i == s_hoverPill);
                if (active)
                    BlendRound(dc, s_pillRect[i], 15, RGB(37, 99, 235), 235, RGB(255, 255, 255), 120);
                else if (hot)
                    BlendRound(dc, s_pillRect[i], 15, RGB(255, 255, 255), 215, RGB(255, 255, 255), 240);
                else
                    BlendRound(dc, s_pillRect[i], 15, RGB(255, 255, 255), 140, RGB(255, 255, 255), 205);
                SetTextColor(dc, active ? RGB(255, 255, 255)
                                        : (hot ? RGB(15, 23, 42) : RGB(51, 65, 85)));
                RECT r = s_pillRect[i];
                DrawTextW(dc, kPillNames[i], -1, &r, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            SelectObject(dc, of);
        }

        // 结果卡片（浅白半透明玻璃面板；中间的 ListView 子窗口用同色纯色底）
        BlendRound(dc, s_rcCard, 12, RGB(255, 255, 255), 235, RGB(203, 213, 225), 200);
        // 表头：名称 / 位置 + 底部分隔线
        {
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(226, 232, 240));
            HPEN old = (HPEN)SelectObject(dc, pen);
            MoveToEx(dc, s_rcCard.left + 1, s_rcList.top - 1, nullptr);
            LineTo(dc, s_rcCard.right - 1, s_rcList.top - 1);
            SelectObject(dc, old);
            DeleteObject(pen);
            HGDIOBJ of = SelectObject(dc, s_fontSmall);
            SetTextColor(dc, RGB(100, 116, 139));
            RECT r0 = { s_rcList.left + 8, s_rcCard.top + 2, s_rcList.left + s_col0, s_rcList.top - 2 };
            DrawTextW(dc, L"名称", -1, &r0, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            RECT r1 = { s_rcList.left + s_col0 + 6, s_rcCard.top + 2, s_rcList.right - 4, s_rcList.top - 2 };
            DrawTextW(dc, L"位置", -1, &r1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, of);
        }

        // 底部状态栏
        {
            HPEN pen = CreatePen(PS_SOLID, 1, RGB(203, 213, 225));
            HPEN old = (HPEN)SelectObject(dc, pen);
            MoveToEx(dc, 24, H - 56, nullptr);
            LineTo(dc, W - 24, H - 56);
            SelectObject(dc, old);
            DeleteObject(pen);

            HGDIOBJ of = SelectObject(dc, s_fontSmall);
            SetTextColor(dc, RGB(51, 65, 85));
            RECT rl = { 24, H - 52, W - 280, H - 16 };
            DrawTextW(dc, s_status.c_str(), -1, &rl, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            SetTextColor(dc, RGB(100, 116, 139));
            RECT rr = { W - 290, H - 52, W - 24, H - 16 };
            DrawTextW(dc, L"Enter 打开 · 双击打开 · 右键更多", -1, &rr,
                      DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
            SelectObject(dc, of);
        }

        // 外描边（浅白高光细边，玻璃面板边缘）
        BlendRound(dc, RECT{ 0, 0, W, H }, 18, RGB(255, 255, 255), 0, RGB(255, 255, 255), 200, 1);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetTextColor(dc, RGB(15, 23, 42));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)s_bgEdit;
    }
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        SetTextColor(dc, RGB(51, 65, 85));
        SetBkColor(dc, RGB(244, 248, 253));
        return (LRESULT)s_bg;
    }
    case WM_MOUSEMOVE: {
        if (!s_tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, h, 0 };
            TrackMouseEvent(&tme);
            s_tracking = true;
        }
        const POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int hp = -1;
        for (int i = 0; i < kPillCount; ++i)
            if (PtInRect(&s_pillRect[i], pt)) { hp = i; break; }
        const bool hc = PtInRect(&s_rcClose, pt) != FALSE;
        if (hp != s_hoverPill || hc != s_hoverClose) {
            s_hoverPill = hp;
            s_hoverClose = hc;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        s_tracking = false;
        if (s_hoverPill != -1 || s_hoverClose) {
            s_hoverPill = -1;
            s_hoverClose = false;
            InvalidateRect(h, nullptr, FALSE);
        }
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(l) == HTCLIENT) {
            POINT pt = {};
            GetCursorPos(&pt);
            ScreenToClient(h, &pt);
            bool hand = PtInRect(&s_rcClose, pt) != FALSE;
            if (!hand)
                for (int i = 0; i < kPillCount; ++i)
                    if (PtInRect(&s_pillRect[i], pt)) { hand = true; break; }
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_LBUTTONDOWN: {
        const POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (PtInRect(&s_rcClose, pt)) { DestroyWindow(h); return 0; }
        if (PtInRect(&s_rcField, pt)) { SetFocus(s_edit); return 0; }
        for (int i = 0; i < kPillCount; ++i) {
            if (PtInRect(&s_pillRect[i], pt)) {
                if (s_filter != i) {
                    s_filter = i;
                    InvalidateRect(h, nullptr, FALSE);
                    RunQuery();
                }
                return 0;
            }
        }
        return 0;
    }
    case WM_COMMAND: {
        const int id = LOWORD(w);
        if (id == ID_EDIT && HIWORD(w) == EN_CHANGE) {
            InvalidateRect(s_edit, nullptr, FALSE);
            SetTimer(h, ID_TIMER, 130, nullptr);
            return 0;
        }
        return 0;
    }
    case WM_TIMER:
        if (w == ID_TIMER) { KillTimer(h, ID_TIMER); RunQuery(); }
        else if (w == ID_TIMER + 1) {
            // 索引没建完时只刷状态文字，不重跑查询（全盘扫的中间结果没意义，还拖慢扫描）
            if (IndexBusy()) {
                if (s_wnd) InvalidateRect(s_wnd, nullptr, FALSE);
                return 0;
            }
            KillTimer(h, ID_TIMER + 1);
            RunQuery();
        }
        return 0;
    case WM_NOTIFY: {
        NMHDR* nh = (NMHDR*)l;
        if (nh->idFrom == ID_LIST && nh->code == NM_CUSTOMDRAW) {
            NMLVCUSTOMDRAW* cd = (NMLVCUSTOMDRAW*)l;
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                const int row = (int)cd->nmcd.dwItemSpec;
                const bool selected = (ListView_GetItemState(s_list, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                const COLORREF bg = selected ? RGB(219, 234, 254)
                                             : ((row & 1) ? RGB(246, 249, 253) : RGB(255, 255, 255));
                HBRUSH b = CreateSolidBrush(bg);
                FillRect(cd->nmcd.hdc, &cd->nmcd.rc, b);
                DeleteObject(b);
                cd->clrTextBk = bg;
                return CDRF_NOTIFYSUBITEMDRAW;
            }
            if (cd->nmcd.dwDrawStage == (CDDS_ITEMPREPAINT | CDDS_SUBITEM)) {
                const int row = (int)cd->nmcd.dwItemSpec;
                const bool selected = (ListView_GetItemState(s_list, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
                if (cd->iSubItem == 1)
                    cd->clrText = selected ? RGB(30, 64, 175) : RGB(100, 116, 139);
                else
                    cd->clrText = selected ? RGB(23, 58, 138) : RGB(30, 41, 59);
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        if (nh->idFrom == ID_LIST && nh->code == NM_DBLCLK) { OpenSelected(); return 0; }
        if (nh->idFrom == ID_LIST && nh->code == LVN_KEYDOWN) {
            NMLVKEYDOWN* k = (NMLVKEYDOWN*)l;
            if (k->wVKey == VK_RETURN) {
                if (GetKeyState(VK_CONTROL) & 0x8000) LocateSelected();
                else OpenSelected();
                return 0;
            }
            if (k->wVKey == VK_F5) {
                RebuildIndex();
                SetTimer(s_wnd, ID_TIMER + 1, 500, nullptr);
                RunQuery();
                return 0;
            }
            if (k->wVKey == VK_ESCAPE) { SetFocus(s_edit); return 0; }
        }
        return 0;
    }
    case WM_CONTEXTMENU: {
        POINT pt = { GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if ((HWND)w != s_list) break;
        const int sel = ListView_GetNextItem(s_list, -1, LVNI_SELECTED);
        HMENU m = CreatePopupMenu();
        AppendMenuW(m, MF_STRING, 1, Tr(L"打开", L"Open"));
        AppendMenuW(m, MF_STRING, 2, Tr(L"打开所在位置", L"Open File Location"));
        AppendMenuW(m, MF_STRING, 3, Tr(L"复制完整路径", L"Copy Full Path"));
        if (pt.x == -1 && pt.y == -1) {
            RECT rc;
            GetWindowRect(s_list, &rc);
            pt.x = rc.left + 40;
            pt.y = rc.top + 40;
        }
        const int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, pt.x, pt.y, 0, h, nullptr);
        DestroyMenu(m);
        if (sel >= 0 && sel < (int)s_results.size()) {
            const std::wstring& p = s_results[sel].path;
            if (cmd == 1) ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            else if (cmd == 2) {
                std::wstring a = L"/select,\"" + p + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", a.c_str(), nullptr, SW_SHOWNORMAL);
            } else if (cmd == 3) {
                if (OpenClipboard(h)) {
                    EmptyClipboard();
                    const size_t bytes = (p.size() + 1) * sizeof(wchar_t);
                    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
                    if (g) {
                        memcpy(GlobalLock(g), p.c_str(), bytes);
                        GlobalUnlock(g);
                        SetClipboardData(CF_UNICODETEXT, g);
                    }
                    CloseClipboard();
                }
            }
        }
        return 0;
    }
    case WM_CLOSE:
        DestroyWindow(h);
        return 0;
    case WM_DESTROY:
        KillTimer(h, ID_TIMER);
        KillTimer(h, ID_TIMER + 1);
        s_wnd = s_edit = s_list = nullptr;
        if (s_font) { DeleteObject(s_font); s_font = nullptr; }
        if (s_fontT) { DeleteObject(s_fontT); s_fontT = nullptr; }
        if (s_fontBold) { DeleteObject(s_fontBold); s_fontBold = nullptr; }
        if (s_fontSmall) { DeleteObject(s_fontSmall); s_fontSmall = nullptr; }
        if (s_bg) { DeleteObject(s_bg); s_bg = nullptr; }
        if (s_bgEdit) { DeleteObject(s_bgEdit); s_bgEdit = nullptr; }
        if (s_bgPanel) { DeleteObject(s_bgPanel); s_bgPanel = nullptr; }
        if (s_imgs) { ImageList_Destroy(s_imgs); s_imgs = nullptr; }
        InterlockedExchange(&s_open, 0);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static DWORD WINAPI ThreadProc(LPVOID)
{
    INITCOMMONCONTROLSEX icc = { sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    EnsureIndex();

    WNDCLASSEXW wc = { sizeof(wc) };
    wc.style         = CS_DROPSHADOW;
    wc.lpfnWndProc   = WndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"DWFileSearchWnd";
    RegisterClassExW(&wc);

    const int W = 760, H = 560;
    const int x = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    const int y = (GetSystemMetrics(SM_CYSCREEN) - H) / 3;
    // 必须带 WS_CLIPCHILDREN：否则父窗重绘（状态栏定时刷新等）会直接糊在 EDIT / ListView 子窗口上，
    // 把占位提示和子控件背景整块盖成白色（实测）。
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, L"DWFileSearchWnd", L"本地搜索",
                             WS_POPUP | WS_CLIPCHILDREN, x, y, W, H,
                             nullptr, nullptr, wc.hInstance, nullptr);
    if (!h) { InterlockedExchange(&s_open, 0); CoUninitialize(); return 0; }
    s_wnd = h;
    // 圆角窗口区域（Win10 兜底；Win11 同时走 DWM 圆角）
    {
        HRGN rgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, 18, 18);
        if (rgn) SetWindowRgn(h, rgn, TRUE);
    }
    ShowWindow(h, SW_SHOW);
    SetForegroundWindow(h);
    SetFocus(s_edit);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    CoUninitialize();
    return 0;
}

void OpenWindow(HINSTANCE, const wchar_t* initial)
{
    if (initial) { wcsncpy_s(s_initial, initial, _TRUNCATE); } else { s_initial[0] = 0; }

    if (InterlockedCompareExchange(&s_open, 1, 0) == 1) {
        if (IsWindow(s_wnd)) {
            ShowWindow(s_wnd, SW_SHOWNORMAL);
            SetForegroundWindow(s_wnd);
            if (initial && s_edit) { SetWindowTextW(s_edit, initial); SetFocus(s_edit); }
            return;
        }
        // 占位还在但窗口已不存在（线程异常结束等）：释放占位后重新创建
        InterlockedExchange(&s_open, 0);
        if (InterlockedCompareExchange(&s_open, 1, 0) == 1) return;
    }
    CloseHandle(CreateThread(nullptr, 0, ThreadProc, nullptr, 0, nullptr));
}

} // namespace dwsearch
