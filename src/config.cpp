#include "config.h"

#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>

volatile int g_uiLang = 0;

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

// 配置统一放 %LOCALAPPDATA%\3A Wall Motion\config（与 exe 位置解耦，升级版本 / 换目录运行都不丢设置）
std::wstring UserCfgFile(const wchar_t* name)
{
    wchar_t appdata[MAX_PATH] = {};
    std::wstring dir;
    if (SUCCEEDED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, appdata)))
        dir = std::wstring(appdata) + L"\\3A Wall Motion\\config";
    else
        dir = ExeDir();
    std::wstring cur;
    for (size_t i = 0; i < dir.size(); ++i) {
        cur.push_back(dir[i]);
        if (dir[i] == L'\\' && cur.size() > 3) CreateDirectoryW(cur.c_str(), nullptr);
    }
    CreateDirectoryW(dir.c_str(), nullptr);
    std::wstring dst = JoinPath(dir, name);
    // 首次运行：把旧版留在 exe 同目录的配置迁过来（之后一律以用户配置目录为准）
    if (GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::wstring src = JoinPath(ExeDir(), name);
        DWORD a = GetFileAttributesW(src.c_str());
        if (a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY))
            CopyFileW(src.c_str(), dst.c_str(), FALSE);
    }
    return dst;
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

    char line[2048];
    bool sawRdi = false;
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
        else if (!strcmp(key, "interactive")) c.interactive = val;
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
        else if (!strcmp(key, "native_desktop")) c.nativeDesk = atoi(val) != 0;
        else if (!strcmp(key, "rdi_overlay")) { c.rdiOverlay = atoi(val) != 0; sawRdi = true; }
        else if (!strcmp(key, "logo_text"))   c.logoText  = val;
        else if (!strcmp(key, "logo_image"))  c.logoImage = val;
        else if (!strcmp(key, "logo_pos"))    { int v = atoi(val); c.logoPos = (v >= 0 && v <= 8) ? v : 8; }
        else if (!strcmp(key, "logo_size"))   { int v = atoi(val); c.logoSize = (v >= 50 && v <= 200) ? v : 100; }
        else if (!strcmp(key, "logo_x"))      { float v = (float)atof(val); c.logoX = (v >= 0.0f && v <= 1.0f) ? v : -1.0f; }
        else if (!strcmp(key, "logo_y"))      { float v = (float)atof(val); c.logoY = (v >= 0.0f && v <= 1.0f) ? v : -1.0f; }
        else if (!strcmp(key, "shot_dir"))    c.shotDir = val;
        else if (!strcmp(key, "feat_wallpaper")) c.featWallpaper = atoi(val) != 0;
        else if (!strcmp(key, "feat_transfer"))  c.featTransfer  = atoi(val) != 0;
        else if (!strcmp(key, "feat_tidy"))      c.featTidy      = atoi(val) != 0;
        else if (!strcmp(key, "feat_pet"))       c.featPet       = atoi(val) != 0;
        else if (!strcmp(key, "feat_widgets"))   c.featWidgets   = atoi(val) != 0;
        else if (!strcmp(key, "feat_nav"))       c.featNav       = atoi(val) != 0;
        else if (!strcmp(key, "widgets_mask"))   c.widgetsMask   = atoi(val) & 0x1F;
        else if (!strcmp(key, "lang"))           c.lang          = atoi(val) == 1 ? 1 : 0;
    }
    fclose(f);
    if (!sawRdi) {
        // 旧版本默认 native_desktop=1：升级到 RDI 自绘桌面（图标排列 / 缩略图 / 加载速度对齐参考工程）
        c.nativeDesk = false;
        c.rdiOverlay = true;
    }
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
    if (!c.interactive.empty()) fprintf(f, "interactive=%s\n", c.interactive.c_str());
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
    fprintf(f, "native_desktop=%d\n", c.nativeDesk ? 1 : 0);
    fprintf(f, "rdi_overlay=%d\n", c.rdiOverlay ? 1 : 0);
    if (!c.logoText.empty()) fprintf(f, "logo_text=%s\n", c.logoText.c_str());
    if (!c.logoImage.empty()) fprintf(f, "logo_image=%s\n", c.logoImage.c_str());
    fprintf(f, "logo_pos=%d\n", c.logoPos);
    fprintf(f, "logo_size=%d\n", c.logoSize);
    if (c.logoX >= 0.0f && c.logoY >= 0.0f)
        fprintf(f, "logo_x=%.4f\nlogo_y=%.4f\n", c.logoX, c.logoY);
    if (!c.shotDir.empty()) fprintf(f, "shot_dir=%s\n", c.shotDir.c_str());
    fprintf(f, "feat_wallpaper=%d\n", c.featWallpaper ? 1 : 0);
    fprintf(f, "feat_transfer=%d\n",  c.featTransfer ? 1 : 0);
    fprintf(f, "feat_tidy=%d\n",      c.featTidy ? 1 : 0);
    fprintf(f, "feat_pet=%d\n",       c.featPet ? 1 : 0);
    fprintf(f, "feat_widgets=%d\n",   c.featWidgets ? 1 : 0);
    fprintf(f, "feat_nav=%d\n",       c.featNav ? 1 : 0);
    fprintf(f, "widgets_mask=%d\n",   c.widgetsMask);
    fprintf(f, "lang=%d\n",         c.lang == 1 ? 1 : 0);
    fclose(f);
}
