// vault.cpp —— 电脑工具 · 密码箱：给文件 / 文件夹加密，生成 .wmlock 密码箱文件
// 安全设计：
//   · AES-256-CBC + PKCS#7 加密内容；HMAC-SHA256 对「文件头 + 密文」做认证（先验后解密）
//   · 密钥由 PBKDF2-HMAC-SHA256(password, 16 字节随机盐, 200000 次) 派生 64 字节：前 32 字节加密密钥，后 32 字节 MAC 密钥
//   · 文件夹先按自定义流式归档格式（目录/文件条目）打包，再整体加密进同一个 .wmlock 文件
#include "vault.h"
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
        rep.Report(1000, L"正在把原文件移入回收站...");
        if (RecyclePath(src)) msg += L"\n\n原文件已移入回收站（可还原）。";
        else msg += L"\n\n注意：原文件移入回收站失败，请手动删除原文件。";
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

static OpResult DoDecrypt(const std::wstring& container, const std::wstring& password, std::atomic<bool>& cancel, Reporter& rep) {
    OpResult res;
    CryptoAlg alg;
    if (!alg.Init()) { res.message = L"解密组件初始化失败（BCrypt 不可用）"; return res; }
    HANDLE hf = CreateFileW(container.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                            FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (hf == INVALID_HANDLE_VALUE) { res.message = L"无法打开密码箱文件：文件不存在或被占用。"; return res; }
    struct Closer { HANDLE h; ~Closer() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } closer{ hf };
    LARGE_INTEGER fsz = {}; GetFileSizeEx(hf, &fsz);
    const uint64_t fileSize = (uint64_t)fsz.QuadPart;
    VaultHeader hdr = {};
    if (fileSize < sizeof(VaultHeader) + 32 || !ReadExact(hf, &hdr, sizeof(hdr))) {
        res.message = L"不是有效的密码箱文件（文件过小或已损坏）。"; return res;
    }
    if (memcmp(hdr.magic, kVaultMagic, 8) != 0 || hdr.version != kVaultVersion || (hdr.type != 1 && hdr.type != 2) ||
        hdr.nameLen == 0 || hdr.nameLen > 2048 || hdr.iterations < 1000 || hdr.iterations > 2000000) {
        res.message = L"不是有效的密码箱文件，或文件头已损坏。"; return res;
    }
    std::string nameUtf8(hdr.nameLen, '\0');
    if (fileSize < sizeof(VaultHeader) + hdr.nameLen + 32 || !ReadExact(hf, &nameUtf8[0], hdr.nameLen)) {
        res.message = L"密码箱文件不完整或已损坏。"; return res;
    }
    const uint64_t cipherOffset = sizeof(VaultHeader) + hdr.nameLen;
    const uint64_t cipherLen = fileSize - cipherOffset - 32;
    if (cipherLen < 16 || (cipherLen % 16) != 0) { res.message = L"密码箱文件长度异常，可能已损坏。"; return res; }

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
    if (!macOk) { res.message = L"密码错误，或密码箱文件已损坏。\n请确认密码大小写、输入法是否正确后重试。"; return res; }

    // 目标文件名只取主名，防止路径穿越
    std::wstring origName = Utf8ToWide(nameUtf8);
    std::wstring base = BaseName(origName);
    if (base.empty() || base == L"." || base == L".." || base.find_first_of(L"<>:\"/\\|?*") != std::wstring::npos) {
        base = hdr.type == 2 ? L"解密文件夹" : L"解密文件";
    }
    const std::wstring outDir = ParentDir(container);
    DecReader dec;
    if (!dec.Init(hf, cipherOffset, cipherLen, &alg, keys, hdr.iv)) {
        res.message = L"密码错误，或密码箱文件已损坏。"; return res;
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
    res.message = L"文件夹已解密：\n" + root;
    return res;
}

bool g_embeddedMode = false;
int g_rgnW = 0, g_rgnH = 0;

// ================================================================ 窗口界面
const wchar_t* kVClass = L"WallVaultToolWnd";
HWND g_hwnd = nullptr;
HWND g_editPwd = nullptr, g_editConfirm = nullptr;
HFONT g_fTitle = nullptr, g_fSub = nullptr, g_fLabel = nullptr, g_fHint = nullptr, g_fBtn = nullptr, g_fEdit = nullptr;
HBRUSH g_editBrush = nullptr;

struct LayoutRects {
    int W = 0, H = 0;
    RECT header = {}, card1 = {}, card2 = {}, card3 = {};
    RECT logo = {}, field1 = {}, field2 = {}, chkShow = {}, chkRecycle = {}, btn[3] = {}, btnCancel = {}, progress = {};
};
static LayoutRects g_L;

bool g_showPwd = false;
bool g_recycle = true;
int g_hover = -1;       // 0/1/2 三个主按钮，3 显示密码，4 移入回收站，5 取消
int g_press = -1;
bool g_tracking = false;
int g_focusEdit = 0;    // 1 密码，2 确认密码

std::atomic<bool> g_busy{ false };
std::atomic<bool> g_cancel{ false };
std::thread g_worker;
std::mutex g_mx;
std::wstring g_taskStatus;
int g_progress = 0;     // 0..1000，-1 不确定
bool g_taskDone = false;
bool g_taskOk = false;
bool g_taskCanceled = false;
std::wstring g_taskMsg;
std::wstring g_lastMsg;
bool g_lastOk = false;
bool g_lastWasCancel = false;
int g_taskType = 0;     // 0 加密文件，1 加密文件夹，2 解密
std::wstring g_taskPath, g_taskPwd;
bool g_taskRecycle = false;

const UINT WM_VAULT_UPDATE = WM_APP + 41;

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
    g_fBtn = mk(15, FW_SEMIBOLD);
    g_fEdit = mk(15, FW_NORMAL);
    g_editBrush = CreateSolidBrush(RGB(255, 255, 255));
}

static void BuildLayout(int W, int H) {
    g_L = {};
    g_L.W = W; g_L.H = H;
    const int M = (W < 560) ? 14 : 20;
    const int cw = std::max(320, W - 2 * M);
    int y = 16;
    g_L.header = { M, y, M + cw, y + 48 };
    g_L.logo = { M, y + 2, M + 44, y + 46 };
    y += 48 + 10;
    g_L.card1 = { M, y, M + cw, y + 148 };
    y += 148 + 12;
    g_L.card2 = { M, y, M + cw, y + 126 };
    y += 126 + 12;
    g_L.card3 = { M, y, M + cw, std::max(y + 74, H - 14) };

    // 卡片1：密码 / 确认密码 / 显示密码
    const int fx = g_L.card1.left + 96;
    const int fw = std::max(150, (int)(g_L.card1.right - fx - 24 - 122));
    g_L.field1 = { fx, g_L.card1.top + 18, fx + fw, g_L.card1.top + 58 };
    g_L.field2 = { fx, g_L.card1.top + 72, fx + fw, g_L.card1.top + 112 };
    g_L.chkShow = { g_L.card1.right - 120, g_L.card1.top + 30, g_L.card1.right - 22, g_L.card1.top + 52 };

    // 卡片2：三个操作按钮 + 移入回收站选项
    const int px = 18, gap = 10;
    const int bw = (int)((g_L.card2.right - g_L.card2.left - 2 * px - 2 * gap) / 3);
    const int by = g_L.card2.top + 20, bh = 42;
    for (int i = 0; i < 3; ++i) {
        int x = g_L.card2.left + px + i * (bw + gap);
        g_L.btn[i] = { x, by, x + bw, by + bh };
    }
    g_L.chkRecycle = { g_L.card2.left + 22, g_L.card2.top + 76, g_L.card2.left + 22 + 420, g_L.card2.top + 100 };

    // 卡片3：取消按钮、进度条
    g_L.btnCancel = { g_L.card3.right - 94, g_L.card3.top + 16, g_L.card3.right - 20, g_L.card3.top + 46 };
    g_L.progress = { g_L.card3.left + 22, g_L.card3.top + 60, g_L.card3.right - 22, g_L.card3.top + 70 };
}

static void UpdateEditRects() {
    RECT rc = {}; GetClientRect(g_hwnd, &rc);
    BuildLayout(rc.right - rc.left, rc.bottom - rc.top);
    auto place = [](HWND e, const RECT& f) {
        if (!e) return;
        MoveWindow(e, f.left + 12, f.top + 8, std::max(40, (int)(f.right - f.left - 24)), 24, TRUE);
    };
    place(g_editPwd, g_L.field1);
    place(g_editConfirm, g_L.field2);
}

static std::wstring GetEditText(HWND e) {
    int n = GetWindowTextLengthW(e);
    if (n <= 0) return L"";
    std::wstring s((size_t)n, L'\0');
    GetWindowTextW(e, &s[0], n + 1);
    return s;
}

// 圆角 / 文本小工具
static void FillRoundRect(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, const Gdiplus::Color& c) {
    if (r < 0.5f) r = 0.5f;
    Gdiplus::GraphicsPath p;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    Gdiplus::SolidBrush b(c);
    g.FillPath(&b, &p);
}
static void StrokeRoundRect(Gdiplus::Graphics& g, float x, float y, float w, float h, float r, const Gdiplus::Color& c, float sw) {
    if (r < 0.5f) r = 0.5f;
    Gdiplus::GraphicsPath p;
    const float d = r * 2.0f;
    p.AddArc(x, y, d, d, 180, 90);
    p.AddArc(x + w - d, y, d, d, 270, 90);
    p.AddArc(x + w - d, y + h - d, d, d, 0, 90);
    p.AddArc(x, y + h - d, d, d, 90, 90);
    p.CloseFigure();
    Gdiplus::Pen pen(c, sw);
    g.DrawPath(&pen, &p);
}
struct TextOpt { HFONT font; COLORREF color; UINT flags; };
static void DrawTextIn(Gdiplus::Graphics& g, const std::wstring& s, const RECT& r, const TextOpt& o) {
    HDC hdc = g.GetHDC();
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, o.color);
    HGDIOBJ old = SelectObject(hdc, o.font);
    RECT rr = r;
    DrawTextW(hdc, s.c_str(), (int)s.size(), &rr, o.flags);
    SelectObject(hdc, old);
    g.ReleaseHDC(hdc);
}
static bool InRectPt(const RECT& r, int x, int y) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; }
static int HitTestUI(int x, int y) {
    if (g_busy) {
        return InRectPt(g_L.btnCancel, x, y) ? 5 : -1;
    }
    for (int i = 0; i < 3; ++i) if (InRectPt(g_L.btn[i], x, y)) return i;
    if (InRectPt(g_L.chkShow, x, y)) return 3;
    if (InRectPt(g_L.chkRecycle, x, y)) return 4;
    return -1;
}

static void PaintVault(HWND hwnd, HDC hdcTarget = nullptr) {
    RECT rc = {}; GetClientRect(hwnd, &rc);
    const int W = rc.right - rc.left, H = rc.bottom - rc.top;
    if (W <= 0 || H <= 0) return;
    BuildLayout(W, H);
    HDC hdcScreen = hdcTarget ? hdcTarget : GetDC(hwnd);
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HBITMAP bmp = CreateCompatibleBitmap(hdcScreen, W, H);
    HGDIOBJ oldBmp = SelectObject(hdcMem, bmp);
    {
        Gdiplus::Graphics g(hdcMem);
        g.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        g.SetTextRenderingHint(Gdiplus::TextRenderingHintClearTypeGridFit);
        // 背景
        Gdiplus::LinearGradientBrush bg(Gdiplus::Point(0, 0), Gdiplus::Point(0, H), Gdiplus::Color(255, 246, 248, 252), Gdiplus::Color(255, 239, 243, 250));
        g.FillRectangle(&bg, 0, 0, W, H);

        // 头部 logo：蓝色圆角方块 + 白色锁
        {
            const float x = (float)g_L.logo.left, y = (float)g_L.logo.top, s = 44.0f;
            FillRoundRect(g, x, y, s, s, 12.0f, Gdiplus::Color(0, 0, 0, 0));
            Gdiplus::SolidBrush lb(Gdiplus::Color(255, 47, 107, 255));
            Gdiplus::GraphicsPath lp;
            lp.AddArc(x, y, 24.0f, 24.0f, 180.0f, 90.0f);
            lp.AddArc(x + s - 24.0f, y, 24.0f, 24.0f, 270.0f, 90.0f);
            lp.AddArc(x + s - 24.0f, y + s - 24.0f, 24.0f, 24.0f, 0.0f, 90.0f);
            lp.AddArc(x, y + s - 24.0f, 24.0f, 24.0f, 90.0f, 90.0f);
            lp.CloseFigure();
            g.FillPath(&lb, &lp);
            Gdiplus::Pen sh(Gdiplus::Color(255, 255, 255, 255), 2.8f);
            g.DrawArc(&sh, x + 13.0f, y + 9.0f, 18.0f, 18.0f, 180.0f, 180.0f);
            Gdiplus::SolidBrush wb(Gdiplus::Color(255, 255, 255, 255));
            FillRoundRect(g, x + 10.0f, y + 20.0f, 24.0f, 17.0f, 4.0f, Gdiplus::Color(255, 255, 255, 255));
            Gdiplus::SolidBrush hole(Gdiplus::Color(255, 37, 99, 235));
            g.FillEllipse(&hole, x + 19.2f, y + 25.0f, 5.6f, 5.6f);
            g.FillRectangle(&hole, x + 21.0f, y + 28.5f, 2.0f, 5.0f);

            DrawTextIn(g, L"密码箱", { g_L.header.left + 56, g_L.header.top - 1, g_L.header.right, g_L.header.top + 29 },
                       { g_fTitle, RGB(15, 23, 42), DT_LEFT | DT_VCENTER | DT_SINGLELINE });
            DrawTextIn(g, L"给文件或文件夹加密，生成 .wmlock 密码箱文件；只有输入正确密码才能还原", 
                       { g_L.header.left + 56, g_L.header.top + 27, g_L.header.right, g_L.header.top + 49 },
                       { g_fSub, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });
        }

        auto card = [&](const RECT& r) {
            FillRoundRect(g, (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), 16.0f,
                          Gdiplus::Color(255, 255, 255, 255));
            StrokeRoundRect(g, (float)r.left + 0.5f, (float)r.top + 0.5f, (float)(r.right - r.left) - 1.0f,
                            (float)(r.bottom - r.top) - 1.0f, 16.0f, Gdiplus::Color(255, 224, 231, 241), 1.0f);
        };
        card(g_L.card1); card(g_L.card2); card(g_L.card3);

        // 卡片1：标签 + 输入框底 + 提示
        DrawTextIn(g, L"密码", { g_L.card1.left + 22, g_L.field1.top, g_L.card1.left + 92, g_L.field1.bottom },
                   { g_fLabel, RGB(30, 41, 59), DT_LEFT | DT_VCENTER | DT_SINGLELINE });
        DrawTextIn(g, L"确认密码", { g_L.card1.left + 22, g_L.field2.top, g_L.card1.left + 92, g_L.field2.bottom },
                   { g_fLabel, RGB(30, 41, 59), DT_LEFT | DT_VCENTER | DT_SINGLELINE });
        auto fieldBg = [&](const RECT& f, bool focused) {
            FillRoundRect(g, (float)f.left, (float)f.top, (float)(f.right - f.left), (float)(f.bottom - f.top), 9.0f,
                          Gdiplus::Color(255, 255, 255, 255));
            StrokeRoundRect(g, (float)f.left + (focused ? 1.0f : 0.75f), (float)f.top + (focused ? 1.0f : 0.75f),
                            (float)(f.right - f.left) - (focused ? 2.0f : 1.5f), (float)(f.bottom - f.top) - (focused ? 2.0f : 1.5f),
                            9.0f, focused ? Gdiplus::Color(255, 47, 107, 255) : Gdiplus::Color(255, 203, 213, 225), focused ? 1.8f : 1.2f);
        };
        // 焦点可能在子编辑框上；用 GetFocus 判断
        HWND fo = GetFocus();
        fieldBg(g_L.field1, fo == g_editPwd || g_focusEdit == 1);
        fieldBg(g_L.field2, fo == g_editConfirm || g_focusEdit == 2);
        // 显示密码复选框
        auto checkbox = [&](const RECT& hit, const std::wstring& label, bool checked, bool hot) {
            const int bx = hit.left, by = (hit.top + hit.bottom) / 2 - 9;
            FillRoundRect(g, (float)bx, (float)by, 18.0f, 18.0f, 5.0f,
                          checked ? Gdiplus::Color(255, 47, 107, 255) : Gdiplus::Color(255, hot ? 241 : 255, hot ? 245 : 255, 255));
            if (!checked)
                StrokeRoundRect(g, bx + 0.75f, by + 0.75f, 16.5f, 16.5f, 4.5f, Gdiplus::Color(255, 148, 163, 184), 1.4f);
            if (checked) {
                Gdiplus::Pen ck(Gdiplus::Color(255, 255, 255, 255), 2.2f);
                ck.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
                Gdiplus::PointF pts[3] = { { (float)bx + 4.0f, (float)by + 9.0f }, { (float)bx + 8.0f, (float)by + 13.0f }, { (float)bx + 14.5f, (float)by + 5.5f } };
                g.DrawLines(&ck, pts, 3);
            }
            DrawTextIn(g, label, { bx + 26, hit.top, hit.right, hit.bottom },
                       { g_fLabel, hot ? RGB(30, 64, 175) : RGB(51, 65, 85), DT_LEFT | DT_VCENTER | DT_SINGLELINE });
        };
        checkbox(g_L.chkShow, L"显示密码", g_showPwd, g_hover == 3);
        DrawTextIn(g, L"加密时需两次输入相同的密码（至少 4 位）；解密时只需填写上面的密码", 
                   { g_L.card1.left + 24, g_L.card1.top + 120, g_L.card1.right - 24, g_L.card1.bottom - 6 },
                   { g_fHint, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });

        // 卡片2：三个按钮
        static const wchar_t* btnText[3] = { L"加密文件", L"加密文件夹", L"解密文件" };
        for (int i = 0; i < 3; ++i) {
            const RECT& r = g_L.btn[i];
            const bool hov = (g_hover == i && !g_busy), down = (g_press == i && !g_busy);
            Gdiplus::Color c;
            if (g_busy) c = Gdiplus::Color(255, 203, 213, 225);
            else if (i < 2) c = down ? Gdiplus::Color(255, 29, 78, 216) : (hov ? Gdiplus::Color(255, 66, 126, 255) : Gdiplus::Color(255, 47, 107, 255));
            else c = down ? Gdiplus::Color(255, 4, 120, 87) : (hov ? Gdiplus::Color(255, 20, 168, 124) : Gdiplus::Color(255, 13, 148, 106));
            FillRoundRect(g, (float)r.left, (float)r.top, (float)(r.right - r.left), (float)(r.bottom - r.top), 10.0f, c);
            if (hov && !down) {
                StrokeRoundRect(g, (float)r.left + 1.0f, (float)r.top + 1.0f, (float)(r.right - r.left) - 2.0f,
                                (float)(r.bottom - r.top) - 2.0f, 10.0f, Gdiplus::Color(255, 255, 255, 70), 1.0f);
            }
            DrawTextIn(g, btnText[i], r, { g_fBtn, RGB(255, 255, 255), DT_CENTER | DT_VCENTER | DT_SINGLELINE });
        }
        checkbox(g_L.chkRecycle, L"加密成功后把原文件移入回收站（可还原）", g_recycle, g_hover == 4 && !g_busy);
        DrawTextIn(g, L"也可以把文件或文件夹直接拖进窗口；拖入 .wmlock 文件会按解密处理", 
                   { g_L.card2.left + 22, g_L.card2.top + 100, g_L.card2.right - 22, g_L.card2.bottom - 4 },
                   { g_fHint, RGB(100, 116, 139), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });

        // 卡片3：状态 / 进度
        if (g_busy) {
            std::wstring status;
            int pm = 0;
            { std::lock_guard<std::mutex> lk(g_mx); status = g_taskStatus; pm = g_progress; }
            int pct = std::max(0, std::min(100, pm / 10));
            DrawTextIn(g, status.empty() ? L"正在处理..." : status, 
                       { g_L.card3.left + 22, g_L.card3.top + 14, g_L.btnCancel.left - 12, g_L.card3.top + 46 },
                       { g_fLabel, RGB(30, 41, 59), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });
            // 百分比与取消按钮
            DrawTextIn(g, std::to_wstring(pct) + L"%", 
                       { g_L.btnCancel.left - 70, g_L.card3.top + 14, g_L.btnCancel.left - 12, g_L.card3.top + 46 },
                       { g_fHint, RGB(71, 85, 105), DT_RIGHT | DT_VCENTER | DT_SINGLELINE });
            const bool chot = (g_hover == 5), cdown = (g_press == 5);
            FillRoundRect(g, (float)g_L.btnCancel.left, (float)g_L.btnCancel.top, (float)(g_L.btnCancel.right - g_L.btnCancel.left),
                          (float)(g_L.btnCancel.bottom - g_L.btnCancel.top), 8.0f,
                          chot ? Gdiplus::Color(255, 254, 226, 226) : Gdiplus::Color(255, 248, 250, 252));
            StrokeRoundRect(g, g_L.btnCancel.left + 0.75f, g_L.btnCancel.top + 0.75f,
                            (float)(g_L.btnCancel.right - g_L.btnCancel.left) - 1.5f, (float)(g_L.btnCancel.bottom - g_L.btnCancel.top) - 1.5f,
                            8.0f, chot ? Gdiplus::Color(255, 239, 68, 68) : Gdiplus::Color(255, 203, 213, 225), 1.2f);
            DrawTextIn(g, L"取消", g_L.btnCancel, { g_fHint, chot ? RGB(185, 28, 28) : RGB(71, 85, 105), DT_CENTER | DT_VCENTER | DT_SINGLELINE });
            // 进度条
            RECT pb = g_L.progress;
            const float barH = 10.0f;
            FillRoundRect(g, (float)pb.left, (float)pb.top, (float)(pb.right - pb.left), barH, 5.0f, Gdiplus::Color(255, 226, 232, 240));
            const float fullW = (float)(pb.right - pb.left);
            const float fillW = std::max(0.0f, fullW * (float)pct / 100.0f);
            if (fillW > 1.0f) {
                Gdiplus::LinearGradientBrush gb(Gdiplus::Point(pb.left, pb.top), Gdiplus::Point(pb.right, pb.top),
                                                Gdiplus::Color(255, 59, 130, 246), Gdiplus::Color(255, 16, 185, 129));
                Gdiplus::GraphicsPath gp;
                const float r = 5.0f, d = r * 2;
                gp.AddArc((float)pb.left, (float)pb.top, d, d, 180, 90);
                gp.AddArc((float)pb.left + std::max(d, fillW) - d, (float)pb.top, d, d, 270, 90);
                gp.AddArc((float)pb.left + std::max(d, fillW) - d, (float)pb.top + barH - d, d, d, 0, 90);
                gp.AddArc((float)pb.left, (float)pb.top + barH - d, d, d, 90, 90);
                gp.CloseFigure();
                g.FillPath(&gb, &gp);
            }
            DrawTextIn(g, L"处理期间请不要关闭窗口；大文件需要一些时间，可随时取消", 
                       { g_L.card3.left + 22, g_L.progress.bottom + 8, g_L.card3.right - 22, g_L.card3.bottom - 4 },
                       { g_fHint, RGB(148, 163, 184), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });
        } else {
            // 状态图标：成功绿勾 / 失败红感叹 / 待机蓝盾
            const float cy = (float)g_L.card3.top + 28.0f;
            const float ix = (float)g_L.card3.left + 34.0f;
            if (!g_lastMsg.empty()) {
                const Gdiplus::Color cc = g_lastWasCancel ? Gdiplus::Color(255, 100, 116, 139)
                                           : (g_lastOk ? Gdiplus::Color(255, 13, 148, 106) : Gdiplus::Color(255, 220, 38, 38));
                Gdiplus::SolidBrush ib(cc);
                g.FillEllipse(&ib, ix - 11.0f, cy - 11.0f, 22.0f, 22.0f);
                Gdiplus::Pen p(Gdiplus::Color(255, 255, 255, 255), 2.4f);
                p.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
                if (!g_lastWasCancel && g_lastOk) {
                    Gdiplus::PointF pts[3] = { { ix - 5.0f, cy + 0.0f }, { ix - 1.5f, cy + 3.8f }, { ix + 5.5f, cy - 3.6f } };
                    g.DrawLines(&p, pts, 3);
                } else {
                    g.DrawLine(&p, ix, cy - 5.0f, ix, cy + 1.5f);
                    Gdiplus::SolidBrush db(Gdiplus::Color(255, 255, 255, 255));
                    g.FillEllipse(&db, ix - 1.5f, cy + 4.0f, 3.0f, 3.0f);
                }
                DrawTextIn(g, g_lastMsg, { g_L.card3.left + 56, g_L.card3.top + 10, g_L.card3.right - 20, g_L.card3.bottom - 8 },
                           { g_fLabel, g_lastOk ? RGB(15, 118, 110) : RGB(185, 28, 28), DT_LEFT | DT_TOP | DT_WORDBREAK | DT_END_ELLIPSIS });
            } else {
                Gdiplus::SolidBrush ib(Gdiplus::Color(255, 219, 234, 254));
                g.FillEllipse(&ib, ix - 12.0f, cy - 12.0f, 24.0f, 24.0f);
                Gdiplus::Pen p(Gdiplus::Color(255, 37, 99, 235), 2.0f);
                Gdiplus::PointF pts[3] = { { ix - 5.5f, cy + 1.0f }, { ix - 1.8f, cy + 4.6f }, { ix + 5.5f, cy - 3.6f } };
                p.SetLineCap(Gdiplus::LineCapRound, Gdiplus::LineCapRound, Gdiplus::DashCapRound);
                g.DrawLines(&p, pts, 3);
                DrawTextIn(g, L"等待操作：点击上方「加密文件 / 加密文件夹」或「解密文件」", 
                           { g_L.card3.left + 56, g_L.card3.top + 10, g_L.card3.right - 20, g_L.card3.top + 46 },
                           { g_fLabel, RGB(51, 65, 85), DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS });
                DrawTextIn(g, L"加密算法：AES-256-CBC + HMAC-SHA256 完整性校验；密钥通过 PBKDF2（20 万次）从密码派生，密码不会保存到任何文件。", 
                           { g_L.card3.left + 56, g_L.card3.top + 48, g_L.card3.right - 20, g_L.card3.bottom - 6 },
                           { g_fHint, RGB(148, 163, 184), DT_LEFT | DT_TOP | DT_WORDBREAK });
            }
        }
    }
    BitBlt(hdcScreen, 0, 0, W, H, hdcMem, 0, 0, SRCCOPY);
    SelectObject(hdcMem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(hdcMem);
    if (!hdcTarget) ReleaseDC(hwnd, hdcScreen);
}

static void SetInlineResult(const std::wstring& msg, bool ok, bool canceled = false) {
    g_lastMsg = msg; g_lastOk = ok; g_lastWasCancel = canceled;
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void CancelTask() {
    if (!g_busy) return;
    g_cancel = true;
    { std::lock_guard<std::mutex> lk(g_mx); g_taskStatus = L"正在取消..."; }
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void WorkerProc() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    OpResult res;
    Reporter rep;
    rep.fn = [](int pm, const std::wstring& s) {
        { std::lock_guard<std::mutex> lk(g_mx); g_progress = pm; g_taskStatus = s; }
        if (g_hwnd) PostMessageW(g_hwnd, WM_VAULT_UPDATE, 0, 0);
    };
    try {
        if (g_taskType == 0) {
            const std::wstring out = g_taskPath + kVaultExt;
            res = DoEncrypt(g_taskPath, false, out, g_taskPwd, g_taskRecycle, g_cancel, rep);
        } else if (g_taskType == 1) {
            const std::wstring out = g_taskPath + kVaultExt;
            res = DoEncrypt(g_taskPath, true, out, g_taskPwd, g_taskRecycle, g_cancel, rep);
        } else {
            res = DoDecrypt(g_taskPath, g_taskPwd, g_cancel, rep);
        }
    } catch (...) {
        res.ok = false; res.canceled = false; res.message = L"操作过程中发生异常，已中止。";
    }
    if (g_cancel) { res.ok = false; res.canceled = true; if (res.message.empty()) res.message = L"已取消操作，未生成文件。"; }
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = true; g_taskOk = res.ok; g_taskCanceled = res.canceled; g_taskMsg = res.message;
        g_taskStatus = res.canceled ? L"已取消" : (res.ok ? L"完成" : L"失败");
        g_progress = res.ok ? 1000 : 0;
    }
    if (g_hwnd) PostMessageW(g_hwnd, WM_VAULT_UPDATE, 0, 0);
    CoUninitialize();
}

static bool StartTask(int type, const std::wstring& path) {
    if (g_busy) return false;
    const std::wstring pwd = GetEditText(g_editPwd);
    const std::wstring cfm = GetEditText(g_editConfirm);
    if (type == 2) {
        if (pwd.empty()) { SetInlineResult(L"请先输入密码，再选择要解密的 .wmlock 文件。", false); SetFocus(g_editPwd); return false; }
    } else {
        if (pwd.size() < 4) { SetInlineResult(L"密码太短：请至少输入 4 位密码。", false); SetFocus(g_editPwd); return false; }
        if (pwd != cfm) { SetInlineResult(L"两次输入的密码不一致，请重新确认密码。", false); SetFocus(g_editConfirm); return false; }
    }
    if (!PathExistsW(path)) { SetInlineResult(L"目标不存在或无法访问：\n" + path, false); return false; }
    if (type != 2 && EndsWithI(path, kVaultExt)) { SetInlineResult(L"这个文件已经是密码箱文件（.wmlock），请用「解密文件」还原。", false); return false; }
    const std::wstring out = path + kVaultExt;
    if (type != 2 && PathExistsW(out)) {
        std::wstring q = L"目标位置已存在：\n" + out + L"\n\n是否覆盖它？";
        if (MessageBoxW(g_hwnd, q.c_str(), L"密码箱", MB_YESNO | MB_ICONQUESTION) != IDYES) return false;
    }
    if (g_worker.joinable()) g_worker.join();
    g_busy = true; g_cancel = false;
    g_taskType = type; g_taskPath = path; g_taskPwd = pwd; g_taskRecycle = g_recycle;
    {
        std::lock_guard<std::mutex> lk(g_mx);
        g_taskDone = false; g_taskOk = false; g_taskCanceled = false; g_taskMsg.clear();
        g_taskStatus = L"正在准备..."; g_progress = 0;
    }
    g_lastMsg.clear(); g_lastOk = false; g_lastWasCancel = false;
    EnableWindow(g_editPwd, FALSE); EnableWindow(g_editConfirm, FALSE);
    if (g_hwnd) SetFocus(g_hwnd);
    if (g_hwnd) InvalidateRect(g_hwnd, nullptr, FALSE);
    g_worker = std::thread(WorkerProc);
    return true;
}

// 文件 / 文件夹选择对话框
static bool PickFile(HWND owner, bool vaultFilter, std::wstring& out) {
    wchar_t buf[MAX_PATH * 2] = {};
    OPENFILENAMEW ofn = {};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = owner;
    ofn.lpstrFilter = vaultFilter ? L"密码箱文件 (*.wmlock)\0*.wmlock\0所有文件 (*.*)\0*.*\0\0"
                                  : L"所有文件 (*.*)\0*.*\0\0";
    ofn.nFilterIndex = 1;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH * 2;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_HIDEREADONLY;
    ofn.lpstrTitle = vaultFilter ? L"选择要解密的密码箱文件" : L"选择要加密的文件";
    if (!GetOpenFileNameW(&ofn)) return false;
    out = buf;
    return true;
}
static int CALLBACK BrowseCB(HWND hwnd, UINT msg, LPARAM, LPARAM) {
    if (msg == BFFM_INITIALIZED) SetWindowTextW(hwnd, L"选择要加密的文件夹");
    return 0;
}
static bool PickFolder(HWND owner, std::wstring& out) {
    BROWSEINFOW bi = {};
    bi.hwndOwner = owner;
    bi.lpfn = BrowseCB;
    bi.lpszTitle = L"选择要加密的文件夹";
    bi.ulFlags = BIF_NEWDIALOGSTYLE | BIF_RETURNONLYFSDIRS;
    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW(&bi);
    if (!pidl) return false;
    wchar_t buf[MAX_PATH * 2] = {};
    const bool ok = SHGetPathFromIDListW(pidl, buf) != FALSE;
    CoTaskMemFree(pidl);
    if (!ok) return false;
    out = buf;
    return true;
}

static void DoAction(int id) {
    if (g_busy) {
        if (id == 5) CancelTask();
        return;
    }
    if (id == 3) {
        g_showPwd = !g_showPwd;
        const WPARAM ch = g_showPwd ? 0 : (WPARAM)L'●';
        SendMessageW(g_editPwd, EM_SETPASSWORDCHAR, ch, 0);
        SendMessageW(g_editConfirm, EM_SETPASSWORDCHAR, ch, 0);
        InvalidateRect(g_editPwd, nullptr, TRUE);
        InvalidateRect(g_editConfirm, nullptr, TRUE);
        InvalidateRect(g_hwnd, nullptr, FALSE);
        return;
    }
    if (id == 4) { g_recycle = !g_recycle; InvalidateRect(g_hwnd, nullptr, FALSE); return; }
    if (id == 0 || id == 1) {
        const std::wstring pwd = GetEditText(g_editPwd), cfm = GetEditText(g_editConfirm);
        if (pwd.size() < 4) { SetInlineResult(L"密码太短：请至少输入 4 位密码。", false); SetFocus(g_editPwd); return; }
        if (pwd != cfm) { SetInlineResult(L"两次输入的密码不一致，请重新确认密码。", false); SetFocus(g_editConfirm); return; }
        if (id == 0) {
            std::wstring path;
            if (PickFile(g_hwnd, false, path)) StartTask(0, path);
        } else {
            std::wstring path;
            if (PickFolder(g_hwnd, path)) StartTask(1, path);
        }
        return;
    }
    if (id == 2) {
        if (GetEditText(g_editPwd).empty()) { SetInlineResult(L"请先输入密码，再选择要解密的 .wmlock 文件。", false); SetFocus(g_editPwd); return; }
        std::wstring path;
        if (PickFile(g_hwnd, true, path)) StartTask(2, path);
        return;
    }
}

static void HandleDrop(HDROP drop) {
    wchar_t path[MAX_PATH * 2] = {};
    const UINT n = DragQueryFileW(drop, 0, path, MAX_PATH * 2);
    DragFinish(drop);
    if (n == 0) return;
    const std::wstring p = path;
    if (g_busy) { SetInlineResult(L"当前正在处理，请等待完成或先取消。", false); return; }
    if (EndsWithI(p, kVaultExt)) {
        if (GetEditText(g_editPwd).empty()) { SetInlineResult(L"请先输入密码，再把 .wmlock 文件拖进来解密。", false); SetFocus(g_editPwd); return; }
        StartTask(2, p);
    } else if (IsDirW(p)) {
        const std::wstring pwd = GetEditText(g_editPwd), cfm = GetEditText(g_editConfirm);
        if (pwd.size() < 4) { SetInlineResult(L"请先输入密码和确认密码（至少 4 位），再把文件夹拖进来加密。", false); SetFocus(g_editPwd); return; }
        if (pwd != cfm) { SetInlineResult(L"两次输入的密码不一致，请重新确认密码。", false); SetFocus(g_editConfirm); return; }
        StartTask(1, p);
    } else if (PathExistsW(p)) {
        const std::wstring pwd = GetEditText(g_editPwd), cfm = GetEditText(g_editConfirm);
        if (pwd.size() < 4) { SetInlineResult(L"请先输入密码和确认密码（至少 4 位），再把文件拖进来加密。", false); SetFocus(g_editPwd); return; }
        if (pwd != cfm) { SetInlineResult(L"两次输入的密码不一致，请重新确认密码。", false); SetFocus(g_editConfirm); return; }
        StartTask(0, p);
    }
}

static LRESULT CALLBACK VaultProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_CREATE: {
        g_hwnd = hwnd;
        EnsureFonts();
        g_editPwd = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP,
                                    0, 0, 100, 24, hwnd, (HMENU)(INT_PTR)1001, GetModuleHandleW(nullptr), nullptr);
        g_editConfirm = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | ES_PASSWORD | ES_AUTOHSCROLL | WS_TABSTOP,
                                        0, 0, 100, 24, hwnd, (HMENU)(INT_PTR)1002, GetModuleHandleW(nullptr), nullptr);
        SendMessageW(g_editPwd, WM_SETFONT, (WPARAM)g_fEdit, TRUE);
        SendMessageW(g_editConfirm, WM_SETFONT, (WPARAM)g_fEdit, TRUE);
        SendMessageW(g_editPwd, EM_SETPASSWORDCHAR, (WPARAM)L'●', 0);
        SendMessageW(g_editConfirm, EM_SETPASSWORDCHAR, (WPARAM)L'●', 0);
        SendMessageW(g_editPwd, EM_SETCUEBANNER, TRUE, (LPARAM)L"输入密码（至少 4 位）");
        SendMessageW(g_editConfirm, EM_SETCUEBANNER, TRUE, (LPARAM)L"再次输入密码确认");
        // 限制长度
        SendMessageW(g_editPwd, EM_SETLIMITTEXT, 256, 0);
        SendMessageW(g_editConfirm, EM_SETLIMITTEXT, 256, 0);
        DragAcceptFiles(hwnd, TRUE);
        UpdateEditRects();
        g_focusEdit = 0;
        return 0;
    }
    case WM_SIZE:
        UpdateEditRects();
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_PAINT: {
        PAINTSTRUCT ps = {};
        BeginPaint(hwnd, &ps);
        PaintVault(hwnd, ps.hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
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
            g_focusEdit = (code == EN_SETFOCUS) ? (id == 1001 ? 1 : 2) : (g_focusEdit == (id == 1001 ? 1 : 2) ? 0 : g_focusEdit);
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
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
        g_tracking = false; g_hover = -1; InvalidateRect(hwnd, nullptr, FALSE); return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT && g_hover >= 0) { SetCursor(LoadCursorW(nullptr, IDC_HAND)); return TRUE; }
        break;
    case WM_LBUTTONDOWN: {
        const int x = (short)LOWORD(lp), y = (short)HIWORD(lp);
        const int h = HitTestUI(x, y);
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
            if (h == pressed) DoAction(h);
        }
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (g_press >= 0) { g_press = -1; InvalidateRect(hwnd, nullptr, FALSE); }
        return 0;
    case WM_DROPFILES:
        HandleDrop((HDROP)wp);
        return 0;
    case WM_KEYDOWN:
        if (wp == VK_ESCAPE && g_busy) { CancelTask(); return 0; }
        break;
    case WM_VAULT_UPDATE: {
        bool done = false, ok = false, canceled = false;
        std::wstring msg;
        { std::lock_guard<std::mutex> lk(g_mx); done = g_taskDone; ok = g_taskOk; canceled = g_taskCanceled; msg = g_taskMsg; }
        if (done) {
            if (g_worker.joinable()) g_worker.join();
            g_busy = false;
            EnableWindow(g_editPwd, TRUE); EnableWindow(g_editConfirm, TRUE);
            g_lastMsg = msg; g_lastOk = ok; g_lastWasCancel = canceled;
            InvalidateRect(hwnd, nullptr, FALSE);
            if (canceled) {
                // 取消不弹窗，界面状态卡提示即可
            } else if (ok) {
                MessageBoxW(hwnd, msg.c_str(), L"密码箱 · 完成", MB_OK | MB_ICONINFORMATION);
            } else {
                MessageBoxW(hwnd, msg.c_str(), L"密码箱 · 失败", MB_OK | MB_ICONWARNING);
            }
            if (IsWindowVisible(hwnd)) SetFocus(g_editPwd);
        } else {
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;
    }
    case WM_DESTROY: {
        g_cancel = true;
        if (g_worker.joinable()) g_worker.join();
        DragAcceptFiles(hwnd, FALSE);
        g_hwnd = nullptr; g_editPwd = nullptr; g_editConfirm = nullptr;
        g_busy = false;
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
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = VaultProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hIcon = LoadIconW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = kVClass;
    RegisterClassExW(&wc);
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
    if (g_hwnd && IsWindow(g_hwnd)) {
        if (GetWindowLongPtrW(g_hwnd, GWL_STYLE) & WS_POPUP) RestoreToStandalone();
        ShowWindow(g_hwnd, SW_SHOW);
        SetForegroundWindow(g_hwnd);
        return;
    }
    g_embeddedMode = false;
    g_rgnW = g_rgnH = 0;
    HWND hw = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_ACCEPTFILES, kVClass, L"3A动态桌面 · 密码箱",
                              WS_OVERLAPPEDWINDOW | WS_VISIBLE | WS_CLIPCHILDREN,
                              CW_USEDEFAULT, CW_USEDEFAULT, 780, 620, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (hw) {
        RECT wa = {}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        const int x = wa.left + std::max(0, (int)(wa.right - wa.left - 780) / 2);
        const int y = wa.top + std::max(0, (int)(wa.bottom - wa.top - 620) / 2);
        SetWindowPos(hw, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        SetForegroundWindow(hw);
        SetFocus(g_editPwd);
    }
}

void ShowEmbedded(HWND owner, const RECT& screenRect) {
    EnsureClass();
    EnsureFonts();
    const int w = std::max(240, (int)(screenRect.right - screenRect.left));
    const int h = std::max(160, (int)(screenRect.bottom - screenRect.top));
    if (!g_hwnd || !IsWindow(g_hwnd)) {
        g_embeddedMode = true;
        g_rgnW = g_rgnH = 0;
        HWND hw = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_ACCEPTFILES, kVClass, L"密码箱",
                                  WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN,
                                  screenRect.left, screenRect.top, w, h, owner, nullptr, GetModuleHandleW(nullptr), nullptr);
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
    if (g_hwnd && IsWindow(g_hwnd) && IsWindowVisible(g_hwnd) && (GetWindowLongPtrW(g_hwnd, GWL_STYLE) & WS_POPUP))
        ShowWindow(g_hwnd, SW_HIDE);
}

int RunStandalone() {
    Open(nullptr);
    MSG msg = {};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

} // namespace vault