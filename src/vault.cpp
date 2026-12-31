// vault.cpp —— 电脑工具 · 保险箱：给文件 / 文件夹加密，生成 .wmlock 保险箱文件
// 安全设计：
//   · AES-256-CBC + PKCS#7 加密内容；HMAC-SHA256 对「文件头 + 密文」做认证（先验后解密）
//   · 密钥由 PBKDF2-HMAC-SHA256(password, 16 字节随机盐, 200000 次) 派生 64 字节：前 32 字节加密密钥，后 32 字节 MAC 密钥
//   · 文件夹先按自定义流式归档格式（目录/文件条目）打包，再整体加密进同一个 .wmlock 文件
#include "vault.h"
#include "components.h"
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <bcrypt.h>
#include <gdiplus.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace vault {
namespace {

// ================================================================ 基础工具
static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), &s[0], n, nullptr, nullptr);
    return s;
}
static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (n <= 0) return {};
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), &w[0], n);
    return w;
}
static std::wstring LowerW(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(&s[0], (DWORD)s.size());
    return s;
}
static bool EndsWithI(const std::wstring& s, const std::wstring& suffix) {
    if (s.size() < suffix.size()) return false;
    return LowerW(s.substr(s.size() - suffix.size())) == LowerW(suffix);
}
static bool PathExistsW(const std::wstring& p) {
    return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}
static bool IsDirW(const std::wstring& p) {
    const DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
static std::wstring ParentDir(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L"";
    if (pos == 0) return p.substr(0, 1);
    return p.substr(0, pos);
}
static std::wstring BaseName(const std::wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    return pos == std::wstring::npos ? p : p.substr(pos + 1);
}
static std::wstring JoinPath(const std::wstring& a, const std::wstring& b) {
    if (a.empty()) return b;
    if (a.back() == L'\\' || a.back() == L'/') return a + b;
    return a + L"\\" + b;
}
static std::wstring UniquePath(const std::wstring& dir, const std::wstring& name, bool wantDir) {
    std::wstring base = dir.empty() ? name : JoinPath(dir, name);
    if (!PathExistsW(base)) return base;
    std::wstring stem = name, ext;
    if (!wantDir) {
        size_t dot = name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) { stem = name.substr(0, dot); ext = name.substr(dot); }
    }
    for (int i = 1; i < 10000; ++i) {
        std::wstring cand = dir.empty() ? (stem + L" (" + std::to_wstring(i) + L")" + ext)
                                        : JoinPath(dir, stem + L" (" + std::to_wstring(i) + L")" + ext);
        if (!PathExistsW(cand)) return cand;
    }
    return base;
}
static bool WriteAll(HANDLE h, const void* data, size_t n) {
    const uint8_t* p = (const uint8_t*)data;
    while (n > 0) {
        DWORD w = 0;
        const DWORD chunk = (DWORD)std::min<size_t>(n, 1u << 24);
        if (!WriteFile(h, p, chunk, &w, nullptr) || w == 0) return false;
        p += w; n -= w;
    }
    return true;
}
static bool ReadExact(HANDLE h, void* data, size_t n) {
    uint8_t* p = (uint8_t*)data;
    while (n > 0) {
        DWORD r = 0;
        const DWORD chunk = (DWORD)std::min<size_t>(n, 1u << 24);
        if (!ReadFile(h, p, chunk, &r, nullptr) || r == 0) return false;
        p += r; n -= r;
    }
    return true;
}
static bool RemoveFileQuiet(const std::wstring& p) {
    if (p.empty()) return true;
    return DeleteFileW(p.c_str()) != 0 || !PathExistsW(p);
}
static void RemoveTreeQuiet(const std::wstring& dir) {
    if (!IsDirW(dir)) { RemoveFileQuiet(dir); return; }
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            std::wstring child = JoinPath(dir, fd.cFileName);
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT))
                RemoveTreeQuiet(child);
            else {
                SetFileAttributesW(child.c_str(), FILE_ATTRIBUTE_NORMAL);
                DeleteFileW(child.c_str());
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    SetFileAttributesW(dir.c_str(), FILE_ATTRIBUTE_NORMAL);
    RemoveDirectoryW(dir.c_str());
}
static bool RemoveSourcePermanently(const std::wstring& src, bool isDir) {
    if (isDir) RemoveTreeQuiet(src);
    else RemoveFileQuiet(src);
    return !PathExistsW(src);
}
static bool EnsureDirs(const std::wstring& path) {
    if (path.empty()) return true;
    if (IsDirW(path)) return true;
    std::wstring parent = ParentDir(path);
    if (!parent.empty() && parent != path && !IsDirW(parent)) {
        if (!EnsureDirs(parent)) return false;
    }
    return CreateDirectoryW(path.c_str(), nullptr) != 0 || IsDirW(path) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// ================================================================ CNG 加密原语
#pragma pack(push, 1)
struct VaultHeader {
    char magic[8];
    uint32_t version;
    uint32_t type;        // 1 = 文件，2 = 文件夹归档
    uint32_t iterations;
    uint32_t nameLen;
    uint64_t origSize;    // 原始文件大小（文件夹归档为 0）
    uint8_t salt[16];
    uint8_t iv[16];
};
#pragma pack(pop)
static_assert(sizeof(VaultHeader) == 64, "VaultHeader layout");
static const char kVaultMagic[8] = { 'W', 'M', 'L', 'O', 'C', 'K', '0', '1' };
static const uint32_t kVaultVersion = 1;
static const uint32_t kVaultIterations = 200000;
static const wchar_t* kVaultExt = L".wmlock";

struct CryptoAlg {
    BCRYPT_ALG_HANDLE aes = nullptr, sha = nullptr, hmac = nullptr;
    ~CryptoAlg() {
        if (hmac) BCryptCloseAlgorithmProvider(hmac, 0);
        if (sha) BCryptCloseAlgorithmProvider(sha, 0);
        if (aes) BCryptCloseAlgorithmProvider(aes, 0);
    }
    bool Init() {
        if (BCryptOpenAlgorithmProvider(&aes, BCRYPT_AES_ALGORITHM, nullptr, 0) < 0) return false;
        if (BCryptSetProperty(aes, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0) < 0) return false;
        if (BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0) return false;
        if (BCryptOpenAlgorithmProvider(&hmac, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0) return false;
        return true;
    }
};

struct AesCbc {
    BCRYPT_KEY_HANDLE key = nullptr;
    std::vector<UCHAR> obj;
    UCHAR iv[16] = {};
    ~AesCbc() { if (key) BCryptDestroyKey(key); }
    bool Init(BCRYPT_ALG_HANDLE alg, const uint8_t* k, const uint8_t* iv0) {
        ULONG objLen = 0, cb = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) < 0) return false;
        obj.resize(objLen);
        if (BCryptGenerateSymmetricKey(alg, &key, obj.data(), objLen, (PUCHAR)k, 32, 0) < 0) { key = nullptr; return false; }
        memcpy(iv, iv0, 16);
        return true;
    }
    // len 必须是 16 的倍数；自动维护 CBC 链（上一块密文作为下一块 IV）
    bool Encrypt(const uint8_t* in, size_t len, uint8_t* out) {
        if (!len) return true;
        ULONG done = 0;
        NTSTATUS st = BCryptEncrypt(key, (PUCHAR)in, (ULONG)len, nullptr, iv, 16, out, (ULONG)len, &done, 0);
        if (st < 0 || done != len) return false;
        memcpy(iv, out + len - 16, 16);
        return true;
    }
    bool Decrypt(const uint8_t* in, size_t len, uint8_t* out) {
        if (!len) return true;
        ULONG done = 0;
        NTSTATUS st = BCryptDecrypt(key, (PUCHAR)in, (ULONG)len, nullptr, iv, 16, out, (ULONG)len, &done, 0);
        if (st < 0 || done != len) return false;
        memcpy(iv, in + len - 16, 16);
        return true;
    }
};

struct HmacSha256 {
    BCRYPT_HASH_HANDLE h = nullptr;
    std::vector<UCHAR> obj;
    ~HmacSha256() { if (h) BCryptDestroyHash(h); }
    bool Init(BCRYPT_ALG_HANDLE alg, const uint8_t* key, size_t klen) {
        ULONG objLen = 0, cb = 0;
        if (BCryptGetProperty(alg, BCRYPT_OBJECT_LENGTH, (PUCHAR)&objLen, sizeof(objLen), &cb, 0) < 0) return false;
        obj.resize(objLen);
        if (BCryptCreateHash(alg, &h, obj.data(), objLen, (PUCHAR)key, (ULONG)klen, 0) < 0) { h = nullptr; return false; }
        return true;
    }
    bool Update(const void* data, size_t n) {
        if (!n) return true;
        return BCryptHashData(h, (PUCHAR)data, (ULONG)n, 0) >= 0;
    }
    bool Finish(uint8_t out[32]) { return BCryptFinishHash(h, out, 32, 0) >= 0; }
};

static bool DeriveKeys(BCRYPT_ALG_HANDLE sha, const std::wstring& pwd, const uint8_t salt[16], uint32_t iters, uint8_t out[64]) {
    std::string p = WideToUtf8(pwd);
    return BCryptDeriveKeyPBKDF2(sha, (PUCHAR)p.data(), (ULONG)p.size(), (PUCHAR)salt, 16,
                                 (ULONGLONG)iters, out, 64, 0) >= 0;
}
static bool RandomBytes(uint8_t* p, size_t n) {
    return BCryptGenRandom(nullptr, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0;
}
static bool MacEqual(const uint8_t* a, const uint8_t* b, size_t n) {
    uint8_t d = 0;
    for (size_t i = 0; i < n; ++i) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

// 加密写入器：流式 AES-CBC + PKCS#7，边加密边更新 HMAC
struct EncWriter {
    HANDLE hFile = INVALID_HANDLE_VALUE;
    CryptoAlg* alg = nullptr;
    AesCbc aes;
    HmacSha256 mac;
    uint8_t pending[16] = {};
    size_t pendLen = 0;
    std::vector<uint8_t> outBuf;

    bool Init(HANDLE hf, CryptoAlg* a, const uint8_t* encKey, const uint8_t* macKey, const uint8_t* iv) {
        hFile = hf; alg = a;
        outBuf.resize(64 * 1024 + 16);
        if (!aes.Init(a->aes, encKey, iv)) return false;
        if (!mac.Init(a->hmac, macKey, 32)) return false;
        return true;
    }
    bool Auth(const void* data, size_t n) { return mac.Update(data, n); }
    bool WriteBlock(const uint8_t* blk, size_t n) {
        if (!aes.Encrypt(blk, n, outBuf.data())) return false;
        if (!mac.Update(outBuf.data(), n)) return false;
        return WriteAll(hFile, outBuf.data(), n);
    }
    bool WritePlain(const uint8_t* data, size_t len) {
        if (pendLen > 0) {
            const size_t take = std::min<size_t>(16 - pendLen, len);
            memcpy(pending + pendLen, data, take);
            pendLen += take; data += take; len -= take;
            if (pendLen == 16) {
                if (!WriteBlock(pending, 16)) return false;
                pendLen = 0;
            }
        }
        size_t full = (len / 16) * 16;
        while (full > 0) {
            const size_t chunk = std::min<size_t>(full, 64 * 1024);
            if (!WriteBlock(data, chunk)) return false;
            data += chunk; full -= chunk; len -= chunk;
        }
        if (len > 0) {
            memcpy(pending, data, len);
            pendLen = len;
        }
        return true;
    }
    bool Finish() {
        const uint8_t pad = (uint8_t)(16 - pendLen);
        memset(pending + pendLen, pad, 16 - pendLen);
        if (!WriteBlock(pending, 16)) return false;
        uint8_t tag[32] = {};
        if (!mac.Finish(tag)) return false;
        return WriteAll(hFile, tag, 32);
    }
};

// 常量时间读取整文件 HMAC 校验
static bool VerifyHmacStream(HANDLE hFile, uint64_t cipherOffset, uint64_t cipherLen, CryptoAlg* alg,
                             const uint8_t* macKey, const uint8_t* headerAndName, size_t headerLen,
                             const std::function<void(uint64_t)>& onBytes) {
    // 固定从文件开头读 header+name，再跳到 cipherOffset 读密文
    LARGE_INTEGER li = {}; li.QuadPart = 0; SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);
    std::vector<uint8_t> hdr(headerLen);
    if (!ReadExact(hFile, hdr.data(), headerLen)) return false;
    HmacSha256 mac;
    if (!mac.Init(alg->hmac, macKey, 32)) return false;
    if (!mac.Update(hdr.data(), hdr.size())) return false;
    li.QuadPart = (LONGLONG)cipherOffset; SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN);
    std::vector<uint8_t> buf(256 * 1024);
    uint64_t left = cipherLen;
    while (left > 0) {
        const size_t want = (size_t)std::min<uint64_t>(left, buf.size());
        if (!ReadExact(hFile, buf.data(), want)) return false;
        if (!mac.Update(buf.data(), want)) return false;
        left -= want;
        if (onBytes) onBytes(cipherLen - left);
    }
    uint8_t expect[32] = {}, got[32] = {};
    if (!ReadExact(hFile, expect, 32)) return false;
    if (!mac.Finish(got)) return false;
    return MacEqual(expect, got, 32);
}

// 解密读取器：流式 AES-CBC，自动去掉 PKCS#7 填充
struct DecReader {
    HANDLE hFile = INVALID_HANDLE_VALUE;
    uint64_t cipherOffset = 0, cipherLen = 0, plainLen = 0;
    uint64_t cipherRead = 0, plainProduced = 0, plainPos = 0;
    AesCbc aes;
    std::vector<uint8_t> ctBuf, ptBuf;
    size_t bufPos = 0, bufLen = 0;
    bool Init(HANDLE hf, uint64_t off, uint64_t clen, CryptoAlg* alg, const uint8_t* encKey, const uint8_t* iv) {
        hFile = hf; cipherOffset = off; cipherLen = clen;
        if (clen < 16 || (clen % 16) != 0) return false;
        // 先用倒数第二块（或 header iv）作为 IV 解出最后一块，校验并取得 PKCS#7 填充长度
        uint8_t lastCt[16] = {}, prev[16] = {};
        uint8_t ivLast[16] = {};
        memcpy(ivLast, iv, 16);
        if (clen >= 32) {
            LARGE_INTEGER li = {}; li.QuadPart = (LONGLONG)(off + clen - 32);
            if (!SetFilePointerEx(hFile, li, nullptr, FILE_BEGIN)) return false;
            if (!ReadExact(hFile, prev, 16)) return false;
            memcpy(ivLast, prev, 16);
        }
        LARGE_INTEGER li2 = {}; li2.QuadPart = (LONGLONG)(off + clen - 16);
        if (!SetFilePointerEx(hFile, li2, nullptr, FILE_BEGIN)) return false;
        if (!ReadExact(hFile, lastCt, 16)) return false;
        AesCbc probe;
        if (!probe.Init(alg->aes, encKey, ivLast)) return false;
        uint8_t lastPlain[16] = {};
        if (!probe.Decrypt(lastCt, 16, lastPlain)) return false;
        const uint8_t pad = lastPlain[15];
        if (pad < 1 || pad > 16) return false;
        for (size_t i = 0; i < pad; ++i) if (lastPlain[16 - pad + i] != pad) return false;
        plainLen = clen - pad;
        if (!aes.Init(alg->aes, encKey, iv)) return false;
        ctBuf.resize(64 * 1024);
        ptBuf.resize(64 * 1024);
        li2.QuadPart = (LONGLONG)off;
        if (!SetFilePointerEx(hFile, li2, nullptr, FILE_BEGIN)) return false;
        return true;
    }
    uint64_t Remaining() const { return plainLen - plainPos; }
    size_t Read(uint8_t* out, size_t n) {
        size_t give = (size_t)std::min<uint64_t>(n, plainLen - plainPos);
        size_t done = 0;
        while (done < give) {
            if (bufPos >= bufLen) {
                if (cipherRead >= cipherLen) break;
                const size_t want = (size_t)std::min<uint64_t>(cipherLen - cipherRead, ctBuf.size());
                if (!ReadExact(hFile, ctBuf.data(), want)) return done;
                if (!aes.Decrypt(ctBuf.data(), want, ptBuf.data())) return done;
                cipherRead += want; bufPos = 0; bufLen = want;
            }
            const size_t take = std::min(give - done, bufLen - bufPos);
            memcpy(out + done, ptBuf.data() + bufPos, take);
            bufPos += take; done += take; plainPos += take;
        }
        return done;
    }
    bool ReadExactOut(uint8_t* out, size_t n) {
        size_t got = 0;
        while (got < n) {
            const size_t r = Read(out + got, n - got);
            if (!r) return false;
            got += r;
        }
        return true;
    }
    bool Skip(uint64_t n) {
        if (n > Remaining()) return false;
        uint8_t tmp[8192];
        uint64_t left = n;
        while (left > 0) {
            const size_t want = (size_t)std::min<uint64_t>(left, sizeof(tmp));
            if (!ReadExactOut(tmp, want)) return false;
            left -= want;
        }
        return true;
    }
};

// ================================================================ 归档与加解密业务
struct OpResult {
    bool ok = false;
    bool canceled = false;
    std::wstring message;
    std::wstring outPath;   // 解密生成的文件/文件夹完整路径（查看/导出用）
};

struct Reporter {
    std::function<void(int, const std::wstring&)> fn;
    int lastPm = -1;
    std::chrono::steady_clock::time_point lastT = {};
    void Report(int pm, const std::wstring& s, bool force = false) {
        if (!fn) return;
        auto now = std::chrono::steady_clock::now();
        if (!force && pm == lastPm && std::chrono::duration_cast<std::chrono::milliseconds>(now - lastT).count() < 120) return;
        lastPm = pm; lastT = now;
        fn(std::max(0, std::min(1000, pm)), s);
    }
};

static uint64_t SumFolderBytes(const std::wstring& dir, int depth, const std::atomic<bool>& cancel) {
    if (depth > 64 || cancel) return 0;
    uint64_t total = 0;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return 0;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) total += SumFolderBytes(JoinPath(dir, fd.cFileName), depth + 1, cancel);
        else total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return total;
}

static bool WriteU16(std::vector<uint8_t>& b, uint16_t v) {
    b.push_back((uint8_t)(v & 0xFF)); b.push_back((uint8_t)(v >> 8)); return true;
}
static bool WriteU64(std::vector<uint8_t>& b, uint64_t v) {
    for (int i = 0; i < 8; ++i) b.push_back((uint8_t)((v >> (8 * i)) & 0xFF));
    return true;
}

static bool WriteFolderEntries(EncWriter& ew, const std::wstring& dir, const std::wstring& relPrefix,
                               const std::atomic<bool>& cancel, uint64_t& doneBytes, uint64_t totalBytes,
                               Reporter& rep) {
    if (cancel) return false;
    struct Entry { std::wstring name; DWORD attr; uint64_t size; };
    std::vector<Entry> entries;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return false;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;   // 不跟随符号链接/联接点，避免环路
        Entry e; e.name = fd.cFileName; e.attr = fd.dwFileAttributes;
        e.size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        entries.push_back(e);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return LowerW(a.name) < LowerW(b.name); });
    std::vector<uint8_t> chunk(64 * 1024);
    for (const auto& e : entries) {
        if (cancel) return false;
        const std::wstring rel = relPrefix.empty() ? e.name : (relPrefix + L"/" + e.name);
        const std::string nameUtf8 = WideToUtf8(rel);
        if (nameUtf8.empty() || nameUtf8.size() > 4096) return false;
        std::vector<uint8_t> hdr;
        if (e.attr & FILE_ATTRIBUTE_DIRECTORY) {
            hdr.push_back(1);
            WriteU16(hdr, (uint16_t)nameUtf8.size());
            hdr.insert(hdr.end(), nameUtf8.begin(), nameUtf8.end());
            if (!ew.WritePlain(hdr.data(), hdr.size())) return false;
            if (!WriteFolderEntries(ew, JoinPath(dir, e.name), rel, cancel, doneBytes, totalBytes, rep)) return false;
        } else {
            HANDLE hf = CreateFileW(JoinPath(dir, e.name).c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                                    FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (hf == INVALID_HANDLE_VALUE) return false;
            LARGE_INTEGER sz = {}; GetFileSizeEx(hf, &sz);
            const uint64_t fsz = (uint64_t)sz.QuadPart;
            hdr.push_back(2);
            WriteU16(hdr, (uint16_t)nameUtf8.size());
            hdr.insert(hdr.end(), nameUtf8.begin(), nameUtf8.end());
            WriteU64(hdr, fsz);
            bool ok = ew.WritePlain(hdr.data(), hdr.size());
            uint64_t left = fsz;
            while (ok && left > 0) {
                if (cancel) { ok = false; break; }
                const DWORD want = (DWORD)std::min<uint64_t>(left, chunk.size());
                DWORD rd = 0;
                if (!ReadFile(hf, chunk.data(), want, &rd, nullptr) || rd == 0) { ok = false; break; }
                ok = ew.WritePlain(chunk.data(), rd);
                left -= rd; doneBytes += rd;
                if (totalBytes > 0) rep.Report((int)(doneBytes * 1000 / totalBytes), L"正在加密文件夹...");
            }
            CloseHandle(hf);
            if (!ok) return false;
        }
    }
    return true;
}

static bool RecyclePath(const std::wstring& src) {
    std::vector<wchar_t> from(src.begin(), src.end());
    from.push_back(0); from.push_back(0);
    SHFILEOPSTRUCTW op = {};
    op.wFunc = FO_DELETE;
    op.pFrom = from.data();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

// 加密一个文件或文件夹。outPath 必须不存在或可覆盖；内部先写 .tmp 再改名，失败不留残缺文件。
static OpResult DoEncrypt(const std::wstring& src, bool isDir, const std::wstring& outPath, const std::wstring& password,
                          bool recycleOriginal, std::atomic<bool>& cancel, Reporter& rep) {
    OpResult res;
    CryptoAlg alg;
    if (!alg.Init()) { res.message = L"加密组件初始化失败（BCrypt 不可用）"; return res; }
    const std::wstring baseName = BaseName(src);
    const std::string nameUtf8 = WideToUtf8(baseName);
    if (nameUtf8.empty() || nameUtf8.size() > 2048) { res.message = L"文件名无效或过长，无法加密。"; return res; }

    rep.Report(0, L"正在准备加密...", true);
    const uint64_t totalBytes = isDir ? SumFolderBytes(src, 0, cancel) : [&]() {
        WIN32_FILE_ATTRIBUTE_DATA ad = {}; GetFileAttributesExW(src.c_str(), GetFileExInfoStandard, &ad);
        return ((uint64_t)ad.nFileSizeHigh << 32) | ad.nFileSizeLow;
    }();
    if (cancel) { res.canceled = true; res.message = L"已取消操作，未生成文件。"; return res; }

    VaultHeader hdr = {};
    memcpy(hdr.magic, kVaultMagic, 8);
    hdr.version = kVaultVersion;
    hdr.type = isDir ? 2 : 1;
    hdr.iterations = kVaultIterations;
    hdr.nameLen = (uint32_t)nameUtf8.size();
    hdr.origSize = isDir ? 0 : totalBytes;
    if (!RandomBytes(hdr.salt, 16) || !RandomBytes(hdr.iv, 16)) { res.message = L"生成随机数失败。"; return res; }

    rep.Report(0, L"正在派生密钥（PBKDF2）...", true);
    uint8_t keys[64] = {};
    if (!DeriveKeys(alg.hmac, password, hdr.salt, hdr.iterations, keys)) { res.message = L"派生密钥失败。"; return res; }
    if (cancel) { res.canceled = true; res.message = L"已取消操作，未生成文件。"; return res; }

    const std::wstring tmpPath = outPath + L".tmp";
    RemoveFileQuiet(tmpPath);
    HANDLE hf = CreateFileW(tmpPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                            FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { res.message = L"无法创建输出文件：权限不足或目标被占用。"; return res; }
    bool ok = WriteAll(hf, &hdr, sizeof(hdr)) && WriteAll(hf, nameUtf8.data(), nameUtf8.size());
    EncWriter ew;
    if (ok) ok = ew.Init(hf, &alg, keys, keys + 32, hdr.iv);
    if (ok) ok = ew.Auth(&hdr, sizeof(hdr)) && ew.Auth(nameUtf8.data(), nameUtf8.size());

    uint64_t doneBytes = 0;
    if (ok) {
        if (!isDir) {
            HANDLE in = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (in == INVALID_HANDLE_VALUE) { ok = false; res.message = L"无法读取源文件：权限不足或文件被占用。"; }
            else {
                std::vector<uint8_t> buf(256 * 1024);
                uint64_t left = totalBytes;
                while (ok && left > 0) {
                    if (cancel) { ok = false; break; }
                    const DWORD want = (DWORD)std::min<uint64_t>(left, buf.size());
                    DWORD rd = 0;
                    if (!ReadFile(in, buf.data(), want, &rd, nullptr) || rd == 0) { ok = false; break; }
                    ok = ew.WritePlain(buf.data(), rd);
                    left -= rd; doneBytes += rd;
                    if (totalBytes > 0) rep.Report((int)(doneBytes * 1000 / totalBytes), L"正在加密文件...");
                }
                CloseHandle(in);
            }
        } else {
            std::vector<uint8_t> chunk(256 * 1024);
            // 逐文件写入归档
            struct Walker {
                EncWriter& ew; const std::atomic<bool>& cancel; uint64_t& done; uint64_t total; Reporter& rep; bool ok = true;
                void Walk(const std::wstring& dir, const std::wstring& relPrefix) {
                    if (!ok || cancel) return;
                    struct Entry { std::wstring name; DWORD attr; };
                    std::vector<Entry> entries;
                    WIN32_FIND_DATAW fd = {};
                    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
                    if (h == INVALID_HANDLE_VALUE) { ok = false; return; }
                    do {
                        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
                        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                        entries.push_back({ fd.cFileName, fd.dwFileAttributes });
                    } while (FindNextFileW(h, &fd));
                    FindClose(h);
                    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return LowerW(a.name) < LowerW(b.name); });
                    std::vector<uint8_t> chunk(256 * 1024);
                    for (const auto& e : entries) {
                        if (!ok || cancel) return;
                        const std::wstring rel = relPrefix.empty() ? e.name : (relPrefix + L"/" + e.name);
                        const std::string nu = WideToUtf8(rel);
                        if (nu.empty() || nu.size() > 4096) { ok = false; return; }
                        std::vector<uint8_t> hb;
                        if (e.attr & FILE_ATTRIBUTE_DIRECTORY) {
                            hb.push_back(1); WriteU16(hb, (uint16_t)nu.size()); hb.insert(hb.end(), nu.begin(), nu.end());
                            if (!ew.WritePlain(hb.data(), hb.size())) { ok = false; return; }
                            Walk(JoinPath(dir, e.name), rel);
                            if (!ok) return;
                        } else {
                            HANDLE f = CreateFileW(JoinPath(dir, e.name).c_str(), GENERIC_READ,
                                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                                   OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
                            if (f == INVALID_HANDLE_VALUE) { ok = false; return; }
                            LARGE_INTEGER sz = {}; GetFileSizeEx(f, &sz);
                            const uint64_t fsz = (uint64_t)sz.QuadPart;
                            hb.push_back(2); WriteU16(hb, (uint16_t)nu.size()); hb.insert(hb.end(), nu.begin(), nu.end()); WriteU64(hb, fsz);
                            if (!ew.WritePlain(hb.data(), hb.size())) { ok = false; CloseHandle(f); return; }
                            uint64_t left = fsz;
                            while (left > 0) {
                                if (cancel) { ok = false; break; }
                                const DWORD want = (DWORD)std::min<uint64_t>(left, chunk.size());
                                DWORD rd = 0;
                                if (!ReadFile(f, chunk.data(), want, &rd, nullptr) || rd == 0) { ok = false; break; }
                                if (!ew.WritePlain(chunk.data(), rd)) { ok = false; break; }
                                left -= rd; done += rd;
                                if (total > 0) rep.Report((int)(done * 1000 / total), L"正在加密文件夹...");
                            }
                            CloseHandle(f);
                            if (!ok) return;
                        }
                    }
                }
            } walker{ ew, cancel, doneBytes, totalBytes, rep };
            walker.Walk(src, L"");
            ok = walker.ok && !cancel;
            if (ok) {
                uint8_t endMark = 0;
                ok = ew.WritePlain(&endMark, 1);
            }
        }
    }
    if (ok && cancel) ok = false;
    if (ok) ok = ew.Finish();
    if (!ok) {
        CloseHandle(hf);
        RemoveFileQuiet(tmpPath);
        res.canceled = cancel.load();
        res.message = res.canceled ? L"已取消操作，未生成文件。" : (res.message.empty() ? L"加密失败：读写文件时出错（请检查磁盘空间、权限或文件是否被占用）。" : res.message);
        return res;
    }
    FlushFileBuffers(hf);
    CloseHandle(hf);
    if (!MoveFileExW(tmpPath.c_str(), outPath.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        RemoveFileQuiet(tmpPath);
        res.message = L"加密失败：无法写入目标位置（文件可能已存在或被占用）。";
        return res;
    }
    res.ok = true;
    std::wstring msg = (isDir ? L"文件夹已加密：\n" : L"文件已加密：\n") + outPath;
    if (recycleOriginal) {
        // 存入保险箱后彻底清除外部原文件（不进回收站），保证只有打开保险箱才能看到内容
        rep.Report(1000, L"正在清除外部原文件...");
        if (RemoveSourcePermanently(src, isDir)) msg += L"\n\n原文件已从原位置清除，只有打开保险箱才能查看。";
        else msg += L"\n\n注意：原文件清除失败（可能被占用），请关闭占用程序后手动删除。";
    } else {
        msg += L"\n\n原文件仍保留在原位置，可自行处理。";
    }
    res.message = msg;
    return res;
}

// 安全解析相对路径（拒绝 ..、绝对路径、盘符与非法字符）
static bool SafeRelative(const std::wstring& relIn, std::wstring& relOut) {
    std::wstring s = relIn;
    if (s.empty() || s.size() > 1024) return false;
    relOut.clear();
    size_t start = 0;
    while (start <= s.size()) {
        size_t pos = s.find_first_of(L"/\\", start);
        std::wstring comp = (pos == std::wstring::npos) ? s.substr(start) : s.substr(start, pos - start);
        if (comp.empty() || comp == L"." || comp == L"..") return false;
        if (comp.find_first_of(L"<>:\"|?*") != std::wstring::npos) return false;
        if (!relOut.empty()) relOut += L"\\";
        relOut += comp;
        if (pos == std::wstring::npos) break;
        start = pos + 1;
    }
    return !relOut.empty();
}

static OpResult DoDecrypt(const std::wstring& container, const std::wstring& password, std::atomic<bool>& cancel, Reporter& rep,
                          const std::wstring& outDirOverride = L"") {
    OpResult res;
    CryptoAlg alg;
    if (!alg.Init()) { res.message = L"解密组件初始化失败（BCrypt 不可用）"; return res; }
    HANDLE hf = CreateFileW(container.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { res.message = L"无法打开保险箱文件：文件不存在或被占用。"; return res; }
    struct Closer { HANDLE h; ~Closer() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } closer{ hf };
    LARGE_INTEGER fsz = {}; GetFileSizeEx(hf, &fsz);
    const uint64_t fileSize = (uint64_t)fsz.QuadPart;
    VaultHeader hdr = {};
    if (fileSize < sizeof(VaultHeader) + 32 || !ReadExact(hf, &hdr, sizeof(hdr))) {
        res.message = L"不是有效的保险箱文件（文件过小或已损坏）。"; return res;
    }
    if (memcmp(hdr.magic, kVaultMagic, 8) != 0 || hdr.version != kVaultVersion || (hdr.type != 1 && hdr.type != 2) ||
        hdr.nameLen == 0 || hdr.nameLen > 2048 || hdr.iterations < 1000 || hdr.iterations > 2000000) {
        res.message = L"不是有效的保险箱文件，或文件头已损坏。"; return res;
    }
    std::string nameUtf8(hdr.nameLen, '\0');
    if (fileSize < sizeof(VaultHeader) + hdr.nameLen + 32 || !ReadExact(hf, &nameUtf8[0], hdr.nameLen)) {
        res.message = L"保险箱文件不完整或已损坏。"; return res;
    }
    const uint64_t cipherOffset = sizeof(VaultHeader) + hdr.nameLen;
    const uint64_t cipherLen = fileSize - cipherOffset - 32;
    if (cipherLen < 16 || (cipherLen % 16) != 0) { res.message = L"保险箱文件长度异常，可能已损坏。"; return res; }

    rep.Report(15, L"正在派生密钥（PBKDF2）...", true);
    uint8_t keys[64] = {};
    if (!DeriveKeys(alg.hmac, password, hdr.salt, hdr.iterations, keys)) { res.message = L"派生密钥失败。"; return res; }
    if (cancel) { res.canceled = true; res.message = L"已取消操作，未生成文件。"; return res; }

    // 第一遍：校验 HMAC（密码错误会在这里被拦下，不产生任何输出）
    rep.Report(160, L"正在校验密码与完整性...", true);
    std::vector<uint8_t> hdrBytes(sizeof(VaultHeader) + hdr.nameLen);
    memcpy(hdrBytes.data(), &hdr, sizeof(VaultHeader));
    memcpy(hdrBytes.data() + sizeof(VaultHeader), nameUtf8.data(), hdr.nameLen);
    bool macOk = VerifyHmacStream(hf, cipherOffset, cipherLen, &alg, keys + 32, hdrBytes.data(), hdrBytes.size(), nullptr);
    if (cancel) { res.canceled = true; res.message = L"已取消操作，未生成文件。"; return res; }
    if (!macOk) { res.message = L"密码错误，或保险箱文件已损坏。\n请确认密码大小写、输入法是否正确后重试。"; return res; }

    // 目标文件名只取主名，防止路径穿越
    std::wstring origName = Utf8ToWide(nameUtf8);
    std::wstring base = BaseName(origName);
    if (base.empty() || base == L"." || base == L".." || base.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos) {
        base = hdr.type == 2 ? L"解密文件夹" : L"解密文件";
    }
    const std::wstring outDir = outDirOverride.empty() ? ParentDir(container) : outDirOverride;
    DecReader dec;
    if (!dec.Init(hf, cipherOffset, cipherLen, &alg, keys, hdr.iv)) {
        res.message = L"密码错误，或保险箱文件已损坏。"; return res;
    }
    rep.Report(400, L"正在解密...", true);
    uint64_t doneCipher = 0;

    if (hdr.type == 1) {
        const std::wstring dest = UniquePath(outDir, base, false);
        const std::wstring tmp = dest + L".part";
        RemoveFileQuiet(tmp);
        HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                 FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
        if (out == INVALID_HANDLE_VALUE) { res.message = L"无法写入解密文件：权限不足或磁盘空间不够。"; return res; }
        std::vector<uint8_t> buf(256 * 1024);
        bool ok = true;
        uint64_t total = 0;
        while (ok && dec.Remaining() > 0) {
            if (cancel) { ok = false; break; }
            const size_t n = dec.Read(buf.data(), buf.size());
            if (!n) { ok = false; break; }
            if (!WriteAll(out, buf.data(), n)) { ok = false; break; }
            total += n;
            doneCipher = dec.cipherRead;
            rep.Report(400 + (int)(doneCipher * 600 / cipherLen), L"正在解密文件...");
        }
        if (ok && hdr.origSize != total) ok = false;
        FlushFileBuffers(out);
        CloseHandle(out);
        if (!ok) {
            RemoveFileQuiet(tmp);
            res.canceled = cancel.load();
            res.message = res.canceled ? L"已取消操作，未生成文件。" : L"解密失败：写入输出文件时出错。";
            return res;
        }
        if (!MoveFileExW(tmp.c_str(), dest.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
            RemoveFileQuiet(tmp);
            res.message = L"解密失败：无法写入目标位置。"; return res;
        }
        res.ok = true;
        res.outPath = dest;
        res.message = L"文件已解密：\n" + dest;
        return res;
    }

    // 文件夹归档
    const std::wstring root = UniquePath(outDir, base, true);
    if (!EnsureDirs(root)) { res.message = L"无法创建解密目录：权限不足或目标位置不可写。"; return res; }
    bool ok = true;
    std::wstring err;
    std::vector<uint8_t> ioBuf(256 * 1024);
    auto fail = [&](const std::wstring& m) { if (ok) { ok = false; err = m; } };
    while (ok) {
        if (cancel) { ok = false; break; }
        uint8_t kind = 0;
        if (!dec.ReadExactOut(&kind, 1)) { fail(L"归档数据不完整。"); break; }
        if (kind == 0) break;
        if (kind != 1 && kind != 2) { fail(L"归档格式异常。"); break; }
        uint8_t nb[2] = {};
        if (!dec.ReadExactOut(nb, 2)) { fail(L"归档数据不完整。"); break; }
        const uint16_t nl = (uint16_t)(nb[0] | (nb[1] << 8));
        if (nl == 0 || nl > 4096 || nl > dec.Remaining()) { fail(L"归档条目名称异常。"); break; }
        std::string nu(nl, '\0');
        if (!dec.ReadExactOut((uint8_t*)&nu[0], nl)) { fail(L"归档数据不完整。"); break; }
        std::wstring rel;
        if (!SafeRelative(Utf8ToWide(nu), rel)) { fail(L"归档条目名称不安全，已拒绝解压。"); break; }
        const std::wstring target = JoinPath(root, rel);
        if (kind == 1) {
            if (!EnsureDirs(target)) { fail(L"无法创建子目录。"); break; }
        } else {
            uint8_t sb[8] = {};
            if (!dec.ReadExactOut(sb, 8)) { fail(L"归档数据不完整。"); break; }
            uint64_t fsz2 = 0;
            for (int i = 0; i < 8; ++i) fsz2 |= ((uint64_t)sb[i]) << (8 * i);
            if (fsz2 > dec.Remaining()) { fail(L"归档数据长度异常。"); break; }
            if (!EnsureDirs(ParentDir(target))) { fail(L"无法创建子目录。"); break; }
            HANDLE out = CreateFileW(target.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                                     FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
            if (out == INVALID_HANDLE_VALUE) { fail(L"无法写入解密文件（权限不足、文件被占用或磁盘已满）。"); break; }
            uint64_t left = fsz2;
            while (left > 0) {
                if (cancel) { ok = false; break; }
                const size_t want = (size_t)std::min<uint64_t>(left, ioBuf.size());
                if (!dec.ReadExactOut(ioBuf.data(), want)) { fail(L"归档数据不完整。"); break; }
                if (!WriteAll(out, ioBuf.data(), want)) { fail(L"写入解密文件失败（磁盘可能已满）。"); break; }
                left -= want; doneCipher = dec.cipherRead;
                rep.Report(400 + (int)(doneCipher * 600 / cipherLen), L"正在解密文件夹...");
            }
            CloseHandle(out);
            if (!ok) break;
        }
    }
    if (ok && dec.Remaining() != 0) fail(L"归档数据有多余内容。");
    if (!ok) {
        RemoveTreeQuiet(root);
        res.canceled = cancel.load();
        res.message = res.canceled ? L"已取消操作，已清理未完成的文件。" : (L"解密失败：" + (err.empty() ? L"数据异常或写入失败。" : err));
        return res;
    }
    res.ok = true;
    res.outPath = root;
    res.message = L"文件夹已解密：\n" + root;
    return res;
}

bool g_embeddedMode = false;
int g_rgnW = 0, g_rgnH = 0;

// ================================================================ 界面：独立加密空间
const wchar_t* kVClass = L"WallVaultToolWnd";
const wchar_t* kCanaryName = L"_vault_check.wmlock";
HWND g_hwnd = nullptr;
HWND g_editPwd = nullptr, g_editConfirm = nullptr;
HFONT g_fTitle = nullptr, g_fSub = nullptr, g_fLabel = nullptr, g_fHint = nullptr, g_fBtn = nullptr, g_fEdit = nullptr;
HBRUSH g_editBrush = nullptr;

struct SpaceItem {
    std::wstring file;      // 容器完整路径
    std::wstring name;      // 原始名称
    bool isDir = false;
    uint64_t size = 0;
    uint64_t mtime = 0;
};
std::vector<SpaceItem> g_items;
std::vector<std::wstring> g_pending;   // 未解锁时拖入的文件，解锁后自动存入

struct LayoutRects {
    int W = 0, H = 0;
    RECT logo = {}, header = {};
    RECT cardDrop = {}, cardEnter = {}, cardList = {}, cardStatus = {};
    RECT field1 = {}, field2 = {}, chkShow = {}, btnEnter = {};
    RECT btnAddFile = {}, btnAddFolder = {}, btnLock = {};
    RECT btnPickDir = {}, btnEncFile = {}, btnEncFolder = {}, btnDelVault = {};
    RECT btnView = {}, btnRestore = {}, btnDelete = {};
    RECT listRows = {};
};
static LayoutRects g_L;
using namespace Gdiplus;

bool g_stateInit = false;
bool g_inited = false;      // 空间是否已创建（存在校验文件）
bool g_spaceChosen = false; // 是否已选定保险箱硬盘位置
bool g_unlocked = false;
bool g_showPwd = false;
int g_hover = -1, g_press = -1, g_focusEdit = 0, g_scroll = 0, g_selected = -1;
bool g_tracking = false;
std::wstring g_pwd;         // 仅解锁期间保存在内存
std::wstring g_spaceDir;
std::wstring g_statusMsg;
bool g_statusOk = true, g_statusErr = false;

bool g_busy = false;
std::atomic<bool> g_cancel{ false };
std::thread g_worker;
std::mutex g_mx;
int g_progress = 0;
std::wstring g_taskStatus;
bool g_taskDone = false, g_taskOk = false, g_taskCanceled = false;
std::wstring g_taskMsg;
int g_taskKind = 0;         // 1 存入，2 导出到桌面，3 在保险箱内直接查看
std::wstring g_workerPwd, g_workerFile;
std::vector<std::wstring> g_importQueue;
std::wstring g_taskItemName;          // 当前任务对应的条目名（用于提示）
std::wstring g_viewTarget;            // 查看任务解密后的文件/文件夹路径（-1 写入）
std::vector<std::wstring> g_viewRoots; // 本次会话产生的临时查看目录，锁定/关闭时清理

enum HitId {
    H_NONE = -1, H_ENTER = 0, H_LOCK, H_VIEW, H_RESTORE, H_DELETE, H_ADD_FILE, H_ADD_FOLDER,
    H_SHOW, H_CANCEL, H_DROP, H_PICKDIR, H_ENC_FILE, H_ENC_FOLDER, H_DEL_VAULT, H_ROW_BASE = 100
};

// ---------------- 基础工具
static std::wstring DocsDir() {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, SHGFP_TYPE_CURRENT, buf)) && buf[0])
        return buf;
    wchar_t up[MAX_PATH] = {};
    if (GetEnvironmentVariableW(L"USERPROFILE", up, MAX_PATH))
        return JoinPath(up, L"Documents");
    return L".";
}
static std::wstring DesktopDir() {
    wchar_t buf[MAX_PATH] = {};
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_DESKTOPDIRECTORY, nullptr, SHGFP_TYPE_CURRENT, buf)) && buf[0])
        return buf;
    return JoinPath(DocsDir(), L"Desktop");
}
static const wchar_t* kVaultRegKey = L"Software\\3A Wall Motion";
static std::wstring LoadSavedRoot() {
    wchar_t buf[1024] = {};
    DWORD cb = sizeof(buf) - sizeof(wchar_t);
    if (RegGetValueW(HKEY_CURRENT_USER, kVaultRegKey, L"SafeBoxRoot", RRF_RT_REG_SZ, nullptr, buf, &cb) == ERROR_SUCCESS)
        return buf;
    return L"";
}
static void SaveRoot(const std::wstring& root) {
    RegSetKeyValueW(HKEY_CURRENT_USER, kVaultRegKey, L"SafeBoxRoot", REG_SZ, root.c_str(),
                    (DWORD)((root.size() + 1) * sizeof(wchar_t)));
}
static std::wstring DefaultRootDir() { return JoinPath(DocsDir(), L"3A动态桌面"); }
static std::wstring SpaceDirUnder(const std::wstring& root) { return JoinPath(root, L"保险箱空间"); }
// 打开保险箱时解析“保险箱硬盘”位置：已选位置优先；旧版默认目录自动迁移；全新用户返回空（需先选择位置）
static std::wstring ResolveSpaceDir(bool& chosen) {
    chosen = false;
    std::wstring root = LoadSavedRoot();
    if (!root.empty()) {
        std::wstring d = SpaceDirUnder(root);
        if (EnsureDirs(d)) {
            SetFileAttributesW(d.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
            chosen = true;
            return d;
        }
    }
    // 旧版默认目录迁移：Documents\3A动态桌面\密码箱空间 -> 保险箱空间
    const std::wstring defRoot = DefaultRootDir();
    const std::wstring defDir = SpaceDirUnder(defRoot);
    const std::wstring oldDir = JoinPath(defRoot, L"密码箱空间");
    if (!PathExistsW(defDir) && PathExistsW(oldDir)) MoveFileExW(oldDir.c_str(), defDir.c_str(), 0);
    if (PathExistsW(JoinPath(defDir, kCanaryName)) || PathExistsW(oldDir)) {
        if (EnsureDirs(defDir)) {
            SetFileAttributesW(defDir.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
            SaveRoot(defRoot);
            chosen = true;
            return defDir;
        }
    }
    return L"";
}
static bool IsCanaryFile(const std::wstring& file) {
    return LowerW(BaseName(file)) == LowerW(kCanaryName);
}
static std::wstring FormatSize(uint64_t n) {
    wchar_t b[64] = {};
    if (n < 1024) swprintf(b, 64, L"%llu B", (unsigned long long)n);
    else if (n < 1024ull * 1024) swprintf(b, 64, L"%.1f KB", (double)n / 1024.0);
    else if (n < 1024ull * 1024 * 1024) swprintf(b, 64, L"%.1f MB", (double)n / (1024.0 * 1024.0));
    else swprintf(b, 64, L"%.2f GB", (double)n / (1024.0 * 1024.0 * 1024.0));
    return b;
}
static std::wstring FormatTime(uint64_t t) {
    if (t == 0) return L"";
    FILETIME ft; ft.dwLowDateTime = (DWORD)(t & 0xFFFFFFFFull); ft.dwHighDateTime = (DWORD)(t >> 32);
    SYSTEMTIME utc, loc;
    if (!FileTimeToSystemTime(&ft, &utc) || !SystemTimeToTzSpecificLocalTime(nullptr, &utc, &loc)) return L"";
    wchar_t b[64] = {};
    swprintf(b, 64, L"%04u-%02u-%02u %02u:%02u", loc.wYear, loc.wMonth, loc.wDay, loc.wHour, loc.wMinute);
    return b;
}
static bool ReadItemInfo(const std::wstring& file, SpaceItem& it) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    VaultHeader hdr = {};
    bool ok = ReadExact(h, &hdr, sizeof(hdr)) && memcmp(hdr.magic, kVaultMagic, 8) == 0 &&
              hdr.version == kVaultVersion && (hdr.type == 1 || hdr.type == 2) &&
              hdr.nameLen > 0 && hdr.nameLen <= 2048;
    std::string nu;
    if (ok) {
        nu.resize(hdr.nameLen);
        ok = ReadExact(h, &nu[0], hdr.nameLen);
    }
    CloseHandle(h);
    if (!ok) return false;
    it.file = file;
    it.name = Utf8ToWide(nu);
    if (it.name.empty()) it.name = BaseName(file);
    it.isDir = (hdr.type == 2);
    it.size = hdr.origSize;
    WIN32_FILE_ATTRIBUTE_DATA ad = {};
    if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &ad))
        it.mtime = ((uint64_t)ad.ftLastWriteTime.dwHighDateTime << 32) | ad.ftLastWriteTime.dwLowDateTime;
    return true;
}
static void RefreshItems() {
    g_items.clear();
    if (g_spaceDir.empty()) return;
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(JoinPath(g_spaceDir, L"*.wmlock").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            std::wstring full = JoinPath(g_spaceDir, fd.cFileName);
            if (IsCanaryFile(full)) continue;
            SpaceItem it;
            if (ReadItemInfo(full, it)) g_items.push_back(it);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(g_items.begin(), g_items.end(), [](const SpaceItem& a, const SpaceItem& b) {
        return LowerW(a.name) < LowerW(b.name);
    });
    if (g_selected >= (int)g_items.size()) g_selected = (int)g_items.size() - 1;
    if (g_selected < -1) g_selected = -1;
    g_scroll = std::max(0, std::min(g_scroll, std::max(0, (int)g_items.size() - 1)));
}

// ---------------- 空间校验与初始化
static bool VerifyVaultPassword(const std::wstring& container, const std::wstring& pwd, std::wstring& err) {
    CryptoAlg alg;
    if (!alg.Init()) { err = L"加密组件初始化失败（BCrypt 不可用）"; return false; }
    HANDLE hf = CreateFileW(container.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { err = L"无法打开保险箱空间校验文件。"; return false; }
    struct Closer { HANDLE h; ~Closer() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } closer{ hf };
    LARGE_INTEGER fsz = {}; GetFileSizeEx(hf, &fsz);
    const uint64_t fileSize = (uint64_t)fsz.QuadPart;
    VaultHeader hdr = {};
    if (fileSize < sizeof(VaultHeader) + 32 || !ReadExact(hf, &hdr, sizeof(hdr)) ||
        memcmp(hdr.magic, kVaultMagic, 8) != 0 || hdr.version != kVaultVersion ||
        hdr.nameLen == 0 || hdr.nameLen > 2048 || hdr.iterations < 1000 || hdr.iterations > 2000000) {
        err = L"保险箱空间校验文件已损坏。"; return false;
    }
    std::string nu(hdr.nameLen, '\0');
    if (fileSize < sizeof(VaultHeader) + hdr.nameLen + 32 || !ReadExact(hf, &nu[0], hdr.nameLen)) {
        err = L"保险箱空间校验文件不完整。"; return false;
    }
    const uint64_t cipherOffset = sizeof(VaultHeader) + hdr.nameLen;
    const uint64_t cipherLen = fileSize - cipherOffset - 32;
    if (cipherLen < 16 || (cipherLen % 16) != 0) { err = L"保险箱空间校验文件长度异常。"; return false; }
    uint8_t keys[64] = {};
    if (!DeriveKeys(alg.hmac, pwd, hdr.salt, hdr.iterations, keys)) { err = L"派生密钥失败。"; return false; }
    std::vector<uint8_t> hdrBytes(sizeof(VaultHeader) + hdr.nameLen);
    memcpy(hdrBytes.data(), &hdr, sizeof(VaultHeader));
    memcpy(hdrBytes.data() + sizeof(VaultHeader), nu.data(), hdr.nameLen);
    if (!VerifyHmacStream(hf, cipherOffset, cipherLen, &alg, keys + 32, hdrBytes.data(), hdrBytes.size(), nullptr)) {
        err = L"密码错误，请重新输入后进入。"; return false;
    }
    return true;
}
// 校验任意 .wmlock 文件密码（只验 HMAC，不落盘解密），用于点击加密文件时的密码框即时校验
static bool VerifyLockFilePassword(const std::wstring& container, const std::wstring& pwd, std::wstring& err) {
    CryptoAlg alg;
    if (!alg.Init()) { err = L"加密组件初始化失败（BCrypt 不可用）"; return false; }
    HANDLE hf = CreateFileW(container.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { err = L"无法打开加密文件。"; return false; }
    struct Closer { HANDLE h; ~Closer() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } closer{ hf };
    LARGE_INTEGER fsz = {}; GetFileSizeEx(hf, &fsz);
    const uint64_t fileSize = (uint64_t)fsz.QuadPart;
    VaultHeader hdr = {};
    if (fileSize < sizeof(VaultHeader) + 32 || !ReadExact(hf, &hdr, sizeof(hdr)) ||
        memcmp(hdr.magic, kVaultMagic, 8) != 0 || hdr.version != kVaultVersion ||
        (hdr.type != 1 && hdr.type != 2) || hdr.nameLen == 0 || hdr.nameLen > 2048 ||
        hdr.iterations < 1000 || hdr.iterations > 2000000) {
        err = L"加密文件格式无效或已损坏。"; return false;
    }
    std::string nu(hdr.nameLen, '\0');
    if (fileSize < sizeof(VaultHeader) + hdr.nameLen + 32 || !ReadExact(hf, &nu[0], hdr.nameLen)) {
        err = L"加密文件不完整或已损坏。"; return false;
    }
    const uint64_t cipherOffset = sizeof(VaultHeader) + hdr.nameLen;
    const uint64_t cipherLen = fileSize - cipherOffset - 32;
    if (cipherLen < 16 || (cipherLen % 16) != 0) { err = L"加密文件长度异常，可能已损坏。"; return false; }
    uint8_t keys[64] = {};
    if (!DeriveKeys(alg.hmac, pwd, hdr.salt, hdr.iterations, keys)) { err = L"派生密钥失败。"; return false; }
    std::vector<uint8_t> hdrBytes(sizeof(VaultHeader) + hdr.nameLen);
    memcpy(hdrBytes.data(), &hdr, sizeof(VaultHeader));
    memcpy(hdrBytes.data() + sizeof(VaultHeader), nu.data(), hdr.nameLen);
    if (!VerifyHmacStream(hf, cipherOffset, cipherLen, &alg, keys + 32, hdrBytes.data(), hdrBytes.size(), nullptr)) {
        err = L"密码错误，请重新输入。"; return false;
    }
    return true;
}
static bool InitVaultSpace(const std::wstring& pwd, std::wstring& err) {
    if (!EnsureDirs(g_spaceDir)) { err = L"无法创建保险箱空间目录：权限不足或磁盘不可写。"; return false; }
    const std::wstring canary = JoinPath(g_spaceDir, kCanaryName);
    if (PathExistsW(canary)) return true;
    wchar_t tmpDir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmpDir);
    const std::wstring tmpFile = JoinPath(tmpDir, L"wm_vault_check_" + std::to_wstring(GetCurrentProcessId()) + L".tmp");
    RemoveFileQuiet(tmpFile);
    HANDLE h = CreateFileW(tmpFile.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, nullptr);
    if (h == INVALID_HANDLE_VALUE) { err = L"无法创建校验临时文件。"; return false; }
    const char* mark = "WallMotion Vault Space Check v1";
    bool wok = WriteAll(h, mark, strlen(mark));
    CloseHandle(h);
    if (!wok) { RemoveFileQuiet(tmpFile); err = L"写入校验临时文件失败。"; return false; }
    std::atomic<bool> cancel{ false };
    Reporter rep;
    rep.fn = [](int, const std::wstring&) {};
    OpResult r = DoEncrypt(tmpFile, false, canary, pwd, false, cancel, rep);
    RemoveFileQuiet(tmpFile);
    if (!r.ok) { err = L"创建保险箱空间失败：" + r.message; return false; }
    return true;
}

// ---------------- 文件放进空间
static std::wstring UniqueContainerPath(const std::wstring& base) {
    std::wstring cand = JoinPath(g_spaceDir, base + L".wmlock");
    if (!PathExistsW(cand)) return cand;
    for (int i = 1; i < 10000; ++i) {
        cand = JoinPath(g_spaceDir, base + L" (" + std::to_wstring(i) + L").wmlock");
        if (!PathExistsW(cand)) return cand;
    }
    return cand;
}
static bool IsInsideDir(const std::wstring& path, const std::wstring& dir) {
    std::wstring p = LowerW(path), d = LowerW(dir);
    if (d.empty()) return false;
    if (d.back() != L'\\') d += L'\\';
    return p.rfind(d, 0) == 0 || p == LowerW(dir);
}
static void PushProgress(int pm, const std::wstring& s) {
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_progress = std::max(0, std::min(1000, pm));
        g_taskStatus = s;
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}
static void WorkerImport() {
    bool allOk = true, canceled = false;
    std::wstring msg;
    const size_t n = g_importQueue.size();
    for (size_t i = 0; i < n && allOk; ++i) {
        if (g_cancel) { canceled = true; break; }
        const std::wstring src = g_importQueue[i];
        if (!PathExistsW(src)) { allOk = false; msg = L"源文件不存在或无法访问：\n" + src; break; }
        if (IsInsideDir(src, g_spaceDir)) { allOk = false; msg = L"不能把保险箱空间自身放入保险箱。"; break; }
        const bool isDir = IsDirW(src);
        const std::wstring base = BaseName(src);
        const std::wstring out = UniqueContainerPath(base);
        Reporter rep;
        rep.fn = [i, n](int pm, const std::wstring& s) {
            PushProgress((int)((i * 1000 + (size_t)pm) / std::max<size_t>(1, n)), s);
        };
        OpResult r = DoEncrypt(src, isDir, out, g_workerPwd, true, g_cancel, rep);
        if (r.canceled) { canceled = true; msg = L"已取消存入操作。"; break; }
        if (!r.ok) { allOk = false; msg = r.message; break; }
        if (i + 1 == n) {
            msg = n == 1 ? (isDir ? L"文件夹已加密存入保险箱：" : L"文件已加密存入保险箱：") + base
                         : L"已将 " + std::to_wstring(n) + L" 项加密存入保险箱。";
            if (isDir && n == 1) msg = L"文件夹已加密存入保险箱：" + base;
        }
    }
    if (allOk && !canceled && msg.empty()) {
        msg = n == 1 ? L"已加密存入保险箱。" : L"已将 " + std::to_wstring(n) + L" 项加密存入保险箱。";
    }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = true; g_taskOk = allOk && !canceled; g_taskCanceled = canceled;
        g_taskMsg = msg; g_taskStatus = canceled ? L"已取消" : (allOk ? L"存入完成" : L"存入失败");
        g_progress = (allOk && !canceled) ? 1000 : 0;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP + 41, 0, 0);
}
static void WorkerRestore() {
    std::wstring desk = DesktopDir();
    EnsureDirs(desk);
    Reporter rep;
    rep.fn = [](int pm, const std::wstring& s) { PushProgress(pm, s); };
    OpResult r = DoDecrypt(g_workerFile, g_workerPwd, g_cancel, rep, desk);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = true; g_taskOk = r.ok; g_taskCanceled = r.canceled;
        g_taskMsg = r.canceled ? L"已取消导出，未生成文件。" : r.message;
        g_taskStatus = r.canceled ? L"已取消" : (r.ok ? L"导出完成" : L"导出失败");
        g_progress = r.ok ? 1000 : 0;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP + 41, 0, 0);
}
static void CleanupViewCopies() {
    for (auto& d : g_viewRoots) RemoveTreeQuiet(d);
    g_viewRoots.clear();
    g_viewTarget.clear();
}
// 任务 3：在保险箱内部直接查看——把条目解密到临时目录后立即用系统默认程序打开
static void WorkerView() {
    wchar_t tmp[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring root = JoinPath(tmp, L"WallMotionSafeView_" + std::to_wstring(GetCurrentProcessId()) +
                                             L"_" + std::to_wstring(GetTickCount64()));
    EnsureDirs(root);
    Reporter rep;
    rep.fn = [](int pm, const std::wstring& s) { PushProgress(pm, s); };
    OpResult r = DoDecrypt(g_workerFile, g_workerPwd, g_cancel, rep, root);
    if (!r.ok) RemoveTreeQuiet(root);
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = true; g_taskOk = r.ok; g_taskCanceled = r.canceled;
        g_taskMsg = r.ok ? g_taskItemName : (r.canceled ? L"已取消查看。" : r.message);
        g_taskStatus = r.canceled ? L"已取消" : (r.ok ? L"解密完成" : L"查看失败");
        g_progress = r.ok ? 1000 : 0;
        g_viewTarget = r.ok ? r.outPath : std::wstring();
        if (r.ok) g_viewRoots.push_back(root);
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_APP + 41, 0, 0);
}
static void SetStatus(const std::wstring& msg, bool ok, bool err = false) {
    g_statusMsg = msg; g_statusOk = ok; g_statusErr = err;
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, TRUE);
}
static bool StartImport(const std::vector<std::wstring>& paths) {
    if (g_busy || !g_unlocked || g_pwd.empty()) return false;
    std::vector<std::wstring> q;
    for (const auto& p : paths) {
        if (p.empty() || !PathExistsW(p)) continue;
        if (IsInsideDir(p, g_spaceDir)) continue;
        q.push_back(p);
    }
    if (q.empty()) { SetStatus(L"没有可存入的有效文件或文件夹。", false, true); return false; }
    if (g_worker.joinable()) g_worker.join();
    g_busy = true; g_cancel = false; g_taskKind = 1; g_workerPwd = g_pwd; g_importQueue = q;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = false; g_taskOk = false; g_taskCanceled = false;
        g_taskMsg.clear(); g_taskStatus = L"正在准备存入保险箱..."; g_progress = 0;
    }
    SetStatus(L"正在加密存入保险箱...", true);
    g_worker = std::thread(WorkerImport);
    return true;
}

// 点击保险箱里被加密的文件/文件夹时弹出密码确认框：密码正确才允许查看或导出
static void FillRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c);
static void StrokeRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c, float sw);
static void EnsureFonts();
struct PwdPromptCtx {
    HWND dlg = nullptr, edit = nullptr;
    HFONT fontTitle = nullptr, fontSub = nullptr, fontEdit = nullptr, fontSmall = nullptr, fontBtn = nullptr;
    HBRUSH editBrush = nullptr;
    WNDPROC editOrig = nullptr;
    std::wstring tip, errText, pwd;
    bool ok = false;
    bool hovOk = false, hovCancel = false, hovClose = false, tracking = false;
    RECT rcOk = {}, rcCancel = {}, rcClose = {}, rcEditFrame = {};
    int W = 0, H = 0, dpi = 96;
    std::function<bool(const std::wstring&, std::wstring&)> validate;
};
static bool PromptPtIn(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static void PromptPaintCard(HWND hw, PwdPromptCtx* ctx) {
    PAINTSTRUCT ps = {};
    HDC dc = BeginPaint(hw, &ps);
    const int W = ctx->W, H = ctx->H;
    const float sc = (float)ctx->dpi / 96.0f;
    auto S = [&](int v) { return MulDiv(v, ctx->dpi, 96); };
    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, W, H);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    // 先用 GDI 把整张画布铺白：避免 GDI+ 漏掉最外圈像素时透出黑底，导致描边出现左上深色线条
    {
        RECT full = { 0, 0, W, H };
        HBRUSH wb = CreateSolidBrush(RGB(255, 255, 255));
        FillRect(mem, &full, wb);
        DeleteObject(wb);
    }
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetPixelOffsetMode(PixelOffsetModeHalf);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        SolidBrush bg(Color(255, 255, 255, 255));
        g.FillRectangle(&bg, -2, -2, W + 4, H + 4);
        StrokeRound(g, 1.2f, 1.2f, (float)W - 2.4f, (float)H - 2.4f, 16.0f, Color(255, 226, 232, 240), 1.2f);
        // 左上角蓝色圆角挂锁图标
        const float ix = (float)S(24), iy = (float)S(22), is = (float)S(38);
        FillRound(g, ix, iy, is, is, is * 0.28f, Color(255, 59, 130, 246));
        {
            Pen wp(Color(255, 255, 255, 255), 2.6f * sc);
            wp.SetStartCap(LineCapRound); wp.SetEndCap(LineCapRound); wp.SetLineJoin(LineJoinRound);
            const float mx = ix + is * 0.5f;
            g.DrawArc(&wp, mx - is * 0.21f, iy + is * 0.22f, is * 0.42f, is * 0.48f, 180.0f, 180.0f);
            g.DrawLine(&wp, mx - is * 0.21f, iy + is * 0.44f, mx - is * 0.21f, iy + is * 0.50f);
            g.DrawLine(&wp, mx + is * 0.21f, iy + is * 0.44f, mx + is * 0.21f, iy + is * 0.50f);
            FillRound(g, mx - is * 0.30f, iy + is * 0.48f, is * 0.60f, is * 0.34f, is * 0.10f, Color(255, 255, 255, 255));
            SolidBrush kb(Color(255, 59, 130, 246));
            g.FillEllipse(&kb, mx - is * 0.06f, iy + is * 0.56f, is * 0.12f, is * 0.12f);
            g.FillRectangle(&kb, mx - is * 0.025f, iy + is * 0.63f, is * 0.05f, is * 0.11f);
        }
        auto drawText = [&](const std::wstring& s, RECT r, HFONT f, COLORREF col, UINT flags) {
            HDC tdc = g.GetHDC();
            SetBkMode(tdc, TRANSPARENT);
            SetTextColor(tdc, col);
            HGDIOBJ old = SelectObject(tdc, f);
            DrawTextW(tdc, s.c_str(), (int)s.size(), &r, flags | DT_NOPREFIX);
            SelectObject(tdc, old);
            g.ReleaseHDC(tdc);
        };
        drawText(L"需要输入密码", { S(74), S(16), W - S(46), S(44) }, ctx->fontTitle, RGB(15, 23, 42),
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        drawText(ctx->tip, { S(74), S(42), W - S(44), S(68) }, ctx->fontSub, RGB(100, 116, 139),
                 DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        // 密码输入框外框
        {
            const float ex = (float)ctx->rcEditFrame.left, ey = (float)ctx->rcEditFrame.top;
            const float ew = (float)(ctx->rcEditFrame.right - ctx->rcEditFrame.left);
            const float eh = (float)(ctx->rcEditFrame.bottom - ctx->rcEditFrame.top);
            FillRound(g, ex, ey, ew, eh, S(10), Color(255, 255, 255, 255));
            StrokeRound(g, ex + 0.8f, ey + 0.8f, ew - 1.6f, eh - 1.6f, S(10), Color(255, 59, 130, 246), 1.6f);
        }
        // 错误提示 / 操作提示
        if (!ctx->errText.empty())
            drawText(ctx->errText, { S(26), S(130), W - S(26), S(154) }, ctx->fontSmall, RGB(220, 38, 38),
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        else
            drawText(L"输入密码后按 Enter 确认", { S(26), S(130), W - S(26), S(154) }, ctx->fontSmall, RGB(148, 163, 184),
                     DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
        // 按钮：取消 / 确定
        auto drawBtn = [&](const RECT& r, const std::wstring& label, bool primary, bool hot) {
            const float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
            if (primary) {
                FillRound(g, x, y, w, h, S(10), hot ? Color(255, 37, 99, 235) : Color(255, 59, 130, 246));
                drawText(label, r, ctx->fontBtn, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            } else {
                FillRound(g, x, y, w, h, S(10), hot ? Color(255, 241, 245, 249) : Color(255, 255, 255, 255));
                StrokeRound(g, x + 0.8f, y + 0.8f, w - 1.6f, h - 1.6f, S(10), Color(255, 203, 213, 225), 1.2f);
                drawText(label, r, ctx->fontBtn, RGB(51, 65, 85), DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
        };
        drawBtn(ctx->rcCancel, L"取消", false, ctx->hovCancel);
        drawBtn(ctx->rcOk, L"确定", true, ctx->hovOk);
        // 关闭 X
        if (ctx->hovClose) {
            FillRound(g, (float)ctx->rcClose.left, (float)ctx->rcClose.top,
                      (float)(ctx->rcClose.right - ctx->rcClose.left), (float)(ctx->rcClose.bottom - ctx->rcClose.top),
                      S(7), Color(255, 241, 245, 249));
        }
        {
            const float cx = ((float)ctx->rcClose.left + (float)ctx->rcClose.right) * 0.5f;
            const float cy = ((float)ctx->rcClose.top + (float)ctx->rcClose.bottom) * 0.5f;
            const float d = 4.6f * sc;
            Pen xp(ctx->hovClose ? Color(255, 15, 23, 42) : Color(255, 100, 116, 139), 1.6f * sc);
            xp.SetStartCap(LineCapRound); xp.SetEndCap(LineCapRound);
            g.DrawLine(&xp, cx - d, cy - d, cx + d, cy + d);
            g.DrawLine(&xp, cx + d, cy - d, cx - d, cy + d);
        }
    }
    BitBlt(dc, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    EndPaint(hw, &ps);
}
static LRESULT CALLBACK PromptEditProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    PwdPromptCtx* ctx = (PwdPromptCtx*)GetWindowLongPtrW(hw, GWLP_USERDATA);
    if (ctx) {
        if (msg == WM_KEYDOWN) {
            if (wp == VK_RETURN) { PostMessageW(GetParent(hw), WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0); return 0; }
            if (wp == VK_ESCAPE) { PostMessageW(GetParent(hw), WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0); return 0; }
        }
        if (msg == WM_CHAR && (wp == L'\r' || wp == L'\n' || wp == 27)) return 0;
        if (ctx->editOrig) return CallWindowProcW(ctx->editOrig, hw, msg, wp, lp);
    }
    return DefWindowProcW(hw, msg, wp, lp);
}
static LRESULT CALLBACK PwdPromptProc(HWND hw, UINT msg, WPARAM wp, LPARAM lp) {
    PwdPromptCtx* ctx = (PwdPromptCtx*)GetWindowLongPtrW(hw, GWLP_USERDATA);
    switch (msg) {
    case WM_NCCREATE: {
        auto* cs = (CREATESTRUCTW*)lp;
        SetWindowLongPtrW(hw, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT:
        if (ctx) { PromptPaintCard(hw, ctx); return 0; }
        break;
    case WM_CTLCOLOREDIT:
        if (ctx && (HWND)lp == ctx->edit && ctx->editBrush) {
            SetTextColor((HDC)wp, RGB(15, 23, 42));
            SetBkColor((HDC)wp, RGB(255, 255, 255));
            return (LRESULT)ctx->editBrush;
        }
        break;
    case WM_NCHITTEST: {
        if (!ctx) break;
        POINT pt = { (short)LOWORD(lp), (short)HIWORD(lp) };
        ScreenToClient(hw, &pt);
        if (PromptPtIn(ctx->rcClose, pt.x, pt.y)) return HTCLIENT;
        const int titleLimit = MulDiv(88, ctx->dpi, 96);
        if (pt.y < titleLimit) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_SETCURSOR:
        if (ctx && LOWORD(lp) == HTCLIENT) {
            POINT pt = {};
            GetCursorPos(&pt); ScreenToClient(hw, &pt);
            const bool hand = PromptPtIn(ctx->rcOk, pt.x, pt.y) || PromptPtIn(ctx->rcCancel, pt.x, pt.y) ||
                              PromptPtIn(ctx->rcClose, pt.x, pt.y);
            SetCursor(LoadCursorW(nullptr, hand ? IDC_HAND : IDC_ARROW));
            return TRUE;
        }
        break;
    case WM_MOUSEMOVE: {
        if (!ctx) break;
        const int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
        const bool hOk = PromptPtIn(ctx->rcOk, mx, my), hCancel = PromptPtIn(ctx->rcCancel, mx, my),
                   hClose = PromptPtIn(ctx->rcClose, mx, my);
        if (hOk != ctx->hovOk || hCancel != ctx->hovCancel || hClose != ctx->hovClose) {
            ctx->hovOk = hOk; ctx->hovCancel = hCancel; ctx->hovClose = hClose;
            InvalidateRect(hw, nullptr, FALSE);
        }
        if (!ctx->tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hw, 0 };
            TrackMouseEvent(&tme);
            ctx->tracking = true;
        }
        return 0;
    }
    case WM_MOUSELEAVE:
        if (ctx) {
            ctx->tracking = false;
            if (ctx->hovOk || ctx->hovCancel || ctx->hovClose) {
                ctx->hovOk = ctx->hovCancel = ctx->hovClose = false;
                InvalidateRect(hw, nullptr, FALSE);
            }
        }
        return 0;
    case WM_LBUTTONUP: {
        if (!ctx) break;
        const int mx = (short)LOWORD(lp), my = (short)HIWORD(lp);
        if (PromptPtIn(ctx->rcOk, mx, my)) SendMessageW(hw, WM_COMMAND, MAKEWPARAM(IDOK, BN_CLICKED), 0);
        else if (PromptPtIn(ctx->rcCancel, mx, my) || PromptPtIn(ctx->rcClose, mx, my))
            SendMessageW(hw, WM_COMMAND, MAKEWPARAM(IDCANCEL, BN_CLICKED), 0);
        return 0;
    }
    case WM_COMMAND: {
        if (!ctx) break;
        const int id = LOWORD(wp);
        if (id == 3001 && HIWORD(wp) == EN_CHANGE) {
            if (!ctx->errText.empty()) { ctx->errText.clear(); InvalidateRect(hw, nullptr, FALSE); }
            return 0;
        }
        if (id == IDOK) {
            wchar_t buf[512] = {};
            GetWindowTextW(ctx->edit, buf, 512);
            const std::wstring p = buf;
            if (p.empty()) {
                ctx->errText = L"请输入密码。";
                InvalidateRect(hw, nullptr, FALSE);
                SetFocus(ctx->edit);
                return 0;
            }
            if (ctx->validate) {
                HCURSOR oldCur = SetCursor(LoadCursorW(nullptr, IDC_WAIT));
                std::wstring err;
                const bool good = ctx->validate(p, err);
                SetCursor(oldCur);
                if (!good) {
                    ctx->errText = err.empty() ? L"密码错误，请重新输入。" : err;
                    SendMessageW(ctx->edit, EM_SETSEL, 0, -1);
                    InvalidateRect(hw, nullptr, FALSE);
                    SetFocus(ctx->edit);
                    return 0;
                }
            }
            ctx->pwd = p; ctx->ok = true;
            DestroyWindow(hw);
            return 0;
        }
        if (id == IDCANCEL) { DestroyWindow(hw); return 0; }
        break;
    }
    case WM_CLOSE:
        DestroyWindow(hw);
        return 0;
    }
    return DefWindowProcW(hw, msg, wp, lp);
}
static bool PromptItemPassword(const std::wstring& itemName, const wchar_t* action, std::wstring& pwdOut,
                               const std::function<bool(const std::wstring&, std::wstring&)>& validate = {}) {
    // 兼容独立弹窗模式：点击加密文件/右键单独加密时不打开保险箱主窗口，g_hwnd 可以为空
    EnsureFonts(); // 初始化 GDI+（独立弹窗进程没有经过主窗口初始化，否则自绘卡片会全黑）
    WNDCLASSEXW wc = { sizeof(wc) };
    if (!GetClassInfoExW(GetModuleHandleW(nullptr), L"WallVaultPwdPrompt", &wc)) {
        wc.style = CS_HREDRAW | CS_VREDRAW;
        wc.lpfnWndProc = PwdPromptProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = nullptr;
        wc.lpszClassName = L"WallVaultPwdPrompt";
        RegisterClassExW(&wc);
    }
    PwdPromptCtx ctx;
    HWND owner = IsWindow(g_hwnd) ? g_hwnd : nullptr;
    UINT dpi = 96;
    if (owner) { dpi = GetDpiForWindow(owner); if (!dpi) dpi = 96; }
    else { dpi = GetDpiForSystem(); if (!dpi) dpi = 96; }
    ctx.dpi = (int)dpi;
    auto S = [&](int v) { return MulDiv(v, (int)dpi, 96); };
    ctx.W = S(420); ctx.H = S(218);
    ctx.validate = validate;
    // 文案：删除「保险箱」需要输入密码 / 打开加密文件「xxx」需要输入密码（单行显示，放不下的尾部省略）
    ctx.tip = std::wstring(action) + L"「" + itemName + L"」需要输入密码";
    ctx.rcClose = { ctx.W - S(38), S(12), ctx.W - S(12), S(38) };
    ctx.rcEditFrame = { S(24), S(80), ctx.W - S(24), S(122) };
    const int bh = S(38);
    ctx.rcCancel = { ctx.W - S(24) - S(92), ctx.H - S(18) - bh, ctx.W - S(24), ctx.H - S(18) };
    ctx.rcOk = { ctx.rcCancel.left - S(10) - S(96), ctx.rcCancel.top, ctx.rcCancel.left - S(10), ctx.rcCancel.bottom };
    auto mkFont = [&](int px, int weight) {
        return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    ctx.fontTitle = mkFont(17, FW_BOLD);
    ctx.fontSub = mkFont(13, FW_NORMAL);
    ctx.fontEdit = mkFont(15, FW_NORMAL);
    ctx.fontSmall = mkFont(12, FW_NORMAL);
    ctx.fontBtn = mkFont(14, FW_SEMIBOLD);
    ctx.editBrush = CreateSolidBrush(RGB(255, 255, 255));
    RECT orc = {};
    if (owner) GetWindowRect(owner, &orc);
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &orc, 0);
    int x = orc.left + ((orc.right - orc.left) - ctx.W) / 2;
    int y = orc.top + ((orc.bottom - orc.top) - ctx.H) / 2;
    const int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    if (x < 0) x = 0; if (y < 0) y = 0;
    if (x + ctx.W > sw) x = std::max(0, sw - ctx.W);
    if (y + ctx.H > sh) y = std::max(0, sh - ctx.H);
    ctx.dlg = CreateWindowExW(WS_EX_TOOLWINDOW, L"WallVaultPwdPrompt", L"需要输入密码",
                              WS_POPUP | WS_VISIBLE, x, y, ctx.W, ctx.H, owner, nullptr, GetModuleHandleW(nullptr), &ctx);
    if (!ctx.dlg) {
        if (ctx.fontTitle) DeleteObject(ctx.fontTitle); if (ctx.fontSub) DeleteObject(ctx.fontSub);
        if (ctx.fontEdit) DeleteObject(ctx.fontEdit); if (ctx.fontSmall) DeleteObject(ctx.fontSmall);
        if (ctx.fontBtn) DeleteObject(ctx.fontBtn); if (ctx.editBrush) DeleteObject(ctx.editBrush);
        return false;
    }
    if (HRGN rgn = CreateRoundRectRgn(0, 0, ctx.W + 1, ctx.H + 1, S(20), S(20))) SetWindowRgn(ctx.dlg, rgn, TRUE);
    const RECT ef = ctx.rcEditFrame;
    ctx.edit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_PASSWORD | ES_AUTOHSCROLL,
                               ef.left + S(12), ef.top + S(9), (ef.right - ef.left) - S(24), S(24),
                               ctx.dlg, (HMENU)3001, GetModuleHandleW(nullptr), nullptr);
    if (ctx.edit) {
        SendMessageW(ctx.edit, WM_SETFONT, (WPARAM)ctx.fontEdit, TRUE);
        SendMessageW(ctx.edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(0, 0));
        SendMessageW(ctx.edit, EM_SETCUEBANNER, TRUE, (LPARAM)L"请输入密码");
        ctx.editOrig = (WNDPROC)SetWindowLongPtrW(ctx.edit, GWLP_WNDPROC, (LONG_PTR)PromptEditProc);
        SetWindowLongPtrW(ctx.edit, GWLP_USERDATA, (LONG_PTR)&ctx);
    }
    if (owner) EnableWindow(owner, FALSE);
    SetForegroundWindow(ctx.dlg);
    SetFocus(ctx.edit);
    MSG msg = {};
    while (IsWindow(ctx.dlg) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (owner && IsWindow(owner)) { EnableWindow(owner, TRUE); SetForegroundWindow(owner); }
    if (ctx.fontTitle) DeleteObject(ctx.fontTitle);
    if (ctx.fontSub) DeleteObject(ctx.fontSub);
    if (ctx.fontEdit) DeleteObject(ctx.fontEdit);
    if (ctx.fontSmall) DeleteObject(ctx.fontSmall);
    if (ctx.fontBtn) DeleteObject(ctx.fontBtn);
    if (ctx.editBrush) DeleteObject(ctx.editBrush);
    if (ctx.ok) { pwdOut = ctx.pwd; return true; }
    return false;
}
static void StartRestore() {
    if (g_busy || !g_unlocked) return;
    if (g_selected < 0 || g_selected >= (int)g_items.size()) { SetStatus(L"请先点击选择要导出的文件或文件夹。", false, true); return; }
    SpaceItem it = g_items[g_selected];
    if (g_busy || !g_unlocked) return;
    // 已经输入密码进入保险箱：导出/查看不再重复要求输入密码
    if (g_worker.joinable()) g_worker.join();
    g_busy = true; g_cancel = false; g_taskKind = 2; g_workerPwd = g_pwd; g_workerFile = it.file;
    g_taskItemName = it.name;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = false; g_taskOk = false; g_taskCanceled = false;
        g_taskMsg.clear(); g_taskStatus = L"正在解密导出到桌面..."; g_progress = 0;
    }
    SetStatus(L"正在导出到桌面：" + it.name, true);
    g_worker = std::thread(WorkerRestore);
}
static void StartView() {
    if (g_busy || !g_unlocked) return;
    if (g_selected < 0 || g_selected >= (int)g_items.size()) { SetStatus(L"请先点击要查看的文件或文件夹。", false, true); return; }
    SpaceItem it = g_items[g_selected];
    if (g_busy || !g_unlocked) return;
    // 已进入保险箱后直接查看，不再重复弹密码框
    if (g_worker.joinable()) g_worker.join();
    g_busy = true; g_cancel = false; g_taskKind = 3; g_workerPwd = g_pwd; g_workerFile = it.file;
    g_taskItemName = it.name;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = false; g_taskOk = false; g_taskCanceled = false;
        g_taskMsg.clear(); g_taskStatus = L"正在解密到保险箱临时查看区..."; g_progress = 0;
        g_viewTarget.clear();
    }
    SetStatus(L"正在保险箱内打开：" + it.name, true);
    g_worker = std::thread(WorkerView);
}

// ---------------- 字体 / 布局 / 绘制
static void EnsureFonts() {
    static ULONG_PTR gdipTok = 0;
    if (!gdipTok) {
        Gdiplus::GdiplusStartupInput si;
        Gdiplus::GdiplusStartup(&gdipTok, &si, nullptr);
    }
    if (g_fTitle) return;
    auto mk = [](int px, int weight) {
        return CreateFontW(-px, 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                           CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    };
    g_fTitle = mk(24, FW_BOLD);
    g_fSub = mk(13, FW_NORMAL);
    g_fLabel = mk(14, FW_SEMIBOLD);
    g_fHint = mk(12, FW_NORMAL);
    g_fBtn = mk(14, FW_SEMIBOLD);
    g_fEdit = mk(15, FW_NORMAL);
    g_editBrush = CreateSolidBrush(RGB(255, 255, 255));
}
static void BuildLayout(int W, int H) {
    g_L = {};
    g_L.W = W; g_L.H = H;
    const int M = (W < 560) ? 14 : 20;
    const int cw = std::max(320, W - 2 * M);
    g_L.header = { M, 14, M + cw, 62 };
    g_L.logo = { M, 16, M + 44, 60 };
    if (!g_unlocked) {
        // 上部：拖放暂存区
        g_L.cardDrop = { M, 68, M + cw, 236 };
        g_L.btnAddFile = { M + 22, 198, M + 150, 226 };
        g_L.btnAddFolder = { M + 160, 198, M + 310, 226 };
        // 下部：密码进入区
        const int top = 246;
        g_L.cardEnter = { M, top, M + cw, H - 14 };
        // 顶部：保险箱硬盘位置（用户可自选目录）
        g_L.btnPickDir = { g_L.cardEnter.right - 132, top + 12, g_L.cardEnter.right - 20, top + 40 };
        if (g_inited) g_L.btnDelVault = { g_L.cardEnter.right - 264, top + 12, g_L.cardEnter.right - 142, top + 40 };
        const int fx = g_L.cardEnter.left + 96;
        if (!g_inited) {
            g_L.field1 = { fx, top + 58, g_L.cardEnter.right - 140, top + 96 };
            g_L.field2 = { fx, top + 112, g_L.cardEnter.right - 140, top + 150 };
            g_L.chkShow = { g_L.cardEnter.right - 130, top + 106, g_L.cardEnter.right - 22, top + 130 };
            const int bx = (g_L.cardEnter.left + g_L.cardEnter.right) / 2;
            g_L.btnEnter = { bx - 130, top + 184, bx + 130, top + 228 };
        } else {
            g_L.field1 = { fx, top + 66, g_L.cardEnter.right - 140, top + 104 };
            g_L.field2 = {};
            g_L.chkShow = { g_L.cardEnter.right - 130, top + 76, g_L.cardEnter.right - 22, top + 98 };
            const int bx = (g_L.cardEnter.left + g_L.cardEnter.right) / 2;
            g_L.btnEnter = { bx - 130, top + 134, bx + 130, top + 178 };
        }
    } else {
        g_L.cardDrop = { M, 68, M + cw, 134 };
        const int right = M + cw;
        g_L.btnLock = { right - 104, 96, right - 20, 126 };
        g_L.btnAddFolder = { right - 240, 96, right - 114, 126 };
        g_L.btnAddFile = { right - 356, 96, right - 250, 126 };
        const int listTop = 144;
        const int statusTop = H - 14 - 88;
        g_L.cardList = { M, listTop, M + cw, (int)std::max(listTop + 110, statusTop - 10) };
        g_L.cardStatus = { M, (int)std::max<LONG>(g_L.cardList.bottom + 10, statusTop), M + cw, H - 14 };
        g_L.listRows = { g_L.cardList.left + 14, g_L.cardList.top + 70, g_L.cardList.right - 14, g_L.cardList.bottom - 10 };
        g_L.btnView = { right - 396, g_L.cardStatus.top + 14, right - 294, g_L.cardStatus.top + 50 };
        g_L.btnRestore = { right - 284, g_L.cardStatus.top + 14, right - 104, g_L.cardStatus.top + 50 };
        g_L.btnDelete = { right - 94, g_L.cardStatus.top + 14, right - 18, g_L.cardStatus.top + 50 };
        // 列表卡片右上角：单独加密（保留在原位置，点击加密文件时输入密码）
        const int lr = g_L.cardList.right - 16;
        g_L.btnEncFolder = { lr - 122, g_L.cardList.top + 12, lr, g_L.cardList.top + 40 };
        g_L.btnEncFile = { lr - 234, g_L.cardList.top + 12, lr - 132, g_L.cardList.top + 40 };
        g_L.btnDelVault = { lr - 360, g_L.cardList.top + 12, lr - 244, g_L.cardList.top + 40 };
    }
}
static void UpdateEditRects() {
    if (!g_hwnd) return;
    RECT rc = {}; GetClientRect(g_hwnd, &rc);
    BuildLayout(rc.right, rc.bottom);
    auto place = [](HWND e, const RECT& f, bool show) {
        if (!e) return;
        ShowWindow(e, show ? SW_SHOW : SW_HIDE);
        if (!show) return;
        MoveWindow(e, f.left + 12, f.top + 8, std::max(40, (int)(f.right - f.left - 24)), 24, TRUE);
    };
    const bool lockedUi = !g_unlocked;
    const wchar_t* oldCue1 = lockedUi ? (g_inited ? L"输入密码进入保险箱" : L"设置密码（至少 4 位）") : nullptr;
    if (lockedUi && oldCue1) SendMessageW(g_editPwd, EM_SETCUEBANNER, TRUE, (LPARAM)oldCue1);
    place(g_editPwd, g_L.field1, lockedUi);
    place(g_editConfirm, g_L.field2, lockedUi && !g_inited);
    const WPARAM ch = g_showPwd ? 0 : (WPARAM)L'●';
    SendMessageW(g_editPwd, EM_SETPASSWORDCHAR, ch, 0);
    SendMessageW(g_editConfirm, EM_SETPASSWORDCHAR, ch, 0);
}
static std::wstring GetEditText(HWND e) {
    if (!e) return L"";
    int n = GetWindowTextLengthW(e);
    if (n <= 0) return L"";
    std::wstring s((size_t)n + 1, L'\0');
    GetWindowTextW(e, &s[0], n + 1);
    s.resize((size_t)n);
    return s;
}
static void FillRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c) {
    if (r < 0.5f) r = 0.5f;
    GraphicsPath p; const float d = r * 2.0f;
    if (w < d) { w = d; } if (h < d) { h = d; }
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    SolidBrush b(c); g.FillPath(&b, &p);
}
static void StrokeRound(Graphics& g, float x, float y, float w, float h, float r, const Color& c, float sw) {
    if (r < 0.5f) r = 0.5f;
    GraphicsPath p; const float d = r * 2.0f;
    if (w < d) w = d; if (h < d) h = d;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    Pen pen(c, sw); g.DrawPath(&pen, &p);
}
static void DrawTextC(Graphics& g, const std::wstring& s, RECT r, HFONT f, COLORREF col, UINT flags) {
    HDC dc = g.GetHDC();
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, col);
    HGDIOBJ old = SelectObject(dc, f);
    RECT rr = r;
    DrawTextW(dc, s.c_str(), (int)s.size(), &rr, flags | DT_NOPREFIX);
    SelectObject(dc, old);
    g.ReleaseHDC(dc);
}
static void PaintBtn(Graphics& g, const RECT& r, const std::wstring& label, int style,
                     bool hot, bool down, HFONT font = nullptr) {
    // style 0 主蓝, 1 次要浅色, 2 绿色, 3 红色文字, 4 蓝色文字(锁定)
    const float x = (float)r.left, y = (float)r.top, w = (float)(r.right - r.left), h = (float)(r.bottom - r.top);
    const float off = down ? 1.0f : 0.0f;
    Color fill, border, txt;
    if (style == 0) {
        fill = hot ? Color(255, 37, 99, 235) : Color(255, 59, 130, 246);
        border = Color(255, 29, 78, 216); txt = Color(255, 255, 255, 255);
    } else if (style == 2) {
        fill = hot ? Color(255, 5, 150, 105) : Color(255, 16, 185, 129);
        border = Color(255, 4, 120, 87); txt = Color(255, 255, 255, 255);
    } else if (style == 3) {
        fill = hot ? Color(255, 254, 226, 226) : Color(255, 255, 255, 255);
        border = hot ? Color(255, 239, 68, 68) : Color(255, 226, 232, 240); txt = Color(255, 185, 28, 28);
    } else if (style == 4) {
        fill = hot ? Color(255, 219, 234, 254) : Color(255, 255, 255, 255);
        border = hot ? Color(255, 96, 165, 250) : Color(255, 203, 213, 225); txt = Color(255, 37, 99, 235);
    } else {
        fill = hot ? Color(255, 241, 245, 249) : Color(255, 255, 255, 255);
        border = Color(255, 203, 213, 225); txt = Color(255, 51, 65, 85);
    }
    FillRound(g, x, y + off, w, h, 9.0f, fill);
    StrokeRound(g, x + 0.8f, y + 0.8f + off, w - 1.6f, h - 1.6f, 9.0f, border, 1.2f);
    DrawTextC(g, label, { r.left, r.top + (int)off, r.right, r.bottom + (int)off }, font ? font : g_fBtn, RGB(txt.GetR(), txt.GetG(), txt.GetB()),
              DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
}
static bool InRectPt(const RECT& r, int x, int y) {
    return x >= r.left && x < r.right && y >= r.top && y < r.bottom;
}
static int HitTestUI(int x, int y) {
    if (!g_unlocked) {
        if (InRectPt(g_L.btnPickDir, x, y)) return H_PICKDIR;
        if (g_inited && InRectPt(g_L.btnDelVault, x, y)) return H_DEL_VAULT;
        if (InRectPt(g_L.field1, x, y) || InRectPt(g_L.field2, x, y)) return H_NONE;
        if (InRectPt(g_L.chkShow, x, y)) return H_SHOW;
        if (InRectPt(g_L.btnEnter, x, y)) return H_ENTER;
        if (InRectPt(g_L.btnAddFile, x, y)) return H_ADD_FILE;
        if (InRectPt(g_L.btnAddFolder, x, y)) return H_ADD_FOLDER;
        if (InRectPt(g_L.cardDrop, x, y)) return H_DROP;
        return H_NONE;
    }
    if (InRectPt(g_L.btnLock, x, y)) return H_LOCK;
    if (InRectPt(g_L.btnAddFile, x, y)) return H_ADD_FILE;
    if (InRectPt(g_L.btnAddFolder, x, y)) return H_ADD_FOLDER;
    if (g_busy) {
        RECT cr = { g_L.btnView.left, g_L.cardStatus.top + 14, g_L.btnDelete.right, g_L.cardStatus.top + 50 };
        if (InRectPt(cr, x, y)) return H_CANCEL;
        return H_NONE;
    }
    if (InRectPt(g_L.btnDelVault, x, y)) return H_DEL_VAULT;
    if (InRectPt(g_L.btnEncFile, x, y)) return H_ENC_FILE;
    if (InRectPt(g_L.btnEncFolder, x, y)) return H_ENC_FOLDER;
    if (InRectPt(g_L.btnView, x, y)) return H_VIEW;
    if (InRectPt(g_L.btnRestore, x, y)) return H_RESTORE;
    if (InRectPt(g_L.btnDelete, x, y)) return H_DELETE;
    if (InRectPt(g_L.listRows, x, y)) {
        const int rowH = 36;
        const int idx = g_scroll + (y - g_L.listRows.top) / rowH;
        if (idx >= 0 && idx < (int)g_items.size()) return H_ROW_BASE + idx;
    }
    return H_NONE;
}
static int VisibleRowCount() {
    const int h = (int)(g_L.listRows.bottom - g_L.listRows.top);
    return std::max(1, h / 36);
}
static void EnterAction();
static void LockVault();
static void PickAndAdd(bool folder, bool toPending);

static void PaintVault(HWND hwnd, HDC hdcTarget = nullptr) {
    RECT rc = {}; GetClientRect(hwnd, &rc);
    const int W = rc.right, H = rc.bottom;
    if (W <= 0 || H <= 0) return;
    BuildLayout(W, H);
    HDC hdcScreen = hdcTarget ? hdcTarget : GetDC(hwnd);
    HDC mem = CreateCompatibleDC(hdcScreen);
    HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, W, H);
    HGDIOBJ oldBmp = SelectObject(mem, bmp);
    {
        Graphics g(mem);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
        LinearGradientBrush bg(Point(0, 0), Point(0, H), Color(255, 246, 248, 252), Color(255, 239, 243, 250));
        g.FillRectangle(&bg, 0, 0, W, H);

        // 头部 logo
        {
            const float x = (float)g_L.logo.left, y = (float)g_L.logo.top, s = 44.0f;
            FillRound(g, x, y, s, s, 12.0f, Color(255, 47, 107, 255));
            Pen sh(Color(255, 255, 255, 255), 2.8f);
            sh.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
            g.DrawArc(&sh, x + 13.0f, y + 8.0f, 18.0f, 19.0f, 180.0f, 180.0f);
            g.DrawLine(&sh, x + 13.0f, y + 17.5f, x + 13.0f, y + 20.0f);
            g.DrawLine(&sh, x + 31.0f, y + 17.5f, x + 31.0f, y + 20.0f);
            SolidBrush wb(Color(255, 255, 255, 255));
            FillRound(g, x + 9.0f, y + 19.0f, 26.0f, 17.0f, 4.0f, Color(255, 255, 255, 255));
            SolidBrush kb(Color(255, 47, 107, 255));
            g.FillEllipse(&kb, x + 19.0f, y + 24.0f, 6.0f, 6.0f);
            g.FillRectangle(&kb, x + 21.0f, y + 29.0f, 2.0f, 5.0f);
        }
        const COLORREF COLORDRAW = RGB(15, 23, 42);
        DrawTextC(g, L"保险箱", { g_L.logo.right + 12, 14, g_L.header.right, 42 }, g_fTitle, COLORDRAW,
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        const std::wstring sub = g_unlocked
            ? L"独立加密空间 · 进入保险箱后可直接查看/导出文件，不需要重复输入密码"
            : (g_inited ? L"独立的加密空间 · 把文件或文件夹拖入，输入密码进入后自动加密存入保险箱"
                        : L"首次使用：设置一个密码创建保险箱；也可先把文件或文件夹拖入暂存");
        DrawTextC(g, sub, { g_L.logo.right + 12, 40, g_L.header.right - 178, 62 }, g_fSub, RGB(100, 116, 139),
                  DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        if (!g_unlocked) {
            // -------- 锁定界面：拖放区
            FillRound(g, (float)g_L.cardDrop.left, (float)g_L.cardDrop.top,
                      (float)(g_L.cardDrop.right - g_L.cardDrop.left), (float)(g_L.cardDrop.bottom - g_L.cardDrop.top),
                      16.0f, Color(255, 255, 255, 255));
            StrokeRound(g, g_L.cardDrop.left + 0.8f, g_L.cardDrop.top + 0.8f,
                        (float)(g_L.cardDrop.right - g_L.cardDrop.left) - 1.6f,
                        (float)(g_L.cardDrop.bottom - g_L.cardDrop.top) - 1.6f, 16.0f, Color(255, 226, 232, 240), 1.2f);
            // 虚线投放框
            {
                const float dx = (float)g_L.cardDrop.left + 18, dy = (float)g_L.cardDrop.top + 24;
                const float dw = 96.0f, dh = 72.0f;
                FillRound(g, dx, dy, dw, dh, 12.0f, Color(255, 239, 246, 255));
                StrokeRound(g, dx + 0.8f, dy + 0.8f, dw - 1.6f, dh - 1.6f, 12.0f, Color(255, 191, 219, 254), 1.4f);
                Pen ap(Color(255, 59, 130, 246), 2.6f);
                ap.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                g.DrawLine(&ap, dx + 48.0f, dy + 20.0f, dx + 48.0f, dy + 44.0f);
                g.DrawLine(&ap, dx + 48.0f, dy + 44.0f, dx + 39.0f, dy + 35.0f);
                g.DrawLine(&ap, dx + 48.0f, dy + 44.0f, dx + 57.0f, dy + 35.0f);
                g.DrawLine(&ap, dx + 34.0f, dy + 52.0f, dx + 62.0f, dy + 52.0f);
            }
            const int tx = g_L.cardDrop.left + 130;
            DrawTextC(g, L"把文件或文件夹拖到这里", { tx, g_L.cardDrop.top + 28, g_L.cardDrop.right - 18, g_L.cardDrop.top + 58 },
                      g_fLabel, COLORDRAW, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            std::wstring d2;
            if (!g_pending.empty()) {
                d2 = L"已暂存 " + std::to_wstring(g_pending.size()) + L" 项，输入密码进入后自动加密存入；可继续拖入";
            } else {
                d2 = L"无需先解锁：拖入的物品会先暂存，输入密码进入保险箱后自动加密存入并清除外部原文件（仅保险箱内可见）";
            }
            DrawTextC(g, d2, { tx, g_L.cardDrop.top + 58, g_L.cardDrop.right - 18, g_L.cardDrop.top + 104 },
                      g_fHint, g_pending.empty() ? RGB(100, 116, 139) : RGB(37, 99, 235),
                      DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS);
            const bool h1 = (g_hover == H_ADD_FILE), h2 = (g_hover == H_ADD_FOLDER);
            PaintBtn(g, g_L.btnAddFile, L"＋ 选择文件", 1, h1, g_press == H_ADD_FILE, g_fHint);
            PaintBtn(g, g_L.btnAddFolder, L"＋ 选择文件夹", 1, h2, g_press == H_ADD_FOLDER, g_fHint);

            // -------- 锁定界面：密码进入区
            FillRound(g, (float)g_L.cardEnter.left, (float)g_L.cardEnter.top,
                      (float)(g_L.cardEnter.right - g_L.cardEnter.left), (float)(g_L.cardEnter.bottom - g_L.cardEnter.top),
                      16.0f, Color(255, 255, 255, 255));
            StrokeRound(g, g_L.cardEnter.left + 0.8f, g_L.cardEnter.top + 0.8f,
                        (float)(g_L.cardEnter.right - g_L.cardEnter.left) - 1.6f,
                        (float)(g_L.cardEnter.bottom - g_L.cardEnter.top) - 1.6f, 16.0f, Color(255, 226, 232, 240), 1.2f);
            // 保险箱硬盘位置（可选）
            {
                const std::wstring loc = g_spaceChosen
                    ? (L"保险箱硬盘：" + ParentDir(g_spaceDir))
                    : std::wstring(L"保险箱硬盘：尚未选择存放位置，请先点击右侧选择文件夹");
                DrawTextC(g, loc, { g_L.cardEnter.left + 22, g_L.cardEnter.top + 12,
                                    (g_inited ? g_L.btnDelVault.left : g_L.btnPickDir.left) - 10, g_L.cardEnter.top + 40 },
                          g_fHint, g_spaceChosen ? RGB(51, 65, 85) : RGB(185, 28, 28),
                          DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                PaintBtn(g, g_L.btnPickDir, g_spaceChosen ? L"更改位置" : L"选择位置", 4,
                         g_hover == H_PICKDIR, g_press == H_PICKDIR, g_fHint);
                if (g_inited)
                    PaintBtn(g, g_L.btnDelVault, L"删除保险箱", 3, g_hover == H_DEL_VAULT, g_press == H_DEL_VAULT, g_fHint);
            }
            auto drawField = [&](const RECT& f, const std::wstring& label, bool focused) {
                DrawTextC(g, label, { g_L.cardEnter.left + 20, f.top, f.left - 8, f.bottom }, g_fLabel,
                          RGB(30, 41, 59), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
                FillRound(g, (float)f.left, (float)f.top, (float)(f.right - f.left), (float)(f.bottom - f.top), 10.0f,
                          Color(255, 255, 255, 255));
                StrokeRound(g, f.left + 0.9f, f.top + 0.9f, (float)(f.right - f.left) - 1.8f,
                            (float)(f.bottom - f.top) - 1.8f, 10.0f,
                            focused ? Color(255, 59, 130, 246) : Color(255, 203, 213, 225), focused ? 1.8f : 1.2f);
            };
            if (!g_inited) {
                drawField(g_L.field1, L"设置密码", g_focusEdit == 1);
                drawField(g_L.field2, L"确认密码", g_focusEdit == 2);
            } else {
                drawField(g_L.field1, L"密码", g_focusEdit == 1);
            }
            // 显示密码复选框
            {
                const bool on = g_showPwd, hot = (g_hover == H_SHOW);
                const float bx = (float)g_L.chkShow.left, by = (float)g_L.chkShow.top + 3.0f;
                FillRound(g, bx, by, 16.0f, 16.0f, 4.0f, on ? Color(255, 59, 130, 246) : Color(255, 255, 255, 255));
                StrokeRound(g, bx + 0.8f, by + 0.8f, 14.4f, 14.4f, 4.0f,
                            on ? Color(255, 59, 130, 246) : (hot ? Color(255, 96, 165, 250) : Color(255, 148, 163, 184)), 1.4f);
                if (on) {
                    Pen ck(Color(255, 255, 255, 255), 2.0f);
                    ck.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                    PointF pts[3] = { { bx + 4.0f, by + 8.2f }, { bx + 7.0f, by + 11.4f }, { bx + 12.4f, by + 5.4f } };
                    g.DrawLines(&ck, pts, 3);
                }
                DrawTextC(g, L"显示密码", { g_L.chkShow.left + 22, g_L.chkShow.top, g_L.chkShow.right, g_L.chkShow.bottom },
                          g_fLabel, RGB(51, 65, 85), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
            const int infoTop = (!g_inited ? g_L.field2.bottom : g_L.field1.bottom) + 6;
            DrawTextC(g, (!g_inited ? L"密码至少 4 位；密码不会保存到任何文件，忘记后无法恢复"
                                    : L"密码不会保存到任何文件；密码错误无法进入空间"),
                      { g_L.cardEnter.left + 22, infoTop, g_L.cardEnter.right - 22, infoTop + 24 }, g_fHint,
                      RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            const bool hotEnter = (g_hover == H_ENTER);
            PaintBtn(g, g_L.btnEnter, g_inited ? L"进入保险箱" : L"创建保险箱并进入", 0, hotEnter, g_press == H_ENTER);
            if (!g_statusMsg.empty()) {
                DrawTextC(g, g_statusMsg, { g_L.cardEnter.left + 40, g_L.btnEnter.bottom + 14, g_L.cardEnter.right - 40, g_L.cardEnter.bottom - 10 },
                          g_fLabel, g_statusErr ? RGB(185, 28, 28) : RGB(37, 99, 235), DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
            } else if (!g_pending.empty()) {
                DrawTextC(g, L"输入密码进入后，将自动把暂存的 " + std::to_wstring(g_pending.size()) + L" 项加密存入保险箱",
                          { g_L.cardEnter.left + 40, g_L.btnEnter.bottom + 14, g_L.cardEnter.right - 40, g_L.cardEnter.bottom - 10 },
                          g_fLabel, RGB(37, 99, 235), DT_CENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
            } else {
                DrawTextC(g, L"空间位置：" + g_spaceDir, { g_L.cardEnter.left + 22, g_L.cardEnter.bottom - 34, g_L.cardEnter.right - 22, g_L.cardEnter.bottom - 10 },
                          g_fHint, RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            }
        } else {
            // -------- 已解锁：顶部拖放 + 操作栏
            FillRound(g, (float)g_L.cardDrop.left, (float)g_L.cardDrop.top,
                      (float)(g_L.cardDrop.right - g_L.cardDrop.left), (float)(g_L.cardDrop.bottom - g_L.cardDrop.top),
                      16.0f, Color(255, 255, 255, 255));
            StrokeRound(g, g_L.cardDrop.left + 0.8f, g_L.cardDrop.top + 0.8f,
                        (float)(g_L.cardDrop.right - g_L.cardDrop.left) - 1.6f,
                        (float)(g_L.cardDrop.bottom - g_L.cardDrop.top) - 1.6f, 16.0f, Color(255, 226, 232, 240), 1.2f);
            {
                const float dx = (float)g_L.cardDrop.left + 20, dy = (float)g_L.cardDrop.top + 18;
                FillRound(g, dx, dy, 44.0f, 44.0f, 12.0f, Color(255, 236, 253, 245));
                Pen ch(Color(255, 13, 148, 136), 2.2f);
                ch.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                g.DrawArc(&ch, dx + 13.0f, dy + 8.0f, 18.0f, 18.0f, 180.0f, 160.0f);
                g.DrawLine(&ch, dx + 13.0f, dy + 17.0f, dx + 13.0f, dy + 21.0f);
                g.DrawLine(&ch, dx + 31.0f, dy + 17.0f, dx + 31.0f, dy + 21.0f);
                FillRound(g, dx + 10.0f, dy + 21.0f, 24.0f, 16.0f, 4.0f, Color(255, 13, 148, 136));
            }
            const int tx = g_L.cardDrop.left + 78;
            const int btnLeft = g_L.btnAddFile.left;
            DrawTextC(g, L"已进入保险箱空间", { tx, g_L.cardDrop.top + 18, btnLeft - 8, g_L.cardDrop.top + 42 },
                      g_fLabel, COLORDRAW, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            DrawTextC(g, L"拖入文件或文件夹即可加密存入，原文件不在桌面/回收站留副本", 
                      { tx, g_L.cardDrop.top + 42, btnLeft - 8, g_L.cardDrop.top + 66 },
                      g_fHint, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            PaintBtn(g, g_L.btnAddFile, L"＋ 添加文件", 1, g_hover == H_ADD_FILE, g_press == H_ADD_FILE, g_fHint);
            PaintBtn(g, g_L.btnAddFolder, L"＋ 添加文件夹", 1, g_hover == H_ADD_FOLDER, g_press == H_ADD_FOLDER, g_fHint);
            PaintBtn(g, g_L.btnLock, L"锁定", 4, g_hover == H_LOCK, g_press == H_LOCK, g_fHint);

            // -------- 列表卡片
            FillRound(g, (float)g_L.cardList.left, (float)g_L.cardList.top,
                      (float)(g_L.cardList.right - g_L.cardList.left), (float)(g_L.cardList.bottom - g_L.cardList.top),
                      16.0f, Color(255, 255, 255, 255));
            StrokeRound(g, g_L.cardList.left + 0.8f, g_L.cardList.top + 0.8f,
                        (float)(g_L.cardList.right - g_L.cardList.left) - 1.6f,
                        (float)(g_L.cardList.bottom - g_L.cardList.top) - 1.6f, 16.0f, Color(255, 226, 232, 240), 1.2f);
            DrawTextC(g, L"保险箱内容（" + std::to_wstring(g_items.size()) + L" 项）",
                      { g_L.cardList.left + 20, g_L.cardList.top + 12, g_L.btnDelVault.left - 8, g_L.cardList.top + 40 },
                      g_fLabel, COLORDRAW, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
            PaintBtn(g, g_L.btnDelVault, L"删除保险箱", 3, g_hover == H_DEL_VAULT, g_press == H_DEL_VAULT, g_fHint);
            PaintBtn(g, g_L.btnEncFile, L"单独加密文件", 1, g_hover == H_ENC_FILE, g_press == H_ENC_FILE, g_fHint);
            PaintBtn(g, g_L.btnEncFolder, L"单独加密文件夹", 1, g_hover == H_ENC_FOLDER, g_press == H_ENC_FOLDER, g_fHint);
            // 表头
            const int hdrY = g_L.cardList.top + 44;
            DrawTextC(g, L"名称", { g_L.listRows.left + 8, hdrY, g_L.listRows.left + 340, hdrY + 22 }, g_fHint, RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawTextC(g, L"大小 / 类型", { g_L.listRows.left + 350, hdrY, g_L.listRows.left + 490, hdrY + 22 }, g_fHint, RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            DrawTextC(g, L"存入时间", { g_L.listRows.left + 500, hdrY, g_L.listRows.right - 8, hdrY + 22 }, g_fHint, RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            { SolidBrush lb(Color(255, 241, 245, 249)); g.FillRectangle(&lb, g_L.listRows.left + 6, hdrY + 22, g_L.listRows.right - g_L.listRows.left - 12, 1); }

            const int rowH = 36;
            const int vis = VisibleRowCount();
            const int maxScroll = std::max(0, (int)g_items.size() - vis);
            if (g_scroll > maxScroll) g_scroll = maxScroll;
            if (g_items.empty()) {
                DrawTextC(g, L"保险箱还是空的\r\n把文件或文件夹拖入窗口，就会自动加密存入这里",
                          { g_L.listRows.left, g_L.listRows.top, g_L.listRows.right, g_L.listRows.bottom },
                          g_fLabel, RGB(148, 163, 184), DT_CENTER | DT_VCENTER | DT_WORDBREAK);
            } else {
                const int y0 = g_L.listRows.top;
                const int bottomLimit = g_L.listRows.bottom;
                for (int r = 0; r < vis; ++r) {
                    const int idx = g_scroll + r;
                    if (idx >= (int)g_items.size()) break;
                    const int ry = y0 + r * rowH;
                    const RECT rowRc = { g_L.listRows.left, ry, g_L.listRows.right, ry + rowH };
                    const bool sel = (idx == g_selected);
                    const bool rowHover = (g_hover == H_ROW_BASE + idx);
                    if (sel) FillRound(g, (float)rowRc.left, (float)ry, (float)(rowRc.right - rowRc.left), 30.0f, 8.0f, Color(255, 239, 246, 255));
                    else if (rowHover) FillRound(g, (float)rowRc.left, (float)ry, (float)(rowRc.right - rowRc.left), 30.0f, 8.0f, Color(255, 248, 250, 252));
                    const SpaceItem& it = g_items[idx];
                    // 小图标
                    {
                        const float ix = (float)g_L.listRows.left + 10.0f, iy = (float)ry + 7.0f;
                        const Color ic = it.isDir ? Color(255, 245, 158, 11) : Color(255, 59, 130, 246);
                        FillRound(g, ix, iy, 20.0f, 20.0f, 5.0f, Color(255, 241, 245, 249));
                        if (it.isDir) FillRound(g, ix + 4.0f, iy + 5.0f, 12.0f, 9.0f, 2.0f, ic);
                        else { FillRound(g, ix + 5.0f, iy + 3.5f, 10.0f, 13.0f, 2.0f, ic); }
                    }
                    DrawTextC(g, it.name, { rowRc.left + 38, ry, rowRc.left + 338, ry + 30 },
                              g_fLabel, sel ? RGB(30, 64, 175) : RGB(15, 23, 42), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    const std::wstring meta = it.isDir ? L"文件夹" : FormatSize(it.size);
                    DrawTextC(g, meta, { rowRc.left + 350, ry, rowRc.left + 488, ry + 30 },
                              g_fHint, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    DrawTextC(g, FormatTime(it.mtime), { rowRc.left + 500, ry, rowRc.right - 8, ry + 30 },
                              g_fHint, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
                    if (ry + rowH > bottomLimit) break;
                }
                if ((int)g_items.size() > vis) {
                    // 简易滚动条
                    const float sx = (float)g_L.listRows.right - 4.0f;
                    const float trackH = (float)(g_L.listRows.bottom - g_L.listRows.top);
                    const float thumbH = std::max(24.0f, trackH * (float)vis / (float)g_items.size());
                    const float thumbY = (float)g_L.listRows.top + (trackH - thumbH) * ((float)g_scroll / (float)std::max(1, (int)g_items.size() - vis));
                    FillRound(g, sx, (float)g_L.listRows.top, 4.0f, trackH, 2.0f, Color(255, 241, 245, 249));
                    FillRound(g, sx, thumbY, 4.0f, thumbH, 2.0f, Color(255, 203, 213, 225));
                }
            }

            // -------- 底部状态 / 操作卡片
            FillRound(g, (float)g_L.cardStatus.left, (float)g_L.cardStatus.top,
                      (float)(g_L.cardStatus.right - g_L.cardStatus.left), (float)(g_L.cardStatus.bottom - g_L.cardStatus.top),
                      16.0f, Color(255, 255, 255, 255));
            StrokeRound(g, g_L.cardStatus.left + 0.8f, g_L.cardStatus.top + 0.8f,
                        (float)(g_L.cardStatus.right - g_L.cardStatus.left) - 1.6f,
                        (float)(g_L.cardStatus.bottom - g_L.cardStatus.top) - 1.6f, 16.0f, Color(255, 226, 232, 240), 1.2f);
            {
                const std::wstring msg = g_busy ? g_taskStatus : (g_statusMsg.empty()
                    ? (g_items.empty() ? L"空间是空的：拖入文件或文件夹开始存入" : L"共 " + std::to_wstring(g_items.size()) + L" 项；双击条目直接查看，点「导出到桌面」可还原")
                    : g_statusMsg);
                int prog = 0;
                { std::lock_guard<std::mutex> lk(g_mx); prog = g_progress; }
                const bool err = !g_busy && g_statusErr;
                const bool ok = g_busy ? true : (g_statusMsg.empty() ? true : g_statusOk);
                const float cy = (float)g_L.cardStatus.top + 34.0f;
                const float ix = (float)g_L.cardStatus.left + 30.0f;
                SolidBrush ib(err ? Color(255, 220, 38, 38) : (ok ? Color(255, 13, 148, 106) : Color(255, 148, 163, 184)));
                g.FillEllipse(&ib, ix - 10.0f, cy - 10.0f, 20.0f, 20.0f);
                Pen p(Color(255, 255, 255, 255), 2.2f);
                p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
                if (err) {
                    g.DrawLine(&p, ix, cy - 4.5f, ix, cy + 1.5f);
                    { SolidBrush wb(Color(255, 255, 255, 255)); g.FillEllipse(&wb, ix - 1.4f, cy + 4.0f, 2.8f, 2.8f); }
                } else {
                    PointF pts[3] = { { ix - 4.6f, cy + 0.2f }, { ix - 1.2f, cy + 3.6f }, { ix + 5.2f, cy - 3.6f } };
                    g.DrawLines(&p, pts, 3);
                }
                RECT tr = { g_L.cardStatus.left + 48, g_L.cardStatus.top + 12, g_L.btnView.left - 10, g_L.cardStatus.bottom - 8 };
                DrawTextC(g, msg, tr, g_fLabel, err ? RGB(185, 28, 28) : RGB(51, 65, 85), DT_LEFT | DT_VCENTER | DT_WORDBREAK | DT_END_ELLIPSIS);
                if (g_busy) {
                    const RECT pb = { g_L.cardStatus.left + 22, g_L.cardStatus.bottom - 24, g_L.cardStatus.right - 22, g_L.cardStatus.bottom - 14 };
                    FillRound(g, (float)pb.left, (float)pb.top, (float)(pb.right - pb.left), 8.0f, 4.0f, Color(255, 226, 232, 240));
                    const float fw = (float)(pb.right - pb.left) * std::max(0, std::min(1000, prog)) / 1000.0f;
                    if (fw > 2.0f)
                        FillRound(g, (float)pb.left, (float)pb.top, std::max(fw, 8.0f), 8.0f, 4.0f, Color(255, 59, 130, 246));
                    PaintBtn(g, { g_L.btnView.left, g_L.cardStatus.top + 14, g_L.btnDelete.right, g_L.cardStatus.top + 50 },
                             g_cancel ? L"正在取消..." : L"取消", 1, g_hover == H_CANCEL, g_press == H_CANCEL, g_fHint);
                } else {
                    PaintBtn(g, g_L.btnView, L"查看", 0, g_hover == H_VIEW, g_press == H_VIEW, g_fBtn);
                    PaintBtn(g, g_L.btnRestore, L"导出到桌面", 2, g_hover == H_RESTORE, g_press == H_RESTORE, g_fBtn);
                    PaintBtn(g, g_L.btnDelete, L"删除", 3, g_hover == H_DELETE, g_press == H_DELETE, g_fBtn);
                }
            }
        }
    }
    BitBlt(hdcScreen, 0, 0, W, H, mem, 0, 0, SRCCOPY);
    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    if (!hdcTarget) ReleaseDC(hwnd, hdcScreen);
}

// ---------------- 交互逻辑
static bool PickFiles(std::vector<std::wstring>& out, bool folder) {
    out.clear();
    if (folder) {
        BROWSEINFOW bi = {};
        bi.hwndOwner = g_hwnd;
        bi.lpszTitle = L"选择要存入保险箱的文件夹";
        bi.ulFlags = BIF_NEWDIALOGSTYLE | BIF_RETURNONLYFSDIRS;
        PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
        if (!pidl) return false;
        wchar_t buf[MAX_PATH] = {};
        const bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
        CoTaskMemFree(pidl);
        if (!ok) return false;
        out.push_back(buf);
        return true;
    }
    std::vector<wchar_t> buf(32768, 0);
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_hwnd;
    ofn.lpstrFilter = L"所有文件 (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = (DWORD)buf.size();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY | OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    ofn.lpstrTitle = L"选择要存入保险箱的文件";
    if (!GetOpenFileNameW(&ofn)) return false;
    const wchar_t* p = buf.data();
    const wchar_t* first = p;
    p += wcslen(p) + 1;
    if (*p == 0) {
        out.push_back(first);
    } else {
        const std::wstring dir = first;
        while (*p) {
            out.push_back(JoinPath(dir, p));
            p += wcslen(p) + 1;
        }
    }
    return !out.empty();
}
static void PickAndAdd(bool folder, bool toPending) {
    if (g_busy) return;
    std::vector<std::wstring> paths;
    if (!PickFiles(paths, folder)) return;
    if (toPending) {
        for (auto& p : paths) g_pending.push_back(p);
        SetStatus(L"", true);
        if (g_editPwd) SetFocus(g_editPwd);
        InvalidateRect(g_hwnd, nullptr, TRUE);
    } else {
        StartImport(paths);
    }
}
// 选择保险箱硬盘位置：用户可把保险箱指定到任意磁盘/文件夹；如旧位置已有保险箱则迁移全部加密文件
static void PickStorageLocation() {
    if (g_busy || g_unlocked) return;
    BROWSEINFOW bi = {};
    bi.hwndOwner = g_hwnd;
    bi.lpszTitle = L"选择作为「保险箱硬盘」的文件夹（建议选择空间充足的磁盘）";
    bi.ulFlags = BIF_NEWDIALOGSTYLE | BIF_RETURNONLYFSDIRS;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return;
    wchar_t buf[MAX_PATH] = {};
    const bool got = SHGetPathFromIDListW(pidl, buf) != FALSE;
    CoTaskMemFree(pidl);
    if (!got || !buf[0]) return;
    const std::wstring newRoot = buf;
    const std::wstring newDir = SpaceDirUnder(newRoot);
    if (!EnsureDirs(newDir)) {
        SetStatus(L"无法在该位置创建保险箱目录，请换一个可写文件夹。", false, true);
        return;
    }
    const std::wstring oldDir = g_spaceDir;
    const bool same = !oldDir.empty() && _wcsicmp(oldDir.c_str(), newDir.c_str()) == 0;
    const bool newHasVault = PathExistsW(JoinPath(newDir, kCanaryName));
    const bool oldHasVault = !oldDir.empty() && PathExistsW(JoinPath(oldDir, kCanaryName));
    if (!same && newHasVault && oldHasVault) {
        MessageBoxW(g_hwnd, L"目标位置已经有一个保险箱，请选择一个空文件夹作为新的保险箱硬盘。",
                    L"保险箱 · 选择位置", MB_ICONWARNING);
        return;
    }
    bool moved = false, failed = false;
    if (!same && !oldDir.empty() && PathExistsW(oldDir)) {
        WIN32_FIND_DATAW fd = {};
        HANDLE h = FindFirstFileW(JoinPath(oldDir, L"*").c_str(), &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                const std::wstring name = fd.cFileName;
                const std::wstring src = JoinPath(oldDir, name);
                const std::wstring dst = JoinPath(newDir, name);
                if (PathExistsW(dst)) {
                    if (LowerW(name) != LowerW(kCanaryName)) failed = true;
                    continue;
                }
                if (MoveFileExW(src.c_str(), dst.c_str(), MOVEFILE_COPY_ALLOWED)) moved = true;
                else if (LowerW(name) != LowerW(kCanaryName)) failed = true;
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        }
        if (!failed) RemoveDirectoryW(oldDir.c_str());
    }
    SetFileAttributesW(newDir.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_NOT_CONTENT_INDEXED);
    g_spaceDir = newDir;
    g_spaceChosen = true;
    SaveRoot(newRoot);
    g_inited = PathExistsW(JoinPath(g_spaceDir, kCanaryName));
    RefreshItems();
    if (failed) SetStatus(L"已切换保险箱位置，但部分旧文件未能迁移，请检查原位置。", false, true);
    else if (!same && moved) SetStatus(L"已切换保险箱硬盘位置并迁移原保险箱内容：" + newRoot, true);
    else SetStatus(L"已设置保险箱硬盘位置：" + newRoot, true);
    UpdateEditRects();
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

// 单独加密：加密文件保留在原位置（生成同名 .wmlock），只有点击它输入密码才能打开
static std::wstring InlineLockPath(const std::wstring& src) {
    std::wstring cand = src + L".wmlock";
    if (!PathExistsW(cand)) return cand;
    for (int i = 1; i < 10000; ++i) {
        cand = src + L" (" + std::to_wstring(i) + L").wmlock";
        if (!PathExistsW(cand)) return cand;
    }
    return cand;
}
static void EncryptPathsInline(const std::vector<std::wstring>& paths, const std::wstring& pwd) {
    if (paths.empty() || pwd.size() < 4) return;
    int okN = 0;
    std::wstring firstErr;
    for (const auto& src : paths) {
        if (!PathExistsW(src)) { if (firstErr.empty()) firstErr = L"源文件不存在或无法访问"; continue; }
        if (!g_spaceDir.empty() && IsInsideDir(src, g_spaceDir)) { if (firstErr.empty()) firstErr = L"不能单独加密保险箱空间自身"; continue; }
        const bool isDir = IsDirW(src);
        const std::wstring out = InlineLockPath(src);
        Reporter rep;
        rep.fn = [](int, const std::wstring&) {};
        std::atomic<bool> cancel{ false };
        OpResult r = DoEncrypt(src, isDir, out, pwd, true, cancel, rep);
        if (r.ok) ++okN;
        else if (firstErr.empty()) firstErr = r.message;
    }
    if (okN > 0) {
        SetStatus(L"已单独加密 " + std::to_wstring(okN) + L" 项：加密文件保留在原位置，点击加密文件输入密码即可打开。", true);
    }
    if (!firstErr.empty()) {
        if (okN == 0) SetStatus(L"单独加密失败：" + firstErr, false, true);
        else SetStatus(L"部分项目已单独加密（成功 " + std::to_wstring(okN) + L" 项），失败：" + firstErr, false, true);
    }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, TRUE);
}
static void StandaloneEncrypt(bool folder) {
    if (g_busy) return;
    std::vector<std::wstring> paths;
    if (!PickFiles(paths, folder)) return;
    const std::wstring name = paths.size() == 1 ? BaseName(paths[0]) : (std::to_wstring(paths.size()) + L" 个项目");
    std::wstring pwd;
    if (!PromptItemPassword(name, folder ? L"单独加密文件夹" : L"单独加密文件", pwd,
                            [](const std::wstring& p, std::wstring& e) {
                                if (p.size() < 4) { e = L"单独加密密码至少需要 4 位。"; return false; }
                                return true;
                            })) return;
    SetStatus(L"正在单独加密，请稍候...", true);
    UpdateWindow(g_hwnd);
    EncryptPathsInline(paths, pwd);
}

// 删除保险箱：永久清空保险箱空间并清除密码，恢复为可重新设置的未创建状态
static void DeleteVaultFilesUnder(const std::wstring& dir, bool& allOk) {
    WIN32_FIND_DATAW fd = {};
    HANDLE h = FindFirstFileW(JoinPath(dir, L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        const std::wstring name = fd.cFileName;
        if (name == L"." || name == L"..") continue;
        const std::wstring p = JoinPath(dir, name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            DeleteVaultFilesUnder(p, allOk);
            if (!RemoveDirectoryW(p.c_str())) allOk = false;
        } else {
            SetFileAttributesW(p.c_str(), FILE_ATTRIBUTE_NORMAL);
            if (!DeleteFileW(p.c_str())) allOk = false;
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}
static void DeleteVault() {
    if (g_busy) return;
    if (!g_inited || g_spaceDir.empty()) {
        SetStatus(L"当前还没有保险箱，无需删除。", false, true);
        return;
    }
    if (!g_unlocked) {
        std::wstring pwd;
        const std::wstring canary = JoinPath(g_spaceDir, kCanaryName);
        if (!PromptItemPassword(L"保险箱", L"删除", pwd,
                                [canary](const std::wstring& p, std::wstring& e) {
                                    return VerifyVaultPassword(canary, p, e);
                                })) return;
    }
    const std::wstring warn = L"确认删除保险箱？\n\n保险箱空间内的 " + std::to_wstring(g_items.size()) +
        L" 项加密文件将被永久删除，无法恢复。\n单独加密后留在原位置的文件不受影响。\n\n删除后可以重新设置密码创建新的保险箱。";
    if (MessageBoxW(g_hwnd, warn.c_str(), L"删除保险箱", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    CleanupViewCopies();
    bool ok = true;
    DeleteVaultFilesUnder(g_spaceDir, ok);
    if (!RemoveDirectoryW(g_spaceDir.c_str()) && PathExistsW(g_spaceDir)) ok = false;
    g_unlocked = false;
    g_inited = false;
    g_pwd.clear();
    g_showPwd = false;
    g_items.clear();
    g_selected = -1;
    g_scroll = 0;
    SetWindowTextW(g_editPwd, L"");
    SetWindowTextW(g_editConfirm, L"");
    g_statusMsg = ok ? L"保险箱已删除，可重新设置密码创建新的保险箱。"
                     : L"保险箱已删除，但部分文件未能移除，请手动检查存放目录。";
    g_statusErr = !ok;
    g_statusOk = ok;
    UpdateEditRects();
    if (g_editPwd) SetFocus(g_editPwd);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

static void LockVault() {
    if (!g_unlocked) return;
    if (g_busy) { g_cancel = true; if (g_worker.joinable()) g_worker.join(); g_busy = false; }
    { std::lock_guard<std::mutex> lk(g_mx); g_taskDone = false; g_taskKind = 0; g_taskOk = false; g_taskCanceled = false; g_taskMsg.clear(); }
    CleanupViewCopies();   // 锁定后清除保险箱临时解密出来的查看副本
    g_unlocked = false;
    g_pwd.clear();
    SetWindowTextW(g_editPwd, L"");
    SetWindowTextW(g_editConfirm, L"");
    g_statusMsg.clear(); g_statusErr = false; g_selected = -1; g_scroll = 0;
    UpdateEditRects();
    if (g_editPwd) SetFocus(g_editPwd);
    InvalidateRect(g_hwnd, nullptr, TRUE);
}
static void EnterAction() {
    if (g_unlocked || g_busy) return;
    if (!g_spaceChosen || g_spaceDir.empty()) {
        SetStatus(L"请先选择保险箱硬盘位置（点击右上角「选择位置」选定存放文件夹）。", false, true);
        return;
    }
    const std::wstring pwd = GetEditText(g_editPwd);
    std::wstring err;
    if (!g_inited) {
        const std::wstring cfm = GetEditText(g_editConfirm);
        if (pwd.size() < 4) { SetStatus(L"密码至少需要 4 位，请重新输入。", false, true); SetFocus(g_editPwd); return; }
        if (pwd != cfm) { SetStatus(L"两次输入的密码不一致，请重新输入。", false, true); SetFocus(g_editConfirm); return; }
        if (!InitVaultSpace(pwd, err)) { SetStatus(err, false, true); return; }
        g_inited = true;
    } else {
        if (pwd.empty()) { SetStatus(L"请输入密码后再进入保险箱。", false, true); SetFocus(g_editPwd); return; }
        if (!VerifyVaultPassword(JoinPath(g_spaceDir, kCanaryName), pwd, err)) {
            SetStatus(err, false, true);
            SetWindowTextW(g_editPwd, L"");
            SetFocus(g_editPwd);
            return;
        }
    }
    g_pwd = pwd;
    g_unlocked = true;
    g_showPwd = false;
    SetWindowTextW(g_editPwd, L"");
    SetWindowTextW(g_editConfirm, L"");
    g_selected = -1; g_scroll = 0;
    RefreshItems();
    UpdateEditRects();
    g_statusMsg.clear(); g_statusErr = false;
    std::vector<std::wstring> pend;
    pend.swap(g_pending);
    if (!pend.empty()) {
        SetStatus(L"已进入保险箱，正在把暂存的 " + std::to_wstring(pend.size()) + L" 项加密存入...", true);
        StartImport(pend);
    } else {
        SetStatus(L"", true);
    }
    InvalidateRect(g_hwnd, nullptr, TRUE);
}
static void DeleteSelected() {
    if (g_busy || g_selected < 0 || g_selected >= (int)g_items.size()) return;
    const SpaceItem it = g_items[g_selected];
    const std::wstring q = L"确定从保险箱删除「" + it.name + L"」吗？\n\n加密文件会移入回收站，之后无法再从保险箱还原（除非从回收站恢复加密文件）。";
    if (MessageBoxW(g_hwnd, q.c_str(), L"保险箱 · 删除", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2) != IDYES) return;
    if (RecyclePath(it.file) || RemoveFileQuiet(it.file)) {
        RefreshItems();
        SetStatus(L"已从保险箱删除：" + it.name, true);
    } else {
        SetStatus(L"删除失败：文件可能被占用或权限不足。", false, true);
    }
    InvalidateRect(g_hwnd, nullptr, TRUE);
}

static LRESULT CALLBACK EditSub(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        PostMessageW(GetParent(h), WM_APP + 42, 0, 0);
        return 0;
    }
    if (msg == WM_CHAR && wp == L'\r') return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

static LRESULT CALLBACK VaultProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        EnsureFonts();
        g_editPwd = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP,
                                    0, 0, 100, 24, hwnd, (HMENU)(INT_PTR)1001, GetModuleHandleW(nullptr), nullptr);
        g_editConfirm = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP,
                                        0, 0, 100, 24, hwnd, (HMENU)(INT_PTR)1002, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_editPwd, WM_SETFONT, (WPARAM)g_fEdit, TRUE);
        SendMessageW(g_editConfirm, WM_SETFONT, (WPARAM)g_fEdit, TRUE);
        SendMessageW(g_editPwd, EM_SETLIMITTEXT, 256, 0);
        SendMessageW(g_editConfirm, EM_SETLIMITTEXT, 256, 0);
        SetWindowSubclass(g_editPwd, EditSub, 1, 0);
        SetWindowSubclass(g_editConfirm, EditSub, 2, 0);
        DragAcceptFiles(hwnd, TRUE);
        g_unlocked = false;
        UpdateEditRects();
        components::AttachToolShortcutButton(hwnd, 6, true, 20, false, 12, 168, 28);
        return 0;
    }
    case WM_SIZE:
        UpdateEditRects();
        components::LayoutToolShortcutButton(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        BeginPaint(hwnd, &ps);
        PaintVault(hwnd, ps.hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        PaintVault(hwnd, (HDC)wp);
        return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)wp;
        SetTextColor(dc, RGB(15, 23, 42));
        SetBkColor(dc, RGB(255, 255, 255));
        return (LRESULT)g_editBrush;
    }
    case WM_COMMAND: {
        const int id = LOWORD(wp), code = HIWORD(wp);
        if ((id == 1001 || id == 1002) && (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
            const int which = (id == 1001) ? 1 : 2;
            g_focusEdit = (code == EN_SETFOCUS) ? which : (g_focusEdit == which ? 0 : g_focusEdit);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_SETTEXT: {
        LRESULT r = DefWindowProcW(hwnd, msg, wp, lp);
        UpdateEditRects();
        return r;
    }
    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme); g_tracking = true;
        }
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        const int h = HitTestUI(x, y);
        if (h != g_hover) { g_hover = h; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE:
        g_tracking = false; g_hover = H_NONE; InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hover != H_NONE) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_MOUSEWHEEL: {
        if (g_unlocked && !g_items.empty()) {
            const int vis = VisibleRowCount();
            const int maxScroll = std::max(0, (int)g_items.size() - vis);
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            const int step = delta > 0 ? -1 : 1;
            g_scroll = std::max(0, std::min(maxScroll, g_scroll + step));
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        const int h = HitTestUI(x, y);
        if (h >= H_ROW_BASE) {
            g_selected = h - H_ROW_BASE;
            InvalidateRect(hwnd, nullptr, FALSE);
            SetFocus(hwnd);
            return 0;
        }
        if (h >= 0) { g_press = h; SetCapture(hwnd); InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONUP: {
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        const int h = HitTestUI(x, y), pressed = g_press;
        if (pressed >= 0) {
            g_press = -1;
            if (GetCapture() == hwnd) ReleaseCapture();
            InvalidateRect(hwnd, nullptr, FALSE);
            if (h == pressed) {
                if (pressed == H_ENTER) EnterAction();
                else if (pressed == H_SHOW) { g_showPwd = !g_showPwd; UpdateEditRects(); InvalidateRect(hwnd, nullptr, FALSE); }
                else if (pressed == H_ADD_FILE) PickAndAdd(false, !g_unlocked);
                else if (pressed == H_ADD_FOLDER) PickAndAdd(true, !g_unlocked);
                else if (pressed == H_DROP) PickAndAdd(false, !g_unlocked);
                else if (pressed == H_PICKDIR) PickStorageLocation();
                else if (pressed == H_DEL_VAULT) DeleteVault();
                else if (pressed == H_ENC_FILE) StandaloneEncrypt(false);
                else if (pressed == H_ENC_FOLDER) StandaloneEncrypt(true);
                else if (pressed == H_LOCK) LockVault();
                else if (pressed == H_VIEW) StartView();
                else if (pressed == H_RESTORE) StartRestore();
                else if (pressed == H_DELETE) DeleteSelected();
                else if (pressed == H_CANCEL) { g_cancel = true; InvalidateRect(hwnd, nullptr, FALSE); }
            }
        }
        return 0;
    }
    case WM_LBUTTONDBLCLK: {
        if (g_unlocked && !g_busy) {
            const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
            const int h = HitTestUI(x, y);
            if (h >= H_ROW_BASE) { g_selected = h - H_ROW_BASE; StartView(); }
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_press >= 0) { g_press = -1; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)wp;
        const UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        std::vector<std::wstring> paths;
        for (UINT i = 0; i < n; ++i) {
            wchar_t buf[32768] = {};
            if (DragQueryFileW(drop, i, buf, 32768) > 0) paths.push_back(buf);
        }
        DragFinish(drop);
        if (g_busy) { SetStatus(L"当前正在处理，请等待完成后再拖入。", false, true); return 0; }
        if (!g_unlocked) {
            for (auto& p : paths) g_pending.push_back(p);
            SetStatus(L"", true);
            if (g_editPwd) SetFocus(g_editPwd);
            InvalidateRect(hwnd, nullptr, TRUE);
        } else if (!paths.empty()) {
            StartImport(paths);
        }
        return 0;
    }
    case WM_APP + 42:
        EnterAction();
        return 0;
    case WM_APP + 41: {
        bool done = false, ok = false, canceled = false;
        std::wstring msg;
        { std::lock_guard<std::mutex> lk(g_mx); done = g_taskDone; ok = g_taskOk; canceled = g_taskCanceled; msg = g_taskMsg; }
        if (done) {
            if (g_worker.joinable()) g_worker.join();
            g_busy = false;
            const int kind = g_taskKind;
            g_taskKind = 0;
            if (kind == 1) {
                RefreshItems();
                if (!canceled) SetStatus(ok ? (msg.empty() ? L"已加密存入保险箱。" : msg) : (msg.empty() ? L"存入失败。" : msg), ok, !ok);
            } else if (kind == 2) {
                if (!canceled) SetStatus(ok ? (msg.empty() ? L"已导出到桌面。" : msg) : (msg.empty() ? L"导出失败。" : msg), ok, !ok);
                else SetStatus(L"已取消导出，未生成文件。", false, false);
            } else if (kind == 3) {
                if (ok && !canceled) {
                    std::wstring target;
                    { std::lock_guard<std::mutex> lk(g_mx); target = g_viewTarget; }
                    if (!target.empty()) {
                        bool opened = false;
                        if (IsDirW(target)) {
                            const std::wstring args = L"\"" + target + L"\"";
                            opened = (INT_PTR)ShellExecuteW(hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL) > 32;
                        } else {
                            opened = (INT_PTR)ShellExecuteW(hwnd, L"open", target.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32;
                        }
                        if (opened)
                            SetStatus(L"已在保险箱内查看「" + g_taskItemName + L"」；锁定或关闭保险箱会自动清理临时副本", true);
                        else
                            SetStatus(L"已解密「" + g_taskItemName + L"」但无法调用默认打开程序，请改用「导出到桌面」", false, true);
                    } else {
                        SetStatus(L"查看失败：未生成解密文件。", false, true);
                    }
                } else {
                    SetStatus(canceled ? L"已取消查看。" : (msg.empty() ? L"查看失败。" : msg), false, !canceled);
                }
            }
            if (g_unlocked && g_editPwd) SetFocus(hwnd);
            InvalidateRect(hwnd, nullptr, TRUE);
        }
        return 0;
    }
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_busy) { g_cancel = true; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_DESTROY: {
        g_cancel = true;
        if (g_worker.joinable()) g_worker.join();
        CleanupViewCopies();
        DragAcceptFiles(hwnd, FALSE);
        g_hwnd = nullptr; g_editPwd = nullptr; g_editConfirm = nullptr;
        g_busy = false; g_unlocked = false; g_pwd.clear();
        if (!g_embeddedMode) PostQuitMessage(0);
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void EnsureClass() {
    WNDCLASSEXW wc = {};
    if (GetClassInfoExW(GetModuleHandleW(nullptr), kVClass, &wc)) return;
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = VaultProc;
    HINSTANCE hi = GetModuleHandleW(nullptr);
    wc.hInstance = hi;
    wc.hIcon = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(3), IMAGE_ICON, 32, 32, LR_DEFAULTCOLOR);
    wc.hIconSm = (HICON)LoadImageW(hi, MAKEINTRESOURCEW(3), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR);
    if (!wc.hIcon) wc.hIcon = LoadIconW(hi, MAKEINTRESOURCEW(1));
    if (!wc.hIconSm) wc.hIconSm = wc.hIcon;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kVClass;
    RegisterClassExW(&wc);
}
static void InitState() {
    if (g_stateInit) return;
    g_stateInit = true;
    g_spaceDir = ResolveSpaceDir(g_spaceChosen);
    g_inited = g_spaceChosen && PathExistsW(JoinPath(g_spaceDir, kCanaryName));
    RefreshItems();
}
static void RestoreToStandalone() {
    if (!g_hwnd || !IsWindow(g_hwnd)) return;
    g_embeddedMode = false;
    const LONG_PTR st = GetWindowLongPtrW(g_hwnd, GWL_STYLE);
    SetWindowLongPtrW(g_hwnd, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN);
    const LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, (ex & ~WS_EX_TOOLWINDOW) | WS_EX_APPWINDOW);
    SetWindowLongPtrW(g_hwnd, GWLP_HWNDPARENT, 0);
    SetWindowRgn(g_hwnd, nullptr, TRUE);
    RECT wa = {}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    const int w = 780, h = 620;
    const int x = wa.left + std::max(0, (int)(wa.right - wa.left - w) / 2);
    const int y = wa.top + std::max(0, (int)(wa.bottom - wa.top - h) / 2);
    SetWindowPos(g_hwnd, HWND_TOP, x, y, w, h, SWP_FRAMECHANGED | SWP_SHOWWINDOW);
}

} // namespace

void Open(HWND owner) {
    EnsureClass();
    EnsureFonts();
    InitState();
    if (g_hwnd && IsWindow(g_hwnd)) {
        if (GetWindowLongPtrW(g_hwnd, GWL_STYLE) & WS_POPUP) RestoreToStandalone();
        ShowWindow(g_hwnd, SW_SHOW);
        SetForegroundWindow(g_hwnd);
        return;
    }
    g_embeddedMode = false;
    g_rgnW = g_rgnH = 0;
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_ACCEPTFILES, kVClass, L"3A保险箱",
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, 780, 620, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hw) {
        RECT wa = {}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int x = wa.left + std::max(0, (int)(wa.right - wa.left - 780) / 2);
        const int y = wa.top + std::max(0, (int)(wa.bottom - wa.top - 620) / 2);
        SetWindowPos(hw, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetForegroundWindow(hw);
        if (!g_unlocked && g_editPwd) SetFocus(g_editPwd);
    }
}

void ShowEmbedded(HWND owner, const RECT& screenRect) {
    EnsureClass();
    EnsureFonts();
    InitState();
    const int w = std::max(320, (int)(screenRect.right - screenRect.left));
    const int h = std::max(200, (int)(screenRect.bottom - screenRect.top));
    if (!g_hwnd || !IsWindow(g_hwnd)) {
        g_embeddedMode = true;
        g_rgnW = g_rgnH = 0;
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES, kVClass, L"保险箱",
                                  WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                                  screenRect.left, screenRect.top, w, h, owner, nullptr,
                                  GetModuleHandleW(nullptr), nullptr);
        if (!hw) return;
    } else {
        const LONG_PTR st = GetWindowLongPtrW(g_hwnd, GWL_STYLE);
        if (!(st & WS_POPUP)) {
            g_embeddedMode = true;
            SetWindowLongPtrW(g_hwnd, GWL_STYLE, (st & ~WS_OVERLAPPEDWINDOW) | WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN);
            const LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, (ex & ~WS_EX_APPWINDOW) | WS_EX_TOOLWINDOW);
            SetWindowLongPtrW(g_hwnd, GWLP_HWNDPARENT, (LONG_PTR)owner);
            SetWindowPos(g_hwnd, HWND_TOP, screenRect.left, screenRect.top, w, h, SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
        } else {
            RECT wr = {}; GetWindowRect(g_hwnd, &wr);
            if (wr.left != screenRect.left || wr.top != screenRect.top || wr.right != screenRect.right || wr.bottom != screenRect.bottom)
                SetWindowPos(g_hwnd, HWND_TOP, screenRect.left, screenRect.top, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
            else if (!IsWindowVisible(g_hwnd)) ShowWindow(g_hwnd, SW_SHOWNOACTIVATE);
        }
        g_embeddedMode = true;
    }
    if (g_hwnd && (g_rgnW != w || g_rgnH != h)) {
        HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, 18, 18);
        SetWindowRgn(g_hwnd, rgn, TRUE);
        g_rgnW = w; g_rgnH = h;
    }
}

void HideEmbedded() {
    if (g_hwnd && IsWindow(g_hwnd) && IsWindowVisible(g_hwnd) && (GetWindowLongPtrW(g_hwnd, GWL_STYLE) & WS_POPUP)) {
        ShowWindow(g_hwnd, SW_HIDE);
        if (g_unlocked) LockVault();
    }
}

int RunStandalone() {
    auto argVal = [](const wchar_t* flag) -> std::wstring {
        const wchar_t* cl = GetCommandLineW();
        if (!cl || !flag) return L"";
        const size_t fl = wcslen(flag);
        const wchar_t* p = cl;
        while ((p = wcsstr(p, flag)) != nullptr) {
            if (p > cl && p[-1] != L' ' && p[-1] != L'\t') { p += fl; continue; }
            p += fl;
            while (*p == L' ' || *p == L'\t') ++p;
            if (*p != L'"') {
                const wchar_t* e = p;
                while (*e && *e != L' ' && *e != L'\t') ++e;
                return std::wstring(p, e - p);
            }
            ++p;
            const wchar_t* e = wcschr(p, L'"');
            if (!e) return p;
            return std::wstring(p, e - p);
        }
        return L"";
    };
    // 清理过期（6 小时前）的加密文件临时查看目录，避免磁盘残留
    auto cleanupOldViews = []() {
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        WIN32_FIND_DATAW fd = {};
        HANDLE h = FindFirstFileW(JoinPath(tmp, L"WallMotionSafeView_*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        FILETIME nowFt = {};
        GetSystemTimeAsFileTime(&nowFt);
        const uint64_t now = ((uint64_t)nowFt.dwHighDateTime << 32) | nowFt.dwLowDateTime;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            const uint64_t mt = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            if (now > mt && (now - mt) / 10000000ull > 6ull * 3600ull)
                RemoveTreeQuiet(JoinPath(tmp, fd.cFileName));
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };
    const std::wstring encPath = argVal(L"--encrypt-path");
    const std::wstring lockPath = argVal(L"--open-lock");
    if (!lockPath.empty()) {
        // 点击 .wmlock 加密文件：只显示密码弹窗，不打开后面的保险箱窗口；密码正确后直接解密并用系统程序打开
        if (!PathExistsW(lockPath)) return 0;
        cleanupOldViews();
        std::wstring pwd;
        if (!PromptItemPassword(BaseName(lockPath), L"打开加密文件", pwd,
                                [lockPath](const std::wstring& p, std::wstring& e) {
                                    return VerifyLockFilePassword(lockPath, p, e);
                                })) return 0;
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        const std::wstring root = JoinPath(tmp, L"WallMotionSafeView_" + std::to_wstring(GetCurrentProcessId()) +
                                                 L"_" + std::to_wstring(GetTickCount64()));
        EnsureDirs(root);
        Reporter rep;
        rep.fn = [](int, const std::wstring&) {};
        std::atomic<bool> cancel{ false };
        OpResult r = DoDecrypt(lockPath, pwd, cancel, rep, root);
        if (r.ok && !r.outPath.empty()) {
            if (IsDirW(r.outPath)) {
                const std::wstring args = L"\"" + r.outPath + L"\"";
                ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
            } else {
                ShellExecuteW(nullptr, L"open", r.outPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            }
        } else {
            RemoveTreeQuiet(root);
            const std::wstring msg = L"无法打开加密文件：\n" + (r.message.empty() ? L"文件已损坏或无法解密。" : r.message);
            MessageBoxW(nullptr, msg.c_str(), L"保险箱", MB_ICONWARNING | MB_OK);
        }
        return 0;
    }
    if (!encPath.empty()) {
        // 资源管理器右键「使用保险箱单独加密」：只显示密码弹窗 → 原地打包加密生成同名 .wmlock
        if (!PathExistsW(encPath)) return 0;
        std::wstring pwd;
        if (!PromptItemPassword(BaseName(encPath), IsDirW(encPath) ? L"单独加密文件夹" : L"单独加密文件", pwd,
                                [](const std::wstring& p, std::wstring& e) {
                                    if (p.size() < 4) { e = L"单独加密密码至少需要 4 位。"; return false; }
                                    return true;
                                })) return 0;
        EncryptPathsInline({ encPath }, pwd);
        return 0;
    }
    // 正常打开保险箱主窗口
    Open(nullptr);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace vault

