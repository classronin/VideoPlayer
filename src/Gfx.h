#pragma once
#include "Common.h"

struct VideoDraw {
    ID3D11Texture2D* tex = nullptr;
    UINT slice = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_NV12;
    int w = 0, h = 0;
    RECT src{};          // 源矩形（帧像素坐标）；空则取整帧
    RECT dst{};          // 客户区像素坐标的目标矩形，必须落在输出面内
    int rotation = 0;    // 0/90/180/270
};

// D3D11 设备 + flip-model 交换链 + VideoProcessor(NV12/P010→BGRA)。
// HUD 不再走 D2D：与视频共用同一块 backbuffer，由 Render2D 在自己的管线上叠加。
class Gfx {
public:
    bool Init(HWND hwnd);
    void Shutdown();

    bool Resize(UINT w, UINT h);          // 重建交换链缓冲；失败返回 false
    UINT Width()  const { return m_width; }
    UINT Height() const { return m_height; }

    ID3D11Device*        Dev() { return m_dev.Get(); }
    HWND                 Hwnd() const { return m_hwnd; }
    ID3D11DeviceContext* Ctx() { return m_ctx.Get(); }
    IDXGIFactory2*       Factory() { return m_factory.Get(); }
    IDXGISwapChain1*     Swap() { return m_swap.Get(); }
    // 当前 backbuffer 的 RTV（BeginFrame 之后有效）；Render2D 用它当绘制目标
    ID3D11RenderTargetView* Rtv() { return m_rtv; }

    void BeginFrame();                    // 取 backbuffer 并清黑
    bool DrawVideo(const VideoDraw& d);   // VideoProcessorBlt
    // 同一套 VideoProcessor 变换（含旋转）但落到一张 BGRA 离屏纹理上，返回它的 SRV。
    // 用在 H/V 翻转：视频是 NV12/P010，Render2D 没法直接采样，先由 VP 转 BGRA，
    // 再让 Render2D 交换纹素坐标贴上去（VP 自带的镜像能力要 FEATURE_CAPS_MIRROR，
    // 本机 FeatureCaps=0x1EF 没有这一位，不能指望）。
    bool BltVideoOffscreen(const VideoDraw& d, ID3D11ShaderResourceView** outSrv);
    bool Present(bool vsync);             // vsync=true 时 Present(1,0)
    void EndFrame();                      // 放掉 backbuffer 引用

    // 把一帧视频缩到指定尺寸的 NV12 纹理：整条路都在 GPU 内（VideoProcessor），不回读 CPU。
    // 帧仓存的就是它——4K 12.7MB/帧缩到 1280x720 只要 1.4MB，同样的预算能装十几倍。
    // 返回的纹理归调用方（用完 Release）；失败返回 nullptr。
    ID3D11Texture2D* ScaleNV12(ID3D11Texture2D* src, UINT slice, DXGI_FORMAT fmt,
                               int sw, int sh, int dw, int dh, int* outW = nullptr, int* outH = nullptr);
    // 解码线程与绘制线程共用同一个立即上下文：所有碰 GPU 的入口都拿这把锁。
    std::mutex& GpuLock() { return m_gpu; }

    // 以视频原始尺寸渲染一帧到离屏纹理并回读为 BGRA。
    // rotation/flip 与屏幕上的合成顺序一致（先顺时针转，再镜像），截图才和眼睛看到的一样。
    bool CaptureVideoBGRA(ID3D11Texture2D* tex, UINT slice, DXGI_FORMAT fmt,
                          int w, int h, std::vector<uint8_t>& out, int& outW, int& outH,
                          int rotation = 0, bool flipX = false, bool flipY = false);

private:
    // 共用的 Blt 实现：outLocal = 目标是离屏面（dest 改写成整张输出面）
    bool BltTo(const VideoDraw& d, ID3D11Texture2D* outTex, bool outLocal);
    bool CreateDevice();
    bool CreateSwapChain();
    bool MakeProcessor(int inW, int inH, DXGI_FORMAT fmt, UINT outW, UINT outH,
                       ComPtr<ID3D11VideoProcessorEnumerator>& en,
                       ComPtr<ID3D11VideoProcessor>& vp);
    bool EnsureProcessor(int inW, int inH, DXGI_FORMAT fmt);
    bool EnsureOffProcessor(int inW, int inH, DXGI_FORMAT fmt, UINT outW, UINT outH);
    bool EnsureScaleProcessor(int inW, int inH, DXGI_FORMAT fmt, int outW, int outH);
    bool EnsureCapture(int w, int h, DXGI_FORMAT fmt);
    void ReleaseSizedResources();

    std::mutex m_gpu;   // 立即上下文只有一份，解码线程的缩放与绘制线程的上屏必须互斥

    // 缩帧用处理器（输出 NV12 → 帧仓纹理）
    ComPtr<ID3D11VideoProcessorEnumerator> m_scEnum;
    ComPtr<ID3D11VideoProcessor>           m_scVp;
    int m_scInW = 0, m_scInH = 0, m_scOutW = 0, m_scOutH = 0;
    DXGI_FORMAT m_scFmt = DXGI_FORMAT_UNKNOWN;

    HWND m_hwnd = nullptr;
    UINT m_width = 0, m_height = 0;

    ComPtr<IDXGIFactory2>   m_factory;
    ComPtr<ID3D11Device>    m_dev;
    ComPtr<ID3D11DeviceContext> m_ctx;
    ComPtr<IDXGISwapChain1> m_swap;

    ComPtr<ID3D11VideoDevice>  m_videoDev;
    ComPtr<ID3D11VideoContext> m_videoCtx;

    // 呈现用处理器（输入尺寸/格式 + 输出=交换链尺寸）
    ComPtr<ID3D11VideoProcessorEnumerator> m_vpEnum;
    ComPtr<ID3D11VideoProcessor>           m_vp;
    int m_vpInW = 0, m_vpInH = 0;
    DXGI_FORMAT m_vpFmt = DXGI_FORMAT_UNKNOWN;
    UINT m_vpOutW = 0, m_vpOutH = 0;

    // 截图用处理器（输出=视频原始尺寸）
    ComPtr<ID3D11VideoProcessorEnumerator> m_capEnum;
    ComPtr<ID3D11VideoProcessor>           m_capVp;
    ComPtr<ID3D11Texture2D>                m_capTex;
    ComPtr<ID3D11Texture2D>                m_capStaging;
    int m_capInW = 0, m_capInH = 0;
    DXGI_FORMAT m_capFmt = DXGI_FORMAT_UNKNOWN;

    ComPtr<ID3D11Texture2D> m_backBuffer;
    ID3D11RenderTargetView* m_rtv = nullptr;   // 指向缓存里的 RTV，不持有
    bool m_inFrame = false;

    // 翻转用的离屏面（VP 的输出目标 / Render2D 的输入纹理），按可见视频尺寸复用
    ComPtr<ID3D11Texture2D>           m_offTex;
    ComPtr<ID3D11RenderTargetView>    m_offRtv;
    ComPtr<ID3D11ShaderResourceView>  m_offSrv;
    UINT m_offW = 0, m_offH = 0;
    bool EnsureOffscreen(UINT w, UINT h);
    // 离屏 Blt 用的第二套处理器：它的输出尺寸必须正好是离屏面尺寸，不能借呈现那套
    ComPtr<ID3D11VideoProcessorEnumerator> m_offEnum;
    ComPtr<ID3D11VideoProcessor>           m_offVp;
    int m_offInW = 0, m_offInH = 0;
    DXGI_FORMAT m_offFmt = DXGI_FORMAT_UNKNOWN;
    UINT m_offOutW = 0, m_offOutH = 0;

    // 每块 backbuffer 一份 RTV，只在换缓冲/改尺寸时建一次
    struct BufCache {
        IDXGISurface* key = nullptr;
        ComPtr<ID3D11RenderTargetView> rtv;
    };
    BufCache  m_bufCache[4];
    BufCache* CacheFor(IDXGISurface* surf);
    void      ClearCache();
};