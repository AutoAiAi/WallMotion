#include "renderer.h"
#include "shaders.h"

#include <cstdio>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <wincodec.h>

static const int kInstCapacity = 120000;
static const int kPropCapacity = 8000;

// ---------------------------------------------------------------- 着色器缓存
// D3DCompile 每次启动都要把 10+ 个 HLSL 重新编译一遍，每个 30~60ms，
// 合计 500ms 左右，直接表现为「启动后半天没反应」。
// 这里把编译结果按 源码+入口+目标 的哈希缓存到 exe 同目录 shader_cache\*.cso，
// 第二次启动直接读二进制，把 d3d 初始化从 ~500ms 压到几十毫秒。
static const char kShaderCacheTag[] = "dw-shader-v1";

static uint64_t Fnv1a(const void* data, size_t n, uint64_t h = 1469598103934665603ull)
{
    const unsigned char* p = (const unsigned char*)data;
    for (size_t i = 0; i < n; ++i) { h ^= (uint64_t)p[i]; h *= 1099511628211ull; }
    return h;
}

static const std::wstring& ShaderCacheDir()
{
    static std::wstring dir;
    if (!dir.empty()) return dir;
    wchar_t path[MAX_PATH] = {};
    if (!GetModuleFileNameW(nullptr, path, MAX_PATH)) { dir = L"shader_cache"; return dir; }
    if (wchar_t* slash = wcsrchr(path, L'\\')) *slash = 0;
    dir = path;
    dir += L"\\shader_cache";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

// 读缓存：命中返回 blob，未命中返回 nullptr。
static ID3DBlob* LoadCachedBlob(const std::wstring& file)
{
    HANDLE f = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return nullptr;

    LARGE_INTEGER sz = {};
    ID3DBlob* blob = nullptr;
    if (GetFileSizeEx(f, &sz) && sz.QuadPart > 0 && sz.QuadPart < (16 << 20) &&
        SUCCEEDED(D3DCreateBlob((SIZE_T)sz.QuadPart, &blob))) {
        DWORD read = 0;
        if (ReadFile(f, blob->GetBufferPointer(), (DWORD)sz.QuadPart, &read, nullptr) &&
            read == (DWORD)sz.QuadPart) {
            CloseHandle(f);
            return blob;                      // 命中
        }
        blob->Release();
    }
    CloseHandle(f);
    return nullptr;
}

// 写缓存：先写 .tmp 再原子改名，避免半截文件被下次启动读到。
static void SaveCachedBlob(const std::wstring& file, ID3DBlob* blob)
{
    std::wstring tmp = file + L".tmp";
    HANDLE f = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    BOOL ok = WriteFile(f, blob->GetBufferPointer(), (DWORD)blob->GetBufferSize(), &written, nullptr);
    CloseHandle(f);
    if (!ok || written != (DWORD)blob->GetBufferSize()) { DeleteFileW(tmp.c_str()); return; }
    MoveFileExW(tmp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING);
}

static ID3DBlob* Compile(const char* src, const char* entry, const char* target)
{
    // ---- 1) 先查缓存
    const size_t srcLen = strlen(src);
    uint64_t h = Fnv1a(kShaderCacheTag, sizeof(kShaderCacheTag) - 1);
    h = Fnv1a(src, srcLen, h);
    h = Fnv1a(entry, strlen(entry), h);
    h = Fnv1a(target, strlen(target), h);

    wchar_t name[64] = {};
    swprintf(name, 64, L"\\%016llx.cso", (unsigned long long)h);
    const std::wstring cacheFile = ShaderCacheDir() + name;
    if (ID3DBlob* cached = LoadCachedBlob(cacheFile)) return cached;

    // ---- 2) 未命中，真编译
    ID3DBlob* code = nullptr;
    ID3DBlob* err  = nullptr;
    UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    HRESULT hr = D3DCompile(src, srcLen, nullptr, nullptr, nullptr,
                            entry, target, flags, 0, &code, &err);
    if (FAILED(hr)) {
        char msg[2048] = {};
        if (err) {
            _snprintf(msg, sizeof(msg) - 1, "%s (entry=%s, %s)", (const char*)err->GetBufferPointer(), entry, target);
            err->Release();
        }
        fprintf(stderr, "[shader] %s\n", msg);
        OutputDebugStringA(msg);
        OutputDebugStringA("\n");
        return nullptr;
    }
    if (err) err->Release();
    if (code) SaveCachedBlob(cacheFile, code);   // 存缓存，下次启动直接读
    return code;
}

// 预编译着色器到缓存（构建后用 `DynamicWallpaper.exe --precompile-shaders` 调用一次，
// 这样用户第一次启动也不会经历 500ms 的编译等待）。
bool Renderer::PrecompileShaders()
{
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   levels, 3, D3D11_SDK_VERSION, &m_device, &got, &m_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                               levels, 3, D3D11_SDK_VERSION, &m_device, &got, &m_ctx);
    if (FAILED(hr)) return false;
    const bool ok = CreatePipelines();
    Shutdown();
    return ok;
}

bool Renderer::Init(HWND hwnd, int w, int h)
{
    m_hwnd = hwnd;
    if (!CreateDeviceAndSwap(hwnd, w, h)) return false;
    if (!CreatePipelines()) return false;
    if (!CreateSizedResources(w, h)) return false;
    m_ready = true;
    return true;
}

bool Renderer::CreateDeviceAndSwap(HWND hwnd, int w, int h)
{
    // 单独的 D3D 设备（交换链用 DirectComposition 路径创建，
    // 这样窗口即使被挂到 explorer 的 WorkerW 下也能被 DWM 正确合成）
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL got = D3D_FEATURE_LEVEL_10_0;

    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                   levels, 3, D3D11_SDK_VERSION,
                                   &m_device, &got, &m_ctx);
    if (FAILED(hr)) {
        // 退回 WARP，至少能跑起来（软件渲染会很慢）
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                               levels, 3, D3D11_SDK_VERSION,
                               &m_device, &got, &m_ctx);
        if (FAILED(hr)) return false;
    }

    return CreateCompositionSwap(hwnd, w, h);
}

// 用 CreateSwapChainForComposition + IDCompositionTarget 呈现。
// 普通 CreateSwapChainForHwnd 的窗口一旦被 SetParent 到别的进程，画面就不上屏了。
bool Renderer::CreateCompositionSwap(HWND hwnd, int w, int h)
{
    IDXGIDevice*  dxgiDev  = nullptr;
    IDXGIAdapter* adapter  = nullptr;
    IDXGIFactory2* factory = nullptr;

    if (FAILED(m_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) return false;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) { dxgiDev->Release(); return false; }
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory))) {
        adapter->Release(); dxgiDev->Release(); return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width            = (UINT)w;
    sd.Height           = (UINT)h;
    sd.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount      = 2;
    sd.Scaling          = DXGI_SCALING_STRETCH;
    sd.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode        = DXGI_ALPHA_MODE_IGNORE;

    IDXGISwapChain1* swap1 = nullptr;
    HRESULT hr = factory->CreateSwapChainForComposition(m_device, &sd, nullptr, &swap1);
    if (FAILED(hr)) {
        factory->Release(); adapter->Release(); dxgiDev->Release();
        return false;
    }
    m_swap = swap1;

    if (!m_dcomp) {
        if (FAILED(DCompositionCreateDevice(dxgiDev, __uuidof(IDCompositionDevice), (void**)&m_dcomp))) {
            m_swap->Release(); m_swap = nullptr;
            factory->Release(); adapter->Release(); dxgiDev->Release();
            return false;
        }
    }

    if (!m_visual && FAILED(m_dcomp->CreateVisual(&m_visual))) return false;

    if (m_target) { m_target->Release(); m_target = nullptr; }

    m_visual->SetContent(m_swap);
    if (FAILED(m_dcomp->CreateTargetForHwnd(hwnd, TRUE, &m_target))) return false;
    m_target->SetRoot(m_visual);
    m_dcomp->Commit();

    m_hwnd = hwnd;
    factory->Release(); adapter->Release(); dxgiDev->Release();
    return true;
}

// ---------------------------------------------------------------- 叠加层（Chrome 层）
// 和壁纸共用一台设备、共用同一套贴图，只是多一条预乘 alpha 的合成交换链。
// 这样 Dock / 菜单栏 / 搜索框可以画在"真桌面之上"，空白处真正透明，
// 点击再靠窗口的 WM_NCHITTEST 返回 HTTRANSPARENT 穿透给桌面。
bool Renderer::AttachOverlay(HWND hwnd, int w, int h)
{
    if (!m_device || !m_dcomp || !hwnd) return false;
    ReleaseOverlay();

    IDXGIDevice*  dxgiDev  = nullptr;
    IDXGIAdapter* adapter  = nullptr;
    IDXGIFactory2* factory = nullptr;
    if (FAILED(m_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) return false;
    if (FAILED(dxgiDev->GetAdapter(&adapter))) { dxgiDev->Release(); return false; }
    if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), (void**)&factory))) {
        adapter->Release(); dxgiDev->Release(); return false;
    }

    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width            = (UINT)(w > 0 ? w : 1);
    sd.Height           = (UINT)(h > 0 ? h : 1);
    sd.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage      = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount      = 2;
    sd.Scaling          = DXGI_SCALING_STRETCH;
    sd.SwapEffect       = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sd.AlphaMode        = DXGI_ALPHA_MODE_PREMULTIPLIED;

    HRESULT hr = factory->CreateSwapChainForComposition(m_device, &sd, nullptr, &m_ovSwap);
    factory->Release(); adapter->Release(); dxgiDev->Release();
    if (FAILED(hr) || !m_ovSwap) { m_ovSwap = nullptr; return false; }

    if (FAILED(m_dcomp->CreateVisual(&m_ovVisual)) || !m_ovVisual) { ReleaseOverlay(); return false; }
    m_ovVisual->SetContent(m_ovSwap);
    if (FAILED(m_dcomp->CreateTargetForHwnd(hwnd, TRUE, &m_ovTarget)) || !m_ovTarget) {
        ReleaseOverlay(); return false;
    }
    m_ovTarget->SetRoot(m_ovVisual);
    m_dcomp->Commit();

    ID3D11Texture2D* back = nullptr;
    if (FAILED(m_ovSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) {
        ReleaseOverlay(); return false;
    }
    hr = m_device->CreateRenderTargetView(back, nullptr, &m_ovRTV);
    back->Release();
    if (FAILED(hr)) { ReleaseOverlay(); return false; }

    m_ovHwnd = hwnd;
    return true;
}

void Renderer::ReleaseOverlay()
{
    if (m_inOverlay) { m_inOverlay = false; m_backRTV = m_savedRTV; m_savedRTV = nullptr; }
    if (m_ovRTV)    { m_ovRTV->Release();    m_ovRTV = nullptr; }
    if (m_ovTarget) { m_ovTarget->Release(); m_ovTarget = nullptr; }
    if (m_ovVisual) { m_ovVisual->Release(); m_ovVisual = nullptr; }
    if (m_ovSwap)   { m_ovSwap->Release();   m_ovSwap = nullptr; }
    m_ovHwnd = nullptr;
}

void Renderer::BeginOverlay()
{
    if (!m_ovRTV || !m_ctx) return;
    m_inOverlay = true;
    m_savedRTV  = m_backRTV;
    m_backRTV   = m_ovRTV;

    ID3D11RenderTargetView* rtv = m_ovRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);
    const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };   // 预乘 alpha：全透明
    m_ctx->ClearRenderTargetView(m_ovRTV, clear);
    m_clipOn = false;
}

bool Renderer::EndOverlay()
{
    if (!m_inOverlay) return true;
    m_inOverlay = false;

    HRESULT hr = m_ovSwap ? m_ovSwap->Present(0, 0) : E_FAIL;
    m_backRTV  = m_savedRTV;
    m_savedRTV = nullptr;
    if (m_backRTV) {
        ID3D11RenderTargetView* rtv = m_backRTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    }
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) return false;
    return SUCCEEDED(hr);
}

bool Renderer::CreatePipelines()
{
    ID3DBlob* vs = nullptr;
    ID3DBlob* ps = nullptr;

    // 全屏三角形 VS
    vs = Compile(kFullscreenVS, "VSMain", "vs_5_0");
    if (!vs) return false;
    m_device->CreateVertexShader(vs->GetBufferPointer(), vs->GetBufferSize(), nullptr, &m_fsVS);
    vs->Release();

    ps = Compile(kFadePS, "PSMain", "ps_5_0");
    if (!ps) return false;
    m_device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &m_fadePS);
    ps->Release();

    ps = Compile(kCompositePS, "PSMain", "ps_5_0");
    if (!ps) return false;
    m_device->CreatePixelShader(ps->GetBufferPointer(), ps->GetBufferSize(), nullptr, &m_compPS);
    ps->Release();

    // 粒子
    {
        ID3DBlob* pvs = Compile(kParticleVS, "VSMain", "vs_5_0");
        if (!pvs) return false;
        m_device->CreateVertexShader(pvs->GetBufferPointer(), pvs->GetBufferSize(), nullptr, &m_partVS);

        D3D11_INPUT_ELEMENT_DESC d[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "INSTANCE", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INSTANCE", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        m_device->CreateInputLayout(d, 3, pvs->GetBufferPointer(), pvs->GetBufferSize(), &m_partLayout);
        pvs->Release();

        ID3DBlob* pps = Compile(kParticlePS, "PSMain", "ps_5_0");
        if (!pps) return false;
        m_device->CreatePixelShader(pps->GetBufferPointer(), pps->GetBufferSize(), nullptr, &m_partPS);
        pps->Release();
    }

    // HUD
    {
        ID3DBlob* hvs = Compile(kHudVS, "VSMain", "vs_5_0");
        if (!hvs) return false;
        m_device->CreateVertexShader(hvs->GetBufferPointer(), hvs->GetBufferSize(), nullptr, &m_hudVS);

        D3D11_INPUT_ELEMENT_DESC d[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        };
        m_device->CreateInputLayout(d, 2, hvs->GetBufferPointer(), hvs->GetBufferSize(), &m_hudLayout);
        hvs->Release();

        ID3DBlob* hps = Compile(kHudPS, "PSMain", "ps_5_0");
        if (!hps) return false;
        m_device->CreatePixelShader(hps->GetBufferPointer(), hps->GetBufferSize(), nullptr, &m_hudPS);
        hps->Release();
    }

    // UI 圆角面板 / 阴影（与 HUD 共用四边形顶点布局）
    {
        ID3DBlob* uvs = Compile(kUIVS, "VSMain", "vs_5_0");
        if (!uvs) return false;
        m_device->CreateVertexShader(uvs->GetBufferPointer(), uvs->GetBufferSize(), nullptr, &m_uiVS);
        uvs->Release();

        ID3DBlob* ups = Compile(kUIPS, "PSMain", "ps_5_0");
        if (!ups) return false;
        m_device->CreatePixelShader(ups->GetBufferPointer(), ups->GetBufferSize(), nullptr, &m_uiPS);
        ups->Release();

        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.ByteWidth      = 112;   // 7 * float4
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_uiCB))) return false;
    }

    // 背景模糊（毛玻璃卡片）：全屏三角形 VS + 可分离高斯 PS
    {
        ID3DBlob* bps = Compile(kBlurPS, "PSMain", "ps_5_0");
        if (!bps) return false;
        m_device->CreatePixelShader(bps->GetBufferPointer(), bps->GetBufferSize(), nullptr, &m_blurPS);
        bps->Release();

        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.ByteWidth      = 32;    // 2 * float4
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_blurCB))) return false;
    }

    // 单位四边形（triangle strip），粒子用 xy，HUD 用 xy+uv
    {
        struct V { float x, y, u, v; };
        V verts[4] = {
            { -1.0f, -1.0f, 0.0f, 0.0f },
            {  1.0f, -1.0f, 1.0f, 0.0f },
            { -1.0f,  1.0f, 0.0f, 1.0f },
            {  1.0f,  1.0f, 1.0f, 1.0f },
        };
        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DEFAULT;
        bd.ByteWidth      = sizeof(verts);
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA init = {};
        init.pSysMem = verts;
        if (FAILED(m_device->CreateBuffer(&bd, &init, &m_quadVB))) return false;
    }

    // 实例缓冲（动态）
    {
        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.ByteWidth      = (UINT)kInstCapacity * 32;
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_instVB))) return false;
        m_instCapacity = kInstCapacity;
    }

    // 常量缓冲
    {
        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

        bd.ByteWidth = 16;  if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_frameCB))) return false;
        bd.ByteWidth = 48;  if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_compCB)))  return false;
        bd.ByteWidth = 32;  if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_hudCB)))   return false;
    }

    // 混合状态
    {
        D3D11_BLEND_DESC bd = {};
        bd.RenderTarget[0].BlendEnable           = TRUE;
        bd.RenderTarget[0].SrcBlend              = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].DestBlend             = D3D11_BLEND_BLEND_FACTOR;
        bd.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ZERO;
        bd.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_BLEND_FACTOR;
        bd.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_device->CreateBlendState(&bd, &m_fadeBlend))) return false;

        D3D11_BLEND_DESC ad = {};
        ad.RenderTarget[0].BlendEnable           = TRUE;
        ad.RenderTarget[0].SrcBlend              = D3D11_BLEND_ONE;
        ad.RenderTarget[0].DestBlend             = D3D11_BLEND_ONE;
        ad.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        ad.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        ad.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_ONE;
        ad.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        ad.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_device->CreateBlendState(&ad, &m_addBlend))) return false;

        D3D11_BLEND_DESC al = {};
        al.RenderTarget[0].BlendEnable           = TRUE;
        al.RenderTarget[0].SrcBlend              = D3D11_BLEND_SRC_ALPHA;
        al.RenderTarget[0].DestBlend             = D3D11_BLEND_INV_SRC_ALPHA;
        al.RenderTarget[0].BlendOp               = D3D11_BLEND_OP_ADD;
        al.RenderTarget[0].SrcBlendAlpha         = D3D11_BLEND_ONE;
        al.RenderTarget[0].DestBlendAlpha        = D3D11_BLEND_INV_SRC_ALPHA;
        al.RenderTarget[0].BlendOpAlpha          = D3D11_BLEND_OP_ADD;
        al.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (FAILED(m_device->CreateBlendState(&al, &m_alphaBlend))) return false;
    }

    // 光栅化（不裁剪、无深度）
    {
        D3D11_RASTERIZER_DESC rd = {};
        rd.FillMode = D3D11_FILL_SOLID;
        rd.CullMode = D3D11_CULL_NONE;
        rd.DepthClipEnable = TRUE;
        if (FAILED(m_device->CreateRasterizerState(&rd, &m_raster))) return false;
        rd.ScissorEnable = TRUE;
        if (FAILED(m_device->CreateRasterizerState(&rd, &m_rasterClip))) return false;
    }

    // 采样器
    {
        D3D11_SAMPLER_DESC s = {};
        s.Filter   = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        s.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        s.ComparisonFunc = D3D11_COMPARISON_NEVER;
        s.MaxLOD = D3D11_FLOAT32_MAX;
        if (FAILED(m_device->CreateSamplerState(&s, &m_sampler))) return false;
    }

    // ---- 海底世界管线
    {
        ID3DBlob* pps = Compile(kOceanBgPS, "PSMain", "ps_5_0");
        if (!pps) return false;
        m_device->CreatePixelShader(pps->GetBufferPointer(), pps->GetBufferSize(), nullptr, &m_oceanBgPS);
        pps->Release();

        ID3DBlob* nps = Compile(kNebulaBgPS, "PSMain", "ps_5_0");
        if (!nps) return false;
        m_device->CreatePixelShader(nps->GetBufferPointer(), nps->GetBufferSize(), nullptr, &m_nebulaBgPS);
        nps->Release();

        // 风格壁纸：极光雪原 / 樱色黄昏 / 赛博霓虹 / 萤火森林 / 星球日出 / 狼啸月
        {
            const char* srcs[6] = { kAuroraBgPS, kSakuraBgPS, kCyberBgPS, kForestBgPS, kSpaceSunriseBgPS, kWolfHowlBgPS };
            ID3D11PixelShader** outs[6] = { &m_auroraBgPS, &m_sakuraBgPS, &m_cyberBgPS, &m_forestBgPS, &m_spaceBgPS, &m_wolfBgPS };
            for (int i = 0; i < 6; ++i) {
                ID3DBlob* xps = Compile(srcs[i], "PSMain", "ps_5_0");
                if (!xps) return false;
                m_device->CreatePixelShader(xps->GetBufferPointer(), xps->GetBufferSize(), nullptr, outs[i]);
                xps->Release();
            }
        }

        ID3DBlob* ips = Compile(kBgImagePS, "PSMain", "ps_5_0");
        if (!ips) return false;
        m_device->CreatePixelShader(ips->GetBufferPointer(), ips->GetBufferSize(), nullptr, &m_bgImagePS);
        ips->Release();

        ID3DBlob* pvs = Compile(kPropVS, "VSMain", "vs_5_0");
        if (!pvs) return false;
        m_device->CreateVertexShader(pvs->GetBufferPointer(), pvs->GetBufferSize(), nullptr, &m_propVS);

        D3D11_INPUT_ELEMENT_DESC d[] = {
            { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT,       0, 0,  D3D11_INPUT_PER_VERTEX_DATA,   0 },
            { "INSTA",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 0,  D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INSTB",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 16, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
            { "INSTC",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 1, 32, D3D11_INPUT_PER_INSTANCE_DATA, 1 },
        };
        HRESULT hlay = m_device->CreateInputLayout(d, 4, pvs->GetBufferPointer(), pvs->GetBufferSize(), &m_propLayout);
        if (FAILED(hlay)) { pvs->Release(); return false; }
        pvs->Release();

        ID3DBlob* fpp = Compile(kPropPS, "PSMain", "ps_5_0");
        if (!fpp) return false;
        m_device->CreatePixelShader(fpp->GetBufferPointer(), fpp->GetBufferSize(), nullptr, &m_propPS);
        fpp->Release();

        D3D11_BUFFER_DESC bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.ByteWidth      = (UINT)kPropCapacity * 48;
        bd.BindFlags      = D3D11_BIND_VERTEX_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_propVB))) return false;

        bd = {};
        bd.Usage          = D3D11_USAGE_DYNAMIC;
        bd.ByteWidth      = 16;
        bd.BindFlags      = D3D11_BIND_CONSTANT_BUFFER;
        bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_propCB))) return false;
        bd.ByteWidth      = 32;   // Ocean 常量缓冲：gP(宽高/时间) + gM(鼠标/密度)
        if (FAILED(m_device->CreateBuffer(&bd, nullptr, &m_oceanCB))) return false;
    }

    // 1x1 纯色贴图（HUD 面板用）
    {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = 1; td.Height = 1; td.MipLevels = 1; td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        UINT32 white = 0xFFFFFFFFu;
        D3D11_SUBRESOURCE_DATA init = {};
        init.pSysMem = &white;
        init.SysMemPitch = 4;
        if (FAILED(m_device->CreateTexture2D(&td, &init, &m_solidTex))) return false;

        D3D11_SHADER_RESOURCE_VIEW_DESC sd = {};
        sd.Format = td.Format;
        sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
        sd.Texture2D.MipLevels = 1;
        if (FAILED(m_device->CreateShaderResourceView(m_solidTex, &sd, &m_solidSRV))) return false;
    }

    return true;
}

bool Renderer::CreateSizedResources(int w, int h)
{
    ReleaseSized();
    m_w = w > 0 ? w : 1;
    m_h = h > 0 ? h : 1;

    ID3D11Texture2D* back = nullptr;
    if (FAILED(m_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back))) return false;
    HRESULT hr = m_device->CreateRenderTargetView(back, nullptr, &m_backRTV);
    back->Release();
    if (FAILED(hr)) return false;

    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)m_w;
    td.Height           = (UINT)m_h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R16G16B16A16_FLOAT;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_accTex))) return false;
    if (FAILED(m_device->CreateRenderTargetView(m_accTex, nullptr, &m_accRTV))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_accTex, nullptr, &m_accSRV))) return false;

    // 场景缓存纹理（整屏壁纸）：静态壁纸渲染一次后，UI 帧只贴这张缓存
    {
        D3D11_TEXTURE2D_DESC cd = {};
        cd.Width            = (UINT)m_w;
        cd.Height           = (UINT)m_h;
        cd.MipLevels        = 1;
        cd.ArraySize        = 1;
        cd.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
        cd.SampleDesc.Count = 1;
        cd.Usage            = D3D11_USAGE_DEFAULT;
        cd.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_device->CreateTexture2D(&cd, nullptr, &m_sceneCache)) || !m_sceneCache) {
            m_sceneCache = nullptr;
            m_sceneCacheValid = false;
        } else if (FAILED(m_device->CreateShaderResourceView(m_sceneCache, nullptr, &m_sceneCacheSRV))) {
            m_sceneCache->Release(); m_sceneCache = nullptr;
            m_sceneCacheValid = false;
        }
    }
    m_sceneCacheValid = false;
    ++m_sceneGen;
    m_blurGen = 0xFFFFFFFFu;

    m_needClear = true;
    CreateBgTexture();
    return true;
}

// 程序化背景（星云 / 极光 / 赛博…）专用的离屏目标：
// 这些着色器每像素要算十几层噪声，是整条管线里最贵的一步。背景本身是柔和的大片云雾，
// 按 1/N 分辨率渲染再双线性放大，肉眼看不出差别，GPU 上的像素开销直接降到 1/N²。
bool Renderer::CreateBgTexture()
{
    ReleaseBgTexture();
    if (m_bgScale <= 1) return true;                  // 1 = 全分辨率，不需要离屏目标
    int bw = m_w / m_bgScale, bh = m_h / m_bgScale;
    if (bw < 2) bw = 2;
    if (bh < 2) bh = 2;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)bw;
    td.Height           = (UINT)bh;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_bgTex))) return false;
    if (FAILED(m_device->CreateRenderTargetView(m_bgTex, nullptr, &m_bgRTV))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_bgTex, nullptr, &m_bgSRV))) return false;
    m_bgW = bw;
    m_bgH = bh;
    return true;
}

void Renderer::ReleaseBgTexture()
{
    if (m_bgSRV) { m_bgSRV->Release(); m_bgSRV = nullptr; }
    if (m_bgRTV) { m_bgRTV->Release(); m_bgRTV = nullptr; }
    if (m_bgTex) { m_bgTex->Release(); m_bgTex = nullptr; }
    m_bgW = m_bgH = 0;
}

void Renderer::ReleaseBlurTargets()
{
    m_blurReady = false;
    if (m_blurBSRV) { m_blurBSRV->Release(); m_blurBSRV = nullptr; }
    if (m_blurBRTV) { m_blurBRTV->Release(); m_blurBRTV = nullptr; }
    if (m_blurB)    { m_blurB->Release();    m_blurB = nullptr; }
    if (m_blurASRV) { m_blurASRV->Release(); m_blurASRV = nullptr; }
    if (m_blurARTV) { m_blurARTV->Release(); m_blurARTV = nullptr; }
    if (m_blurA)    { m_blurA->Release();    m_blurA = nullptr; }
    if (m_bdCopySRV){ m_bdCopySRV->Release();m_bdCopySRV = nullptr; }
    if (m_bdCopy)   { m_bdCopy->Release();   m_bdCopy = nullptr; }
    m_blurW = m_blurH = 0;
}

bool Renderer::CreateBlurTargets(int w, int h)
{
    ReleaseBlurTargets();
    if (!m_device || w <= 0 || h <= 0) return false;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_R8G8B8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_DEFAULT;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_bdCopy))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_bdCopy, nullptr, &m_bdCopySRV))) return false;

    int bw = w / 2, bh = h / 2;
    if (bw < 4) bw = 4;
    if (bh < 4) bh = 4;
    td.Width     = (UINT)bw;
    td.Height    = (UINT)bh;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_blurA))) return false;
    if (FAILED(m_device->CreateRenderTargetView(m_blurA, nullptr, &m_blurARTV))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_blurA, nullptr, &m_blurASRV))) return false;
    if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_blurB))) return false;
    if (FAILED(m_device->CreateRenderTargetView(m_blurB, nullptr, &m_blurBRTV))) return false;
    if (FAILED(m_device->CreateShaderResourceView(m_blurB, nullptr, &m_blurBSRV))) return false;
    m_blurW = bw;
    m_blurH = bh;
    return true;
}

void Renderer::ReleaseSized()
{
    ReleaseBlurTargets();
    ReleaseBgTexture();
    if (m_sceneCacheSRV) { m_sceneCacheSRV->Release(); m_sceneCacheSRV = nullptr; }
    if (m_sceneCache)    { m_sceneCache->Release();    m_sceneCache = nullptr; }
    m_sceneCacheValid = false;
    ++m_sceneGen;
    m_blurGen = 0xFFFFFFFFu;
    if (m_accSRV) { m_accSRV->Release(); m_accSRV = nullptr; }
    if (m_accRTV) { m_accRTV->Release(); m_accRTV = nullptr; }
    if (m_accTex) { m_accTex->Release(); m_accTex = nullptr; }
    if (m_backRTV) { m_backRTV->Release(); m_backRTV = nullptr; }
}

bool Renderer::Resize(int w, int h)
{
    if (!m_device || !m_swap) return false;
    if (w <= 0 || h <= 0) return false;
    if (w == m_w && h == m_h && m_backRTV) return true;

    m_ctx->OMSetRenderTargets(0, nullptr, nullptr);
    ReleaseSized();

    HRESULT hr = m_swap->ResizeBuffers(2, (UINT)w, (UINT)h, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
    if (FAILED(hr)) return false;
    if (m_dcomp) m_dcomp->Commit();
    return CreateSizedResources(w, h);
}

bool Renderer::RecreateSwapChain(HWND hwnd, int w, int h)
{
    if (!m_device) return false;

    ReleaseSized();
    if (m_swap) { m_swap->Release(); m_swap = nullptr; }

    if (!CreateCompositionSwap(hwnd, w, h)) return false;
    return CreateSizedResources(w, h);
}

void Renderer::DrawFullscreen()
{
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->Draw(3, 0);
}

void Renderer::BeginAccum(float fade)
{
    if (!m_ready) return;

    ID3D11RenderTargetView* rtv = m_accRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);

    if (m_needClear) {
        float zero[4] = { 0, 0, 0, 0 };
        m_ctx->ClearRenderTargetView(m_accRTV, zero);
        m_needClear = false;
    }

    // 拖尾衰减：输出 = 旧图 * fade
    float f[4] = { fade, fade, fade, fade };
    m_ctx->OMSetBlendState(m_fadeBlend, f, 0xFFFFFFFF);
    m_ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    m_ctx->VSSetShader(m_fsVS, nullptr, 0);
    m_ctx->PSSetShader(m_fadePS, nullptr, 0);
    DrawFullscreen();
}

void Renderer::DrawParticles(const float* instances, int count)
{
    if (!m_ready || !instances || count <= 0) return;
    if (count > m_instCapacity) count = m_instCapacity;

    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (FAILED(m_ctx->Map(m_instVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, instances, (size_t)count * 32);
    m_ctx->Unmap(m_instVB, 0);

    float frame[4] = { (float)m_w, (float)m_h, 0.0f, 0.0f };
    D3D11_MAPPED_SUBRESOURCE cb = {};
    if (SUCCEEDED(m_ctx->Map(m_frameCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &cb))) {
        memcpy(cb.pData, frame, sizeof(frame));
        m_ctx->Unmap(m_frameCB, 0);
    }

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_partLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetVertexBuffers(1, 1, &m_instVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_partVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_frameCB);
    m_ctx->PSSetShader(m_partPS, nullptr, 0);
    m_ctx->OMSetBlendState(m_addBlend, nullptr, 0xFFFFFFFF);
    m_ctx->DrawInstanced(4, (UINT)count, 0, 0);
}

void Renderer::Composite(float time, float tr, float tg, float tb,
                         float exposure, float haze, float vignette)
{
    if (!m_ready) return;

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);

    struct CompCB { float p[4]; float tint[4]; float extra[4]; } cbData = {};
    cbData.p[0] = (float)m_w;
    cbData.p[1] = (float)m_h;
    cbData.p[2] = time;
    cbData.p[3] = exposure;
    cbData.tint[0] = tr; cbData.tint[1] = tg; cbData.tint[2] = tb; cbData.tint[3] = 1.0f;
    cbData.extra[0] = haze;
    cbData.extra[1] = vignette;

    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(m_ctx->Map(m_compCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, &cbData, sizeof(cbData));
        m_ctx->Unmap(m_compCB, 0);
    }

    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    m_ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    m_ctx->PSSetShaderResources(0, 1, &m_accSRV);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->PSSetConstantBuffers(0, 1, &m_compCB);
    m_ctx->VSSetShader(m_fsVS, nullptr, 0);
    m_ctx->PSSetShader(m_compPS, nullptr, 0);
    DrawFullscreen();
}

static void FillHudCB(ID3D11DeviceContext* ctx, ID3D11Buffer* cb,
                      float x, float y, float w, float h, float sw, float sh, float alpha,
                      float rotRad = 0.0f)
{
    float data[8] = { x, y, w, h, sw, sh, alpha, rotRad };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, data, sizeof(data));
        ctx->Unmap(cb, 0);
    }
}

void Renderer::BeginProceduralBg(int which, float time, float mx, float my, float active, float density)
{
    if (!m_ready) return;

    ID3D11PixelShader* ps = nullptr;
    switch (which) {
    case 0: ps = m_oceanBgPS;  break;
    case 1: ps = m_nebulaBgPS; break;
    case 2: ps = m_auroraBgPS; break;
    case 3: ps = m_sakuraBgPS; break;
    case 4: ps = m_cyberBgPS;  break;
    case 5: ps = m_forestBgPS; break;
    case 6: ps = m_spaceBgPS;  break;
    case 7: ps = m_wolfBgPS;   break;
    default: return;
    }
    if (!ps) return;

    ID3D11RenderTargetView* rtv = m_backRTV;
    int rw = m_w, rh = m_h;
    if (m_bgScale > 1) {
        if (!m_bgRTV) CreateBgTexture();
        if (m_bgRTV && m_bgW > 0 && m_bgH > 0) { rtv = m_bgRTV; rw = m_bgW; rh = m_bgH; }
    }
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)rw, (float)rh, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);

    // 着色器里的 uv / 噪声频率都按归一化坐标算，改成低分辨率渲染不改变画面构图
    float data[8] = { (float)m_w, (float)m_h, time, 0.0f, mx, my, active, density };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(m_ctx->Map(m_oceanCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, data, sizeof(data));
        m_ctx->Unmap(m_oceanCB, 0);
    }

    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    m_ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    m_ctx->VSSetShader(m_fsVS, nullptr, 0);
    m_ctx->PSSetShader(ps, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_oceanCB);
    DrawFullscreen();

    // 低分辨率画完，再整块双线性放大铺回后缓冲（全屏一个四边形，代价可忽略）
    if (rtv == m_bgRTV && m_bgSRV && m_bgImagePS) {
        m_ctx->OMSetRenderTargets(0, nullptr, nullptr);

        ID3D11RenderTargetView* brtv = m_backRTV;
        m_ctx->OMSetRenderTargets(1, &brtv, nullptr);
        D3D11_VIEWPORT bvp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
        m_ctx->RSSetViewports(1, &bvp);

        float uvData[4] = { 1.0f, 1.0f, 0.0f, 0.0f };
        D3D11_MAPPED_SUBRESOURCE bs = {};
        if (SUCCEEDED(m_ctx->Map(m_oceanCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &bs))) {
            memcpy(bs.pData, uvData, sizeof(uvData));
            m_ctx->Unmap(m_oceanCB, 0);
        }
        m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);   // 背景不透明，alpha 由图形决定
        m_ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
        m_ctx->IASetInputLayout(nullptr);
        m_ctx->VSSetShader(m_fsVS, nullptr, 0);
        m_ctx->PSSetShader(m_bgImagePS, nullptr, 0);
        m_ctx->PSSetConstantBuffers(0, 1, &m_oceanCB);
        m_ctx->PSSetShaderResources(0, 1, &m_bgSRV);
        m_ctx->PSSetSamplers(0, 1, &m_sampler);
        DrawFullscreen();

        ID3D11ShaderResourceView* null0 = nullptr;
        m_ctx->PSSetShaderResources(0, 1, &null0);
    }
}

void Renderer::BeginOceanBg(float time)
{
    BeginProceduralBg(0, time, 0.5f, 0.5f, 0.0f, 1.0f);
}

void Renderer::DrawProps(const float* instances, int count, float time)
{
    if (!m_ready || !instances || count <= 0) return;
    if (count > kPropCapacity) count = kPropCapacity;

    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (FAILED(m_ctx->Map(m_propVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return;
    memcpy(ms.pData, instances, (size_t)count * 48);
    m_ctx->Unmap(m_propVB, 0);

    float data[4] = { (float)m_w, (float)m_h, time, 0.0f };
    D3D11_MAPPED_SUBRESOURCE cb = {};
    if (SUCCEEDED(m_ctx->Map(m_propCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &cb))) {
        memcpy(cb.pData, data, sizeof(data));
        m_ctx->Unmap(m_propCB, 0);
    }

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);

    UINT quadStride = sizeof(float) * 4, propStride = 48, offset = 0;
    m_ctx->IASetInputLayout(m_propLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &quadStride, &offset);
    m_ctx->IASetVertexBuffers(1, 1, &m_propVB, &propStride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_propVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_propCB);
    m_ctx->PSSetShader(m_propPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_propCB);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->DrawInstanced(4, (UINT)count, 0, 0);
}

void Renderer::SetClip(float x, float y, float w, float h)
{
    m_clipOn = true;
    m_clipRect.left = (LONG)x;
    m_clipRect.top = (LONG)y;
    m_clipRect.right = (LONG)(x + w);
    m_clipRect.bottom = (LONG)(y + h);
}

void Renderer::ClearClip()
{
    m_clipOn = false;
}

void Renderer::ApplyRaster()
{
    if (!m_ctx) return;
    if (m_clipOn) {
        D3D11_RECT rc = m_clipRect;
        if (rc.left < 0) rc.left = 0;
        if (rc.top < 0) rc.top = 0;
        if (rc.right > m_w) rc.right = m_w;
        if (rc.bottom > m_h) rc.bottom = m_h;
        if (rc.right < rc.left) rc.right = rc.left;
        if (rc.bottom < rc.top) rc.bottom = rc.top;
        m_ctx->RSSetState(m_rasterClip);
        m_ctx->RSSetScissorRects(1, &rc);
    } else {
        m_ctx->RSSetState(m_raster);
    }
}

void Renderer::DrawRect(float x, float y, float w, float h, float r, float g, float b, float a)
{
    if (!m_ready || a <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    UINT32 px = ((UINT32)(a * 255) << 24) | ((UINT32)(r * 255) << 16) |
                ((UINT32)(g * 255) << 8) | (UINT32)(b * 255);
    m_ctx->UpdateSubresource(m_solidTex, 0, nullptr, &px, 4, 0);

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillHudCB(m_ctx, m_hudCB, x, y, w, h, (float)m_w, (float)m_h, 1.0f);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_hudVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShader(m_hudPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShaderResources(0, 1, &m_solidSRV);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);
}

static void FillUIContext(ID3D11DeviceContext* ctx, ID3D11Buffer* cb,
                          float qx, float qy, float qw, float qh,
                          float sw, float sh, float globalAlpha,
                          float bx, float by, float bw, float bh,
                          float ta, float tg, float tb, float talpha,
                          float ba, float bg, float bb, float balpha,
                          float radius, float borderW, float blur, float mode,
                          float br, float bgr, float bb2, float balpha2)
{
    float d[28] = {
        qx, qy, qw, qh,
        sw, sh, globalAlpha, 0.0f,
        bx, by, bw, bh,
        ta, tg, tb, talpha,
        ba, bg, bb, balpha,
        radius, borderW, blur, mode,
        br, bgr, bb2, balpha2,
    };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, d, sizeof(d));
        ctx->Unmap(cb, 0);
    }
}

void Renderer::DrawRoundRect(float x, float y, float w, float h, float radius,
                             float tr, float tg, float tb, float ta,
                             float br, float bg, float bb, float ba,
                             float borderW, float borderR, float borderG, float borderB,
                             float borderA)
{
    if (!m_ready || w <= 0.0f || h <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();
    if (radius > w * 0.5f) radius = w * 0.5f;
    if (radius > h * 0.5f) radius = h * 0.5f;

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillUIContext(m_ctx, m_uiCB, x, y, w, h, (float)m_w, (float)m_h, 1.0f,
                  x, y, w, h, tr, tg, tb, ta, br, bg, bb, ba,
                  radius, borderW, 0.0f, 0.0f, borderR, borderG, borderB, borderA);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_uiVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->PSSetShader(m_uiPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);
}

void Renderer::DrawShadow(float x, float y, float w, float h, float radius,
                          float pad, float a)
{
    if (!m_ready || w <= 0.0f || h <= 0.0f || a <= 0.0f || pad <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillUIContext(m_ctx, m_uiCB, x - pad, y - pad, w + pad * 2.0f, h + pad * 2.0f,
                  (float)m_w, (float)m_h, a, x, y, w, h,
                  0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f,
                  radius, 0.0f, pad, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_uiVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->PSSetShader(m_uiPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);
}

// ---------------------------------------------------------------- 毛玻璃（背景模糊）
static void FillBlurCB(ID3D11DeviceContext* ctx, ID3D11Buffer* cb,
                       float dx, float dy, float spread, float tx, float ty)
{
    float d[8] = { dx, dy, spread, 0.0f, tx, ty, 0.0f, 0.0f };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(ctx->Map(cb, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, d, sizeof(d));
        ctx->Unmap(cb, 0);
    }
}

bool Renderer::CaptureBlurBackdrop(float spread)
{
    if (!m_ready || m_inOverlay || !m_swap || !m_blurPS || !m_blurCB) { m_blurReady = false; return false; }
    // 壁纸没变（场景缓存代次相同）且 spread 没变：直接复用上次的模糊结果，跳过整屏拷贝 + 两遍高斯
    if (m_blurReady && m_blurGen == m_sceneGen && m_blurW > 0 &&
        m_blurSpread > 0.0f && fabsf(m_blurSpread - spread) < 1e-4f)
        return true;
    m_blurReady = false;
    if (!m_bdCopy || !m_blurA || !m_blurB) {
        if (!CreateBlurTargets(m_w, m_h)) { ReleaseBlurTargets(); return false; }
    }
    ID3D11Texture2D* back = nullptr;
    if (FAILED(m_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) return false;

    // 拷贝当前画面（场景刚画完的壁纸）：先解绑输出，避免同一资源同时作拷贝源和渲染目标
    ID3D11RenderTargetView* nullRtv = nullptr;
    m_ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_ctx->CopyResource(m_bdCopy, back);
    back->Release();

    if (spread < 0.5f) spread = 0.5f;
    if (spread > 6.0f) spread = 6.0f;

    m_ctx->RSSetState(m_raster);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    m_ctx->VSSetShader(m_fsVS, nullptr, 0);
    m_ctx->PSSetShader(m_blurPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_blurCB);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);

    // pass 1：全分辨率源 → 半分辨率 A（水平高斯 + 2x 缩小）
    {
        D3D11_VIEWPORT v = { 0, 0, (float)m_blurW, (float)m_blurH, 0, 1 };
        m_ctx->RSSetViewports(1, &v);
        ID3D11RenderTargetView* rtv = m_blurARTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ID3D11ShaderResourceView* srv = m_bdCopySRV;
        m_ctx->PSSetShaderResources(0, 1, &srv);
        FillBlurCB(m_ctx, m_blurCB, 1.0f, 0.0f, spread, 1.0f / (float)m_w, 1.0f / (float)m_h);
        m_ctx->Draw(3, 0);
    }
    // pass 2：A → B（垂直高斯）
    {
        D3D11_VIEWPORT v = { 0, 0, (float)m_blurW, (float)m_blurH, 0, 1 };
        m_ctx->RSSetViewports(1, &v);
        ID3D11RenderTargetView* rtv = m_blurBRTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
        ID3D11ShaderResourceView* srv = m_blurASRV;
        m_ctx->PSSetShaderResources(0, 1, &srv);
        FillBlurCB(m_ctx, m_blurCB, 0.0f, 1.0f, spread, 1.0f / (float)m_blurW, 1.0f / (float)m_blurH);
        m_ctx->Draw(3, 0);
    }
    ID3D11ShaderResourceView* nullSrv = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &nullSrv);

    // 恢复主渲染目标与视口
    if (m_backRTV) {
        ID3D11RenderTargetView* rtv = m_backRTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    }
    D3D11_VIEWPORT v = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &v);
    m_blurReady = true;
    m_blurGen = m_sceneGen;
    m_blurSpread = spread;
    return true;
}

void Renderer::DrawGlassRoundRect(float x, float y, float w, float h, float radius,
                                  float tr, float tg, float tb, float ta,
                                  float br, float bg, float bb, float ba,
                                  float borderW, float borderR, float borderG, float borderB,
                                  float borderA)
{
    if (!m_ready || w <= 0.0f || h <= 0.0f) return;
    if (!m_blurReady || !m_blurBSRV) {          // 没有模糊背景：退化成普通半透明卡片
        DrawRoundRect(x, y, w, h, radius, tr, tg, tb, ta, br, bg, bb, ba,
                      borderW, borderR, borderG, borderB, borderA);
        return;
    }
    ++m_drawCalls;
    ApplyRaster();
    if (radius > w * 0.5f) radius = w * 0.5f;
    if (radius > h * 0.5f) radius = h * 0.5f;

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillUIContext(m_ctx, m_uiCB, x, y, w, h, (float)m_w, (float)m_h, 1.0f,
                  x, y, w, h, tr, tg, tb, ta, br, bg, bb, ba,
                  radius, borderW, 2.0f, 2.0f, borderR, borderG, borderB, borderA);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_uiVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->PSSetShader(m_uiPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_uiCB);
    m_ctx->PSSetShaderResources(0, 1, &m_blurBSRV);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);
    ID3D11ShaderResourceView* nullSrv = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &nullSrv);
}

bool Renderer::LoadBackdrop(const wchar_t* path)
{
    if (!m_device || !path) return false;

    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&fac)))) return false;

    IWICBitmapDecoder*  dec   = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* conv  = nullptr;
    bool ok = false;

    if (SUCCEEDED(fac->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) &&
        SUCCEEDED(fac->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0f,
                                   WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w && h) {
            std::vector<BYTE> buf((size_t)w * h * 4);
            if (SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)buf.size(), buf.data()))) {
                D3D11_TEXTURE2D_DESC td = {};
                td.Width = w; td.Height = h; td.MipLevels = 1; td.ArraySize = 1;
                td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
                td.SampleDesc.Count = 1;
                td.Usage = D3D11_USAGE_IMMUTABLE;
                td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                D3D11_SUBRESOURCE_DATA sd = {};
                sd.pSysMem = buf.data();
                sd.SysMemPitch = w * 4;
                ID3D11Texture2D* tex = nullptr;
                if (SUCCEEDED(m_device->CreateTexture2D(&td, &sd, &tex))) {
                    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
                    sv.Format = td.Format;
                    sv.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
                    sv.Texture2D.MipLevels = 1;
                    ID3D11ShaderResourceView* fresh = nullptr;
                    m_device->CreateShaderResourceView(tex, &sv, &fresh);
                    tex->Release();
                    ok = (fresh != nullptr);
                    if (fresh) {
                        ClearBackdrop();
                        m_backdrop = fresh;      // 换新图时释放旧贴图
                        m_backdropW = (int)w;
                        m_backdropH = (int)h;
                        m_backdropPath = path;
                    }
                }
            }
        }
    }
    if (conv)  conv->Release();
    if (frame) frame->Release();
    if (dec)   dec->Release();
    fac->Release();
    return ok;
}

void Renderer::ClearBackdrop()
{
    if (m_backdrop) { m_backdrop->Release(); m_backdrop = nullptr; }
    m_backdropW = 0;
    m_backdropH = 0;
    m_backdropPath.clear();
}

void Renderer::DrawBackdrop()
{
    if (!m_backdrop || !m_ready) return;

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);

    // 等比铺满（cover）：屏幕更宽就裁图片上下，屏幕更高就裁图片左右
    float sx = 1.0f, sy = 1.0f, ox = 0.0f, oy = 0.0f;
    if (m_backdropW > 0 && m_backdropH > 0 && m_w > 0 && m_h > 0) {
        const float sa = (float)m_w / (float)m_h;
        const float ia = (float)m_backdropW / (float)m_backdropH;
        if (sa > ia) { sy = ia / sa; oy = (1.0f - sy) * 0.5f; }
        else         { sx = sa / ia; ox = (1.0f - sx) * 0.5f; }
    }
    float uvData[4] = { sx, sy, ox, oy };
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(m_ctx->Map(m_oceanCB, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) {
        memcpy(ms.pData, uvData, sizeof(uvData));
        m_ctx->Unmap(m_oceanCB, 0);
    }

    m_ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    m_ctx->IASetVertexBuffers(0, 0, nullptr, nullptr, nullptr);
    m_ctx->IASetInputLayout(nullptr);
    m_ctx->VSSetShader(m_fsVS, nullptr, 0);
    m_ctx->PSSetShader(m_bgImagePS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_oceanCB);
    m_ctx->PSSetShaderResources(0, 1, &m_backdrop);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    DrawFullscreen();

    ID3D11ShaderResourceView* null0 = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &null0);
}

void Renderer::DrawTexture(ID3D11ShaderResourceView* srv, float x, float y,
                          float w, float h, float alpha)
{
    if (!m_ready || !srv || alpha <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillHudCB(m_ctx, m_hudCB, x, y, w, h, (float)m_w, (float)m_h, alpha);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_hudVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShader(m_hudPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShaderResources(0, 1, &srv);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);

    ID3D11ShaderResourceView* null0 = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &null0);
}

// ---------------------------------------------------------------- 壁纸选择器缩略图
ID3D11ShaderResourceView* Renderer::CreateTextureFromBGRA(const void* bgra, int w, int h, int pitch)
{
    if (!m_device || !bgra || w <= 0 || h <= 0 || pitch < w * 4) return nullptr;
    D3D11_TEXTURE2D_DESC td = {};
    td.Width            = (UINT)w;
    td.Height           = (UINT)h;
    td.MipLevels        = 1;
    td.ArraySize        = 1;
    td.Format           = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage            = D3D11_USAGE_IMMUTABLE;
    td.BindFlags        = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {};
    sd.pSysMem     = bgra;
    sd.SysMemPitch = (UINT)pitch;
    ID3D11Texture2D* tex = nullptr;
    if (FAILED(m_device->CreateTexture2D(&td, &sd, &tex)) || !tex) return nullptr;
    D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
    sv.Format              = td.Format;
    sv.ViewDimension       = D3D11_SRV_DIMENSION_TEXTURE2D;
    sv.Texture2D.MipLevels = 1;
    ID3D11ShaderResourceView* srv = nullptr;
    m_device->CreateShaderResourceView(tex, &sv, &srv);
    tex->Release();
    return srv;
}

ID3D11ShaderResourceView* Renderer::LoadFileTexture(const wchar_t* path, int* outW, int* outH)
{
    return LoadFileTextureLimited(path, 480, 270, outW, outH);
}

ID3D11ShaderResourceView* Renderer::LoadFileTextureLimited(const wchar_t* path, int maxW, int maxH,
                                                           int* outW, int* outH)
{
    if (outW) *outW = 0;
    if (outH) *outH = 0;
    if (!m_device || !path) return nullptr;
    if (maxW < 1) maxW = 1;
    if (maxH < 1) maxH = 1;

    IWICImagingFactory* fac = nullptr;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&fac)))) return nullptr;
    IWICBitmapDecoder*     dec    = nullptr;
    IWICBitmapFrameDecode* frame  = nullptr;
    IWICFormatConverter*   conv   = nullptr;
    IWICBitmapScaler*      scaler = nullptr;
    ID3D11ShaderResourceView* out = nullptr;

    if (SUCCEEDED(fac->CreateDecoderFromFilename(path, nullptr, GENERIC_READ,
                                                 WICDecodeMetadataCacheOnDemand, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) &&
        SUCCEEDED(fac->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame, GUID_WICPixelFormat32bppBGRA,
                                   WICBitmapDitherTypeNone, nullptr, 0.0f,
                                   WICBitmapPaletteTypeCustom))) {
        UINT w = 0, h = 0;
        if (SUCCEEDED(conv->GetSize(&w, &h)) && w && h) {
            const UINT kMaxW = (UINT)maxW, kMaxH = (UINT)maxH;
            IWICBitmapSource* src = conv;
            if (w > kMaxW || h > kMaxH) {
                UINT tw = w, th = h;
                if ((unsigned long long)w * kMaxH > (unsigned long long)h * kMaxW) {
                    tw = kMaxW;
                    th = (UINT)((unsigned long long)h * kMaxW / w);
                } else {
                    th = kMaxH;
                    tw = (UINT)((unsigned long long)w * kMaxH / h);
                }
                if (tw < 1) tw = 1;
                if (th < 1) th = 1;
                if (SUCCEEDED(fac->CreateBitmapScaler(&scaler)) &&
                    SUCCEEDED(scaler->Initialize(conv, tw, th, WICBitmapInterpolationModeCubic))) {
                    src = scaler;
                    w = tw;
                    h = th;
                }
            }
            std::vector<BYTE> buf((size_t)w * h * 4);
            if (SUCCEEDED(src->CopyPixels(nullptr, w * 4, (UINT)buf.size(), buf.data()))) {
                out = CreateTextureFromBGRA(buf.data(), (int)w, (int)h, (int)(w * 4));
                if (out) {
                    if (outW) *outW = (int)w;
                    if (outH) *outH = (int)h;
                }
            }
        }
    }
    if (scaler) scaler->Release();
    if (conv)   conv->Release();
    if (frame)  frame->Release();
    if (dec)    dec->Release();
    fac->Release();
    return out;
}

ID3D11ShaderResourceView* Renderer::CaptureCurrentThumb(int dstW, int dstH)
{
    if (!m_ready || !m_swap || !m_ctx || !m_device || dstW <= 0 || dstH <= 0) return nullptr;

    ID3D11Texture2D* back = nullptr;
    if (FAILED(m_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) return nullptr;
    D3D11_TEXTURE2D_DESC bd = {};
    back->GetDesc(&bd);

    D3D11_TEXTURE2D_DESC sd = bd;
    sd.Usage          = D3D11_USAGE_STAGING;
    sd.BindFlags      = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags      = 0;
    ID3D11Texture2D* stg = nullptr;
    if (FAILED(m_device->CreateTexture2D(&sd, nullptr, &stg)) || !stg) {
        back->Release();
        return nullptr;
    }

    ID3D11RenderTargetView* nullRtv = nullptr;
    m_ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_ctx->CopyResource(stg, back);

    ID3D11ShaderResourceView* out = nullptr;
    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (SUCCEEDED(m_ctx->Map(stg, 0, D3D11_MAP_READ, 0, &ms))) {
        const int srcW = (int)bd.Width, srcH = (int)bd.Height;
        // 居中裁切到目标比例（16:9），再按目标像素做区域平均缩小
        const double ar = (double)dstW / (double)dstH;
        int cropW = srcW, cropH = (int)((double)srcW / ar + 0.5);
        if (cropH > srcH) { cropH = srcH; cropW = (int)((double)srcH * ar + 0.5); }
        if (cropW < 1) cropW = 1;
        if (cropH < 1) cropH = 1;
        const int ox = (srcW - cropW) / 2, oy = (srcH - cropH) / 2;
        const bool srcBgra = (bd.Format == DXGI_FORMAT_B8G8R8A8_UNORM);
        std::vector<BYTE> dst((size_t)dstW * dstH * 4);
        for (int y = 0; y < dstH; ++y) {
            int y0 = oy + (int)((long long)y * cropH / dstH);
            int y1 = oy + (int)((long long)(y + 1) * cropH / dstH);
            if (y1 <= y0) y1 = y0 + 1;
            if (y1 > oy + cropH) y1 = oy + cropH;
            for (int x = 0; x < dstW; ++x) {
                int x0 = ox + (int)((long long)x * cropW / dstW);
                int x1 = ox + (int)((long long)(x + 1) * cropW / dstW);
                if (x1 <= x0) x1 = x0 + 1;
                if (x1 > ox + cropW) x1 = ox + cropW;
                unsigned int sb = 0, sg = 0, sr = 0, cnt = 0;
                for (int yy = y0; yy < y1; ++yy) {
                    const BYTE* row = (const BYTE*)ms.pData + (size_t)yy * ms.RowPitch;
                    for (int xx = x0; xx < x1; ++xx) {
                        const BYTE* p = row + (size_t)xx * 4;
                        if (srcBgra) { sb += p[0]; sg += p[1]; sr += p[2]; }
                        else         { sr += p[0]; sg += p[1]; sb += p[2]; }
                        ++cnt;
                    }
                }
                if (!cnt) cnt = 1;
                BYTE* d = &dst[((size_t)y * dstW + x) * 4];
                d[0] = (BYTE)(sb / cnt);
                d[1] = (BYTE)(sg / cnt);
                d[2] = (BYTE)(sr / cnt);
                d[3] = 255;
            }
        }
        m_ctx->Unmap(stg, 0);
        out = CreateTextureFromBGRA(dst.data(), dstW, dstH, dstW * 4);
    }
    stg->Release();
    back->Release();

    // 恢复主渲染目标与视口（后续正常绘制会重新设置）
    if (m_backRTV) {
        ID3D11RenderTargetView* rtv = m_backRTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
        D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
        m_ctx->RSSetViewports(1, &vp);
    }
    return out;
}

void Renderer::DrawText(const TextLayer& layer, float x, float y, float alpha)
{
    if (!m_ready || !layer.srv || alpha <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillHudCB(m_ctx, m_hudCB, x, y, (float)layer.w, (float)layer.h, (float)m_w, (float)m_h, alpha);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_hudVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShader(m_hudPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShaderResources(0, 1, &layer.srv);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);
}

void Renderer::DrawTextureRot(ID3D11ShaderResourceView* srv, float x, float y,
                              float w, float h, float alpha, float rotRad)
{
    if (!m_ready || !srv || alpha <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillHudCB(m_ctx, m_hudCB, x, y, w, h, (float)m_w, (float)m_h, alpha, rotRad);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_hudVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShader(m_hudPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShaderResources(0, 1, &srv);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);

    ID3D11ShaderResourceView* null0 = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &null0);
}

void Renderer::DrawTextRot(const TextLayer& layer, float x, float y, float alpha, float rotRad)
{
    if (!m_ready || !layer.srv || alpha <= 0.0f) return;
    ++m_drawCalls;
    ApplyRaster();

    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    FillHudCB(m_ctx, m_hudCB, x, y, (float)layer.w, (float)layer.h, (float)m_w, (float)m_h, alpha, rotRad);

    UINT stride = sizeof(float) * 4, offset = 0;
    m_ctx->IASetInputLayout(m_hudLayout);
    m_ctx->IASetVertexBuffers(0, 1, &m_quadVB, &stride, &offset);
    m_ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    m_ctx->VSSetShader(m_hudVS, nullptr, 0);
    m_ctx->VSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShader(m_hudPS, nullptr, 0);
    m_ctx->PSSetConstantBuffers(0, 1, &m_hudCB);
    m_ctx->PSSetShaderResources(0, 1, &layer.srv);
    m_ctx->PSSetSamplers(0, 1, &m_sampler);
    m_ctx->OMSetBlendState(m_alphaBlend, nullptr, 0xFFFFFFFF);
    m_ctx->Draw(4, 0);

    ID3D11ShaderResourceView* null0 = nullptr;
    m_ctx->PSSetShaderResources(0, 1, &null0);
}

void Renderer::CaptureSceneCache()
{
    if (!m_ready || m_inOverlay || !m_swap || !m_sceneCache) { m_sceneCacheValid = false; return; }
    ID3D11Texture2D* back = nullptr;
    if (FAILED(m_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back)) || !back) {
        m_sceneCacheValid = false;
        return;
    }
    ID3D11RenderTargetView* nullRtv = nullptr;
    m_ctx->OMSetRenderTargets(1, &nullRtv, nullptr);
    m_ctx->CopyResource(m_sceneCache, back);
    back->Release();
    if (m_backRTV) {
        ID3D11RenderTargetView* rtv = m_backRTV;
        m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    }
    m_sceneCacheValid = true;
    ++m_sceneGen;
}

bool Renderer::DrawCachedScene()
{
    if (!m_ready || !m_sceneCacheSRV || !m_sceneCacheValid) return false;
    m_clipOn = false;
    DrawTexture(m_sceneCacheSRV, 0.0f, 0.0f, (float)m_w, (float)m_h, 1.0f);
    return true;
}

bool Renderer::Present()
{
    if (!m_swap) return false;
    // 用 0/0 非阻塞呈现：窗口被遮挡（桌面层、被其他窗口盖住）时，
    // Present(1,0) 会无限期等待垂直同步导致整个循环卡死、壁纸停止刷新。
    HRESULT hr = m_swap->Present(0, 0);
    m_lastHr = (long)hr;
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        return false;
    }
    return true;
}

void Renderer::ClearBack()
{
    if (!m_ready || !m_backRTV) return;
    m_clipOn = false;
    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);
    float black[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
    m_ctx->ClearRenderTargetView(m_backRTV, black);
}

void Renderer::ClearBackRgb(float r, float g, float b)
{
    if (!m_ready || !m_backRTV) return;
    ID3D11RenderTargetView* rtv = m_backRTV;
    m_ctx->OMSetRenderTargets(1, &rtv, nullptr);
    D3D11_VIEWPORT vp = { 0, 0, (float)m_w, (float)m_h, 0, 1 };
    m_ctx->RSSetViewports(1, &vp);
    m_ctx->RSSetState(m_raster);
    float col[4] = { r, g, b, 1.0f };
    m_ctx->ClearRenderTargetView(m_backRTV, col);
}

bool Renderer::UploadVideoFrame(const void* bgra, int w, int h)
{
    if (!m_ready || !bgra || w <= 0 || h <= 0) return false;

    if (!m_videoTex || m_videoW != w || m_videoH != h) {
        if (m_videoSRV) { m_videoSRV->Release(); m_videoSRV = nullptr; }
        if (m_videoTex) { m_videoTex->Release(); m_videoTex = nullptr; }

        D3D11_TEXTURE2D_DESC td = {};
        td.Width              = (UINT)w;
        td.Height             = (UINT)h;
        td.MipLevels          = 1;
        td.ArraySize          = 1;
        // B8G8R8X8：采样时 Alpha 恒为 1（Media Foundation RGB32 的第 4 字节未定义，常为 0），
        // 省掉每帧 200 万次逐字节补 0xFF 的循环
        td.Format             = DXGI_FORMAT_B8G8R8X8_UNORM;
        td.SampleDesc.Count   = 1;
        td.Usage              = D3D11_USAGE_DYNAMIC;
        td.BindFlags          = D3D11_BIND_SHADER_RESOURCE;
        td.CPUAccessFlags     = D3D11_CPU_ACCESS_WRITE;
        if (FAILED(m_device->CreateTexture2D(&td, nullptr, &m_videoTex))) {
            m_videoTex = nullptr;
            return false;
        }
        D3D11_SHADER_RESOURCE_VIEW_DESC sv = {};
        sv.Format                    = td.Format;
        sv.ViewDimension             = D3D11_SRV_DIMENSION_TEXTURE2D;
        sv.Texture2D.MipLevels       = 1;
        if (FAILED(m_device->CreateShaderResourceView(m_videoTex, &sv, &m_videoSRV))) {
            m_videoSRV = nullptr;
            m_videoTex->Release();
            m_videoTex = nullptr;
            return false;
        }
        m_videoW = w;
        m_videoH = h;
    }

    D3D11_MAPPED_SUBRESOURCE ms = {};
    if (FAILED(m_ctx->Map(m_videoTex, 0, D3D11_MAP_WRITE_DISCARD, 0, &ms))) return false;
    const BYTE* src = (const BYTE*)bgra;
    const size_t rowBytes = (size_t)w * 4;
    if (ms.RowPitch == rowBytes) {
        memcpy(ms.pData, src, rowBytes * (size_t)h);
    } else {
        for (int y = 0; y < h; ++y) {
            BYTE* dst = (BYTE*)ms.pData + (size_t)y * ms.RowPitch;
            memcpy(dst, src + (size_t)y * rowBytes, rowBytes);
        }
    }
    m_ctx->Unmap(m_videoTex, 0);
    return true;
}

void Renderer::DrawVideoCover(int vw, int vh)
{
    if (!m_ready || !m_videoSRV || vw <= 0 || vh <= 0) return;
    ClearBack();
    const float sx = (float)m_w / (float)vw;
    const float sy = (float)m_h / (float)vh;
    const float s  = (sx > sy) ? sx : sy;
    const float dw = (float)vw * s;
    const float dh = (float)vh * s;
    DrawTexture(m_videoSRV, ((float)m_w - dw) * 0.5f, ((float)m_h - dh) * 0.5f, dw, dh, 1.0f);
}

void Renderer::Shutdown()
{
    ReleaseOverlay();
    ReleaseSized();
    auto rel = [](auto*& p) { if (p) { p->Release(); p = nullptr; } };
    ClearBackdrop();
    rel(m_videoSRV); rel(m_videoTex);
    m_videoW = m_videoH = 0;
    rel(m_solidSRV); rel(m_solidTex);
    rel(m_fadeBlend); rel(m_addBlend); rel(m_alphaBlend);
    rel(m_raster); rel(m_sampler);
    rel(m_partLayout); rel(m_hudLayout);
    rel(m_quadVB); rel(m_instVB);
    rel(m_frameCB); rel(m_compCB); rel(m_hudCB);
    rel(m_fsVS); rel(m_fadePS); rel(m_compPS);
    rel(m_partVS); rel(m_partPS);
    rel(m_hudVS); rel(m_hudPS);
    rel(m_uiVS); rel(m_uiPS); rel(m_uiCB);
    rel(m_blurPS); rel(m_blurCB);
    rel(m_oceanBgPS); rel(m_nebulaBgPS);
    rel(m_auroraBgPS); rel(m_sakuraBgPS); rel(m_cyberBgPS); rel(m_forestBgPS); rel(m_spaceBgPS); rel(m_wolfBgPS);
    rel(m_propVS); rel(m_propPS);
    rel(m_propLayout); rel(m_propVB); rel(m_propCB); rel(m_oceanCB);
    rel(m_swap);
    rel(m_target); rel(m_visual); rel(m_dcomp);
    rel(m_ctx);
    rel(m_device);
    m_ready = false;
}
