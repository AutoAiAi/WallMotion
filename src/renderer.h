// renderer.h —— D3D11 渲染管线：累积缓冲（拖尾）→ 粒子 → 合成 → HUD
#pragma once
#include <d3d11.h>
#include <dcomp.h>
#include <string>
#include "textlayer.h"

class Renderer {
public:
    bool Init(HWND hwnd, int w, int h);
    bool PrecompileShaders();           // 只编译管线并写缓存，用于 --precompile-shaders
    void Shutdown();
    bool Resize(int w, int h);
    bool RecreateSwapChain(HWND hwnd, int w, int h);

    void BeginAccum(float fade);
    void DrawParticles(const float* instances, int count);
    void Composite(float time, float tr, float tg, float tb,
                   float exposure, float haze, float vignette);

    // ---- 场景：海底世界 / 星云磁场 / 风格壁纸
    // which: 0 海底世界, 1 星云磁场, 2 极光雪原, 3 樱色黄昏, 4 赛博霓虹, 5 萤火森林
    // mx/my 为归一化鼠标坐标（0~1，y=0 在顶部）；active 为鼠标是否在画面内；density 为壁纸密度系数
    void BeginProceduralBg(int which, float time, float mx, float my, float active, float density);
    void BeginOceanBg(float time);
    bool LoadBackdrop(const wchar_t* path);
    void ClearBackdrop();                       // 释放位图壁纸，回退到程序化星云
    bool HasBackdrop() const { return m_backdrop != nullptr; }
    const std::wstring& BackdropPath() const { return m_backdropPath; }
    void DrawBackdrop();
    void DrawProps(const float* instances, int count, float time);
    void DrawRect(float x, float y, float w, float h, float r, float g, float b, float a);
    // 圆角矩形（SDF 抗锯齿）：渐变填充 + 可选 1px 内描边
    void DrawRoundRect(float x, float y, float w, float h, float radius,
                       float tr, float tg, float tb, float ta,
                       float br, float bg, float bb, float ba,
                       float borderW = 0.0f,
                       float borderR = 1.0f, float borderG = 1.0f, float borderB = 1.0f,
                       float borderA = 0.0f);
    // 单色圆角（便捷重载）
    void DrawRoundRect(float x, float y, float w, float h, float radius,
                       float r, float g, float b, float a)
    {
        DrawRoundRect(x, y, w, h, radius, r, g, b, a, r, g, b, a);
    }
    // 柔和外阴影（在矩形外扩 pad 范围内衰减）
    void DrawShadow(float x, float y, float w, float h, float radius, float pad, float a);
    // ---- 毛玻璃（背景模糊）卡片
    // 在壁纸画完、卡片开始画之前调用：把当前后缓冲拷成模糊源，做两遍可分离高斯模糊。
    // 成功返回 true，之后 DrawGlassRoundRect 可采样模糊背景；失败/不可用时回退普通半透明画法。
    bool CaptureBlurBackdrop(float spread = 2.2f);
    bool BlurBackdropReady() const { return m_blurReady; }
    void DrawGlassRoundRect(float x, float y, float w, float h, float radius,
                            float tr, float tg, float tb, float ta,
                            float br, float bg, float bb, float ba,
                            float borderW = 0.0f,
                            float borderR = 1.0f, float borderG = 1.0f, float borderB = 1.0f,
                            float borderA = 0.0f);
    void SetClip(float x, float y, float w, float h);   // 裁剪矩形（屏幕像素坐标）
    void ClearClip();
    void DrawTexture(ID3D11ShaderResourceView* srv, float x, float y, float w, float h, float alpha);
    void DrawText(const TextLayer& layer, float x, float y, float alpha);
    // 绕矩形中心旋转的版本（顺时针为正，弧度）：桌面宠物把图标打乱/踢歪时用
    void DrawTextureRot(ID3D11ShaderResourceView* srv, float x, float y, float w, float h, float alpha, float rotRad);
    void DrawTextRot(const TextLayer& layer, float x, float y, float alpha, float rotRad);

    // ---- 场景缓存：静态壁纸只渲染一次，UI 帧直接贴缓存（不再重跑场景）
    void CaptureSceneCache();                 // 场景刚渲染完后调用：拷进缓存纹理并递增代次
    bool DrawCachedScene();                   // UI 帧用缓存纹理铺满整屏；无缓存返回 false
    bool SceneCacheValid() const { return m_sceneCacheValid; }
    void InvalidateSceneCache() { m_sceneCacheValid = false; ++m_sceneGen; }

    // ---- 壁纸选择器缩略图（纹理由调用方 Release）
    // 解码图片文件为 GPU 纹理（WIC，超大图自动缩小，最长边上限约 480×270）
    ID3D11ShaderResourceView* LoadFileTexture(const wchar_t* path, int* outW = nullptr, int* outH = nullptr);
    // 同上，但可指定解码后的最大宽高（壁纸 Logo 用，避免被缩略图上限制约）
    ID3D11ShaderResourceView* LoadFileTextureLimited(const wchar_t* path, int maxW, int maxH,
                                                     int* outW = nullptr, int* outH = nullptr);
    // 把当前后缓冲（刚渲染完的壁纸画面）读回并缩成 dstW×dstH 的居中裁切缩略图纹理
    ID3D11ShaderResourceView* CaptureCurrentThumb(int dstW, int dstH);
    // 由 BGRA 像素创建 immutable 纹理
    ID3D11ShaderResourceView* CreateTextureFromBGRA(const void* bgra, int w, int h, int pitch);

    // ---- 视频壁纸
    bool UploadVideoFrame(const void* bgra, int w, int h);   // BGRA 帧 → 动态贴图
    void DrawVideoCover(int vw, int vh);                    // 等比铺满屏幕（裁掉多余边）
    void ClearBack();                                       // 只把后缓冲清成纯黑
    void ClearBackRgb(float r, float g, float b);           // 把后缓冲清成指定颜色（本机壁纸纯色兜底）
    bool Present();

    // ---- 叠加层（Chrome 层）：同一个 D3D 设备上的第二个透明合成目标。
    // 壁纸留在桌面层，Dock / 菜单栏 / 搜索框这类"桌面之上"的 UI 画在这里，
    // 用预乘 alpha 让空白处真正透出下面的真桌面，而不是盖一块不透明底。
    bool AttachOverlay(HWND hwnd, int w, int h);
    void ReleaseOverlay();
    void BeginOverlay();          // 绑定叠加目标并把整张清成全透明
    bool EndOverlay();            // 呈现叠加层，切回主目标
    bool OverlayReady() const { return m_ovRTV != nullptr; }
    bool InOverlay() const { return m_inOverlay; }

    int  Width()  const { return m_w; }
    int  Height() const { return m_h; }
    // 本帧发出的 UI DrawCall 次数（诊断/合批评估用）
    int  DrawCalls() const { return m_drawCalls; }
    void ResetDrawCalls() { m_drawCalls = 0; }
    // 程序化背景的离屏分辨率：1=全分辨率，2=半分辨率（默认，像素开销 1/4），3=三分之一
    void SetBgScale(int n) { if (n < 1) n = 1; if (n > 4) n = 4; m_bgScale = n; }
    void SetBgScaleLive(int n) { SetBgScale(n); if (m_device) CreateBgTexture(); }
    bool Ready()  const { return m_device != nullptr && m_swap != nullptr; }
    long LastHr() const { return m_lastHr; }
    ID3D11Device* Device() const { return m_device; }

private:
    bool CreateDeviceAndSwap(HWND hwnd, int w, int h);
    bool CreateCompositionSwap(HWND hwnd, int w, int h);
    bool CreatePipelines();
    bool CreateSizedResources(int w, int h);
    void ReleaseSized();
    void DrawFullscreen();
    void ApplyRaster();
    bool CreateBgTexture();
    void ReleaseBgTexture();
    bool CreateBlurTargets(int w, int h);
    void ReleaseBlurTargets();

    HWND                     m_hwnd = nullptr;
    ID3D11Device*            m_device = nullptr;
    ID3D11DeviceContext*     m_ctx = nullptr;
    IDXGISwapChain*          m_swap = nullptr;
    ID3D11RenderTargetView*  m_backRTV = nullptr;

    ID3D11Texture2D*         m_accTex = nullptr;
    ID3D11RenderTargetView*  m_accRTV = nullptr;
    ID3D11ShaderResourceView* m_accSRV = nullptr;

    ID3D11Texture2D*         m_bgTex = nullptr;      // 程序化背景的离屏目标（1/N 分辨率）
    ID3D11RenderTargetView*  m_bgRTV = nullptr;
    ID3D11ShaderResourceView* m_bgSRV = nullptr;
    int  m_bgW = 0, m_bgH = 0;
    int  m_bgScale = 2;

    ID3D11VertexShader*      m_fsVS = nullptr;
    ID3D11PixelShader*       m_fadePS = nullptr;
    ID3D11PixelShader*       m_compPS = nullptr;
    ID3D11VertexShader*      m_partVS = nullptr;
    ID3D11PixelShader*       m_partPS = nullptr;
    ID3D11VertexShader*      m_hudVS = nullptr;
    ID3D11PixelShader*       m_hudPS = nullptr;
    ID3D11VertexShader*      m_uiVS = nullptr;
    ID3D11PixelShader*       m_uiPS = nullptr;
    ID3D11Buffer*            m_uiCB = nullptr;
    ID3D11PixelShader*       m_oceanBgPS = nullptr;
    ID3D11PixelShader*       m_nebulaBgPS = nullptr;
    ID3D11PixelShader*       m_auroraBgPS = nullptr;
    ID3D11PixelShader*       m_sakuraBgPS = nullptr;
    ID3D11PixelShader*       m_cyberBgPS = nullptr;
    ID3D11PixelShader*       m_forestBgPS = nullptr;
    ID3D11PixelShader*       m_spaceBgPS = nullptr;
    ID3D11PixelShader*       m_wolfBgPS = nullptr;
    ID3D11PixelShader*       m_bgImagePS = nullptr;
    ID3D11VertexShader*      m_propVS = nullptr;
    ID3D11PixelShader*       m_propPS = nullptr;
    ID3D11InputLayout*       m_propLayout = nullptr;
    ID3D11Buffer*            m_propVB = nullptr;
    ID3D11Buffer*            m_propCB = nullptr;
    ID3D11Buffer*            m_oceanCB = nullptr;

    ID3D11InputLayout*       m_partLayout = nullptr;
    ID3D11InputLayout*       m_hudLayout = nullptr;
    ID3D11Buffer*            m_quadVB = nullptr;
    ID3D11Buffer*            m_instVB = nullptr;
    ID3D11Buffer*            m_frameCB = nullptr;
    ID3D11Buffer*            m_compCB = nullptr;
    ID3D11Buffer*            m_hudCB = nullptr;
    ID3D11BlendState*        m_fadeBlend = nullptr;
    ID3D11BlendState*        m_addBlend = nullptr;
    ID3D11BlendState*        m_alphaBlend = nullptr;
    ID3D11RasterizerState*   m_raster = nullptr;
    ID3D11RasterizerState*   m_rasterClip = nullptr;
    bool m_clipOn = false;
    RECT m_clipRect = { 0, 0, 0, 0 };
    ID3D11SamplerState*      m_sampler = nullptr;
    ID3D11Texture2D*         m_solidTex = nullptr;
    ID3D11ShaderResourceView* m_solidSRV = nullptr;
    ID3D11ShaderResourceView* m_backdrop = nullptr;   // 位图壁纸（图片壁纸）
    int  m_backdropW = 0, m_backdropH = 0;
    std::wstring m_backdropPath;                      // 当前已加载的位图路径（避免不同场景共用贴图错乱）
    ID3D11Texture2D*          m_videoTex = nullptr;   // 视频壁纸当前帧（动态贴图）
    ID3D11ShaderResourceView* m_videoSRV = nullptr;
    int  m_videoW = 0, m_videoH = 0;

    IDCompositionDevice* m_dcomp = nullptr;
    IDCompositionTarget* m_target = nullptr;
    IDCompositionVisual* m_visual = nullptr;

    // 叠加层（Chrome 层）
    HWND                     m_ovHwnd = nullptr;
    IDXGISwapChain1*         m_ovSwap = nullptr;
    IDCompositionTarget*     m_ovTarget = nullptr;
    IDCompositionVisual*     m_ovVisual = nullptr;
    ID3D11RenderTargetView*  m_ovRTV = nullptr;
    ID3D11RenderTargetView*  m_savedRTV = nullptr;
    bool m_inOverlay = false;

    int  m_w = 0, m_h = 0;
    int  m_instCapacity = 0;
    bool m_needClear = true;
    bool m_ready = false;

    // 毛玻璃卡片：全屏画面拷贝 + 半分辨率模糊 A/B（水平 → 垂直）
    ID3D11Texture2D*          m_bdCopy = nullptr;
    ID3D11ShaderResourceView* m_bdCopySRV = nullptr;
    ID3D11Texture2D*          m_blurA = nullptr;
    ID3D11RenderTargetView*   m_blurARTV = nullptr;
    ID3D11ShaderResourceView* m_blurASRV = nullptr;
    ID3D11Texture2D*          m_blurB = nullptr;
    ID3D11RenderTargetView*   m_blurBRTV = nullptr;
    ID3D11ShaderResourceView* m_blurBSRV = nullptr;
    int  m_blurW = 0, m_blurH = 0;
    ID3D11PixelShader*        m_blurPS = nullptr;
    ID3D11Buffer*             m_blurCB = nullptr;
    bool m_blurReady = false;
    // 毛玻璃缓存：同一代场景画面（壁纸没变）只算一次模糊
    unsigned m_sceneGen = 0;                 // 场景缓存代次（每次场景重绘 +1）
    unsigned m_blurGen = 0xFFFFFFFFu;        // 当前模糊结果对应的场景代次
    float    m_blurSpread = -1.0f;
    ID3D11Texture2D*          m_sceneCache = nullptr;      // 场景缓存（整屏壁纸）
    ID3D11ShaderResourceView* m_sceneCacheSRV = nullptr;
    bool m_sceneCacheValid = false;
    int  m_drawCalls = 0;
    long m_lastHr = 0;
};
