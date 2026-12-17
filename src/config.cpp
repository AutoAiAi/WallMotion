#include "config.h"

#include <windows.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

std::wstring ExeDir()
{
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH * 2);
    std::wstring p(buf, n);
    size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) return L".";
    return p.substr(0, pos);
}

std::wstring JoinPath(const std::wstring& dir, const std::wstring& name)
{
    if (dir.empty()) return name;
    wchar_t last = dir[dir.size() - 1];
    if (last == L'\\' || last == L'/') return dir + name;
    return dir + L"\\" + name;
}

std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return std::wstring();
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    if (n <= 0) return std::wstring();
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

std::string WideToUtf8(const std::wstring& s)
{
    if (s.empty()) return std::string();
    const int n = WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return std::string();
    std::string out((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.c_str(), (int)s.size(), &out[0], n, nullptr, nullptr);
    return out;
}

bool LoadConfig(const std::wstring& path, Config& c)
{
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;

    char line[512];
    while (fgets(line, sizeof(line), f)) {
        char* p = line;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p == '#' || *p == ';' || *p == '\0' || *p == '\r' || *p == '\n') continue;

        char* eq = strchr(p, '=');
        if (!eq) continue;
        *eq = '\0';
        char* key = p;
        char* val = eq + 1;
        // 去掉首尾空白
        char* e = key + strlen(key);
        while (e > key && (e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';
        while (*val == ' ' || *val == '\t') ++val;
        e = val + strlen(val);
        while (e > val && (e[-1] == '\r' || e[-1] == '\n' || e[-1] == ' ' || e[-1] == '\t')) *--e = '\0';

        if (!strcmp(key, "scene"))            c.scene    = atoi(val);
        else if (!strcmp(key, "video"))       c.video    = val;
        else if (!strcmp(key, "image"))       c.image    = val;
        else if (!strcmp(key, "auto_photo"))  c.autoPhoto = val;
        else if (!strcmp(key, "palette"))     c.palette  = atoi(val);
        else if (!strcmp(key, "density"))     c.density  = (float)atof(val);
        else if (!strcmp(key, "fade"))        c.fade     = (float)atof(val);
        else if (!strcmp(key, "flow"))        c.flow     = (float)atof(val);
        else if (!strcmp(key, "pull"))        c.pull     = (float)atof(val);
        else if (!strcmp(key, "show_hud"))    c.showHud  = atoi(val) != 0;
        else if (!strcmp(key, "auto_quality"))c.autoQuality = atoi(val) != 0;
        else if (!strcmp(key, "auto_wallpaper"))c.autoWallpaper = atoi(val) != 0;
        else if (!strcmp(key, "fps"))         { int v = atoi(val); c.fps = (v >= 15 && v <= 165) ? v : 30; }
        else if (!strcmp(key, "bg_scale"))    { int v = atoi(val); c.bgScale = (v >= 1 && v <= 4) ? v : 2; }
    }
    fclose(f);
    return true;
}

void SaveConfig(const std::wstring& path, const Config& c)
{
    FILE* f = _wfopen(path.c_str(), L"wb");
    if (!f) return;
    fprintf(f, "# 3A动态桌面（WALLMOTION） · 配置\n");
    fprintf(f, "scene=%d\n",   c.scene);
    if (!c.video.empty()) fprintf(f, "video=%s\n", c.video.c_str());
    if (!c.image.empty()) fprintf(f, "image=%s\n", c.image.c_str());
    if (!c.autoPhoto.empty()) fprintf(f, "auto_photo=%s\n", c.autoPhoto.c_str());
    fprintf(f, "palette=%d\n", c.palette);
    fprintf(f, "density=%.3f\n", c.density);
    fprintf(f, "fade=%.4f\n",  c.fade);
    fprintf(f, "flow=%.3f\n",  c.flow);
    fprintf(f, "pull=%.3f\n",  c.pull);
    fprintf(f, "show_hud=%d\n", c.showHud ? 1 : 0);
    fprintf(f, "auto_quality=%d\n", c.autoQuality ? 1 : 0);
    fprintf(f, "auto_wallpaper=%d\n", c.autoWallpaper ? 1 : 0);
    fprintf(f, "fps=%d\n", c.fps);
    fprintf(f, "bg_scale=%d\n", c.bgScale);
    fclose(f);
}