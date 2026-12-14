#include "Gfx.h"
#include <d3d11_1.h>
#include <d3d11_4.h>

bool Gfx::CreateDevice() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL got{};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                   levels, 2, D3D11_SDK_VERSION,
                                   &m_dev, &got, &m_ctx);
    if (FAILED(hr)) {
        // 部分系统不支持 11_1 特性级
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                               levels + 1, 1, D3D11_SDK_VERSION,
                               &m_dev, &got, &m_ctx);
    }
    if (FAILED(hr)) return false;

    // 解码线程与渲染线程共用同一个 immediate context，交由 D3D11 内部串行化
    // （FFmpeg libavutil/hwcontext_d3d11va.c:686-689 也是这么要求的）
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(m_ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);

    m_dev.As(&m_videoDev);
    m_ctx.As(&m_videoCtx);
    return m_videoDev && m_videoCtx;
}

bool Gfx::CreateSwapChain() {
    ComPtr<IDXGIDevice> dxgiDev;
    if (FAILED(m_dev.As(&dxgiDev))) return false;
    ComPtr<IDXGIAdapter> adapter;
    dxgiDev->GetAdapter(&adapter);
    ComPtr<IDXGIFactory> f0;
    adapter->GetParent(IID_PPV_ARGS(&f0));
    if (FAILED(f0.As(&m_factory))) return false;

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    m_width  = (UINT)std::max<LONG>(1, rc.right - rc.left);
    m_height = (UINT)std::max<LONG>(1, rc.bottom - rc.top);

    DXGI_SWAP_CHAIN_DESC1 d{};
    d.Width  = m_width;
    d.Height = m_height;
    d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc = { 1, 0 };
    d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    d.BufferCount = 2;
    d.Scaling = DXGI_SCALING_NONE;   // MS DynamicDPI:231 / MPC VR DX11VideoProcessor.cpp:1810
    d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    d.AlphaMode = DXGI_ALPHA_MODE_IGNORE;

    HRESULT hr = m_factory->CreateSwapChainForHwnd(m_dev.Get(), m_hwnd, &d, nullptr, nullptr, &m_swap);
    if (FAILED(hr)) {
        d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        hr = m_factory->CreateSwapChainForHwnd(m_dev.Get(), m_hwnd, &d, nullptr, nullptr, &m_swap);
    }
    if (FAILED(hr)) {
        d.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
        d.BufferCount = 1;
        hr = m_factory->CreateSwapChainForHwnd(m_dev.Get(), m_hwnd, &d, nullptr, nullptr, &m_swap);
    }
    if (FAILED(hr)) return false;

    // MS DynamicDPI:264 / mpv d3d11_helpers.c:587：Present 不排队超过一帧
    ComPtr<IDXGIDevice1> dxgiDev1;
    if (SUCCEEDED(m_dev.As(&dxgiDev1))) dxgiDev1->SetMaximumFrameLatency(1);

    m_factory->MakeWindowAssociation(m_hwnd, DXGI_MWA_NO_ALT_ENTER);
    return true;
}

bool Gfx::Init(HWND hwnd) {
    m_hwnd = hwnd;
    if (!CreateDevice()) return false;
    if (!CreateSwapChain()) return false;
    return true;
}

void Gfx::Shutdown() {
    m_backBuffer.Reset();
    ClearCache();
    ReleaseSizedResources();
    m_swap.Reset();
    m_vp.Reset(); m_vpEnum.Reset();
    m_capVp.Reset(); m_capEnum.Reset(); m_capTex.Reset(); m_capStaging.Reset();
    m_videoCtx.Reset(); m_videoDev.Reset();
    m_ctx.Reset(); m_dev.Reset(); m_factory.Reset();
}

void Gfx::ReleaseSizedResources() {
    m_vp.Reset(); m_vpEnum.Reset();
    m_vpInW = m_vpInH = 0;
    m_vpFmt = DXGI_FORMAT_UNKNOWN;
    m_vpOutW = m_vpOutH = 0;
}

bool Gfx::Resize(UINT w, UINT h) {
    if (!m_swap || w == 0 || h == 0) return false;
    if (w == m_width && h == m_height && m_backBuffer) return true;

    m_backBuffer.Reset();
    ClearCache();                 // 缓冲要重建，旧的 RTV 必须先放掉
    m_rtv = nullptr;
    ReleaseSizedResources();

    HRESULT hr = m_swap->ResizeBuffers(0, w, h, DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr)) return false;
    m_width = w; m_height = h;
    return true;
}

void Gfx::ClearCache() {
    for (auto& c : m_bufCache) {
        c.rtv.Reset();
        c.key = nullptr;
    }
}

Gfx::BufCache* Gfx::CacheFor(IDXGISurface* surf) {
    if (!surf) return nullptr;
    for (auto& c : m_bufCache)
        if (c.key == surf) { m_rtv = c.rtv.Get(); return &c; }
    for (auto& c : m_bufCache)
        if (c.key == nullptr) { c.key = surf; m_rtv = c.rtv.Get(); return &c; }
    return nullptr;   // 4 个槽够 flip 模型的 2~3 块缓冲；溢出就退化成不缓存
}

void Gfx::BeginFrame() {
    if (!m_swap) return;
    std::lock_guard lk(m_gpu);
    if (FAILED(m_swap->GetBuffer(0, IID_PPV_ARGS(&m_backBuffer)))) return;

    ComPtr<IDXGISurface> surf;
    BufCache* c = nullptr;
    if (SUCCEEDED(m_backBuffer.As(&surf))) c = CacheFor(surf.Get());

    // 整屏清黑（视频未覆盖区域）
    if (c && !c->rtv) {
        if (FAILED(m_dev->CreateRenderTargetView(m_backBuffer.Get(), nullptr, &c->rtv)))
            return;
        m_rtv = c->rtv.Get();   // 新槽的 RTV 是这里才建的，CacheFor 里拿到的是 nullptr
    }
    ComPtr<ID3D11RenderTargetView> tmp;
    ID3D11RenderTargetView* rtv = nullptr;
    if (c) rtv = c->rtv.Get();
    else if (SUCCEEDED(m_dev->CreateRenderTargetView(m_backBuffer.Get(), nullptr, &tmp))) rtv = tmp.Get();
    if (rtv) {
        const float black[4] = { 0, 0, 0, 1 };
        m_ctx->ClearRenderTargetView(rtv, black);
    }
    m_inFrame = true;
}

// VideoProcessor 的「输出尺寸」在建枚举器时就钉死了：输出面尺寸变了必须重建，
// 否则 VP 会按声明的输出尺寸把画面缩放/错位（离屏翻转面比窗口小的时候就撞上这一条）。
bool Gfx::MakeProcessor(int inW, int inH, DXGI_FORMAT fmt, UINT outW, UINT outH,
                        ComPtr<ID3D11VideoProcessorEnumerator>& en,
                        ComPtr<ID3D11VideoProcessor>& vp) {
    en.Reset(); vp.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate  = { 60, 1 };
    cd.OutputFrameRate = { 60, 1 };
    cd.InputWidth  = (UINT)inW;
    cd.InputHeight = (UINT)inH;
    cd.OutputWidth  = outW;
    cd.OutputHeight = outH;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;

    if (FAILED(m_videoDev->CreateVideoProcessorEnumerator(&cd, &en))) return false;
    UINT sup = 0;
    if (FAILED(en->CheckVideoProcessorFormat(fmt, &sup)) ||
        !(sup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) {
        return false;
    }
    if (FAILED(m_videoDev->CreateVideoProcessor(en.Get(), 0, &vp))) return false;
    return true;
}

bool Gfx::EnsureProcessor(int inW, int inH, DXGI_FORMAT fmt) {
    if (m_vp && m_vpInW == inW && m_vpInH == inH && m_vpFmt == fmt &&
        m_vpOutW == m_width && m_vpOutH == m_height) return true;
    if (!MakeProcessor(inW, inH, fmt, m_width, m_height, m_vpEnum, m_vp)) return false;
    m_vpInW = inW; m_vpInH = inH; m_vpFmt = fmt;
    m_vpOutW = m_width; m_vpOutH = m_height;
    return true;
}

bool Gfx::EnsureOffProcessor(int inW, int inH, DXGI_FORMAT fmt, UINT outW, UINT outH) {
    if (m_offVp && m_offInW == inW && m_offInH == inH && m_offFmt == fmt &&
        m_offOutW == outW && m_offOutH == outH) return true;
    if (!MakeProcessor(inW, inH, fmt, outW, outH, m_offEnum, m_offVp)) return false;
    m_offInW = inW; m_offInH = inH; m_offFmt = fmt;
    m_offOutW = outW; m_offOutH = outH;
    return true;
}

bool Gfx::DrawVideo(const VideoDraw& d) {
    if (!m_backBuffer) return false;
    std::lock_guard lk(m_gpu);
    return BltTo(d, m_backBuffer.Get(), false);
}

// 输出目标必须是 NV12 且支持 VP 输出格式：纹理还得能当下一轮 VP 的输入，
// 所以先带 DECODER 位建（输入视图的通行做法），不被接受再退回 RT|SR。
bool Gfx::EnsureScaleProcessor(int inW, int inH, DXGI_FORMAT fmt, int outW, int outH) {
    if (m_scVp && m_scInW == inW && m_scInH == inH && m_scFmt == fmt &&
        m_scOutW == outW && m_scOutH == outH) return true;
    if (!MakeProcessor(inW, inH, fmt, (UINT)outW, (UINT)outH, m_scEnum, m_scVp)) return false;
    UINT sup = 0;
    if (FAILED(m_scEnum->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &sup)) ||
        !(sup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
        m_scEnum.Reset(); m_scVp.Reset();
        return false;
    }
    m_scInW = inW; m_scInH = inH; m_scFmt = fmt;
    m_scOutW = outW; m_scOutH = outH;
    return true;
}

// 输出纹理要先能当「VP 输出」（必须 RT），再能当下一轮的「VP 输入」（通行做法带 DECODER）。
// 两个标记能不能同挂 NV12 视驱动而定，所以两套标记都试一遍，谁成用谁。
ID3D11Texture2D* Gfx::ScaleNV12(ID3D11Texture2D* src, UINT slice, DXGI_FORMAT fmt,
                                int sw, int sh, int dw, int dh, int* outW, int* outH) {
    if (outW) *outW = dw;
    if (outH) *outH = dh;
    if (!src || !m_videoDev || !m_videoCtx || dw <= 0 || dh <= 0) return nullptr;
    std::lock_guard lk(m_gpu);
    if (!EnsureScaleProcessor(sw, sh, fmt, dw, dh)) return nullptr;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    ivd.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(m_videoDev->CreateVideoProcessorInputView(src, m_scEnum.Get(), &ivd, &inView)))
        return nullptr;

    RECT s{ 0, 0, sw, sh };
    RECT d{ 0, 0, dw, dh };
    m_videoCtx->VideoProcessorSetStreamSourceRect(m_scVp.Get(), 0, TRUE, &s);
    m_videoCtx->VideoProcessorSetStreamDestRect(m_scVp.Get(), 0, TRUE, &d);
    m_videoCtx->VideoProcessorSetOutputTargetRect(m_scVp.Get(), FALSE, nullptr);
    m_videoCtx->VideoProcessorSetStreamFrameFormat(m_scVp.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    m_videoCtx->VideoProcessorSetStreamRotation(m_scVp.Get(), 0, FALSE,
                                                D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY);

    const UINT kFlags[2] = {
        D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER,
        D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE,
    };
    for (UINT flags : kFlags) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)dw;
        td.Height = (UINT)dh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_NV12;
        td.SampleDesc = { 1, 0 };
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = flags;
        ComPtr<ID3D11Texture2D> out;
        if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &out))) continue;

        D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
        ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
        ovd.Texture2D.MipSlice = 0;
        ComPtr<ID3D11VideoProcessorOutputView> outView;
        if (FAILED(m_videoDev->CreateVideoProcessorOutputView(out.Get(), m_scEnum.Get(), &ovd, &outView)))
            continue;

        D3D11_VIDEO_PROCESSOR_STREAM st{};
        st.Enable = TRUE;
        st.OutputIndex = 0;
        st.InputFrameOrField = 0;
        st.pInputSurface = inView.Get();
        if (FAILED(m_videoCtx->VideoProcessorBlt(m_scVp.Get(), outView.Get(), 0, 1, &st)))
            continue;

        out->AddRef();
        return out.Get();
    }

    // 退路：这块显卡缩不了，就原尺寸拷一份（CopySubresourceRegion 是纯 GPU 拷贝，
    // 任何解码器纹理都吃得下）。仓变浅，但画面绝不能因为「存不进去」而黑掉。
    for (UINT flags : { (UINT)(D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_DECODER),
                        (UINT)D3D11_BIND_SHADER_RESOURCE }) {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)sw;
        td.Height = (UINT)sh;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = fmt;
        td.SampleDesc = { 1, 0 };
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = flags;
        ComPtr<ID3D11Texture2D> out;
        if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &out))) continue;
        D3D11_BOX box{ 0, 0, 0, (UINT)sw, (UINT)sh, 1 };
        m_ctx->CopySubresourceRegion(out.Get(), 0, 0, 0, 0, src, slice, &box);
        if (outW) *outW = sw;
        if (outH) *outH = sh;
        out->AddRef();
        return out.Get();
    }
    return nullptr;
}

bool Gfx::EnsureOffscreen(UINT w, UINT h) {
    if (m_offTex && m_offW == w && m_offH == h) return true;
    m_offSrv.Reset(); m_offRtv.Reset(); m_offTex.Reset();

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w; td.Height = h;
    td.MipLevels = 1; td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_offTex))) return false;
    if (FAILED(m_dev->CreateRenderTargetView(m_offTex.Get(), nullptr, &m_offRtv))) return false;
    if (FAILED(m_dev->CreateShaderResourceView(m_offTex.Get(), nullptr, &m_offSrv))) return false;
    m_offW = w; m_offH = h;
    return true;
}

bool Gfx::BltVideoOffscreen(const VideoDraw& d, ID3D11ShaderResourceView** outSrv) {
    if (!outSrv) return false;
    *outSrv = nullptr;
    std::lock_guard lk(m_gpu);
    RECT dst = d.dst;
    const UINT w = (UINT)std::max(1L, dst.right - dst.left);
    const UINT h = (UINT)std::max(1L, dst.bottom - dst.top);
    if (!EnsureOffscreen(w, h)) return false;
    if (!BltTo(d, m_offTex.Get(), true)) return false;
    *outSrv = m_offSrv.Get();
    return true;
}

// outLocal = 目标是离屏面：dest 矩形改写成整张离屏面，画面按 src 裁出来的部分铺满它
bool Gfx::BltTo(const VideoDraw& d, ID3D11Texture2D* outTex, bool outLocal) {
    if (!outTex || !d.tex) return false;

    D3D11_TEXTURE2D_DESC otd{};
    outTex->GetDesc(&otd);
    ID3D11VideoProcessorEnumerator* en = nullptr;
    ID3D11VideoProcessor* vp = nullptr;
    if (outLocal) {
        if (!EnsureOffProcessor(d.w, d.h, d.fmt, otd.Width, otd.Height)) return false;
        en = m_offEnum.Get(); vp = m_offVp.Get();
    } else {
        if (!EnsureProcessor(d.w, d.h, d.fmt)) return false;
        en = m_vpEnum.Get(); vp = m_vp.Get();
    }

    // 输入视图带 ArraySlice（MPC VR D3D11VP.cpp:502-505 同形）
    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    ivd.Texture2D.ArraySlice = d.slice;
    ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(m_videoDev->CreateVideoProcessorInputView(d.tex, en, &ivd, &inView)))
        return false;

    // 输出视图每帧重建（MPC VR D3D11VP.cpp:930）
    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    ComPtr<ID3D11VideoProcessorOutputView> outView;
    if (FAILED(m_videoDev->CreateVideoProcessorOutputView(outTex, en, &ovd,
                                                          &outView))) {
        return false;
    }

    RECT src = d.src;
    if (src.right <= src.left || src.bottom <= src.top) src = RECT{ 0, 0, d.w, d.h };
    RECT dst = d.dst;
    if (dst.right <= dst.left || dst.bottom <= dst.top) return false;
    if (outLocal) dst = RECT{ 0, 0, dst.right - dst.left, dst.bottom - dst.top };

    m_videoCtx->VideoProcessorSetStreamSourceRect(vp, 0, TRUE, &src);
    m_videoCtx->VideoProcessorSetStreamDestRect(vp, 0, TRUE, &dst);
    m_videoCtx->VideoProcessorSetOutputTargetRect(vp, FALSE, nullptr);
    m_videoCtx->VideoProcessorSetStreamFrameFormat(vp, 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
    if (d.rotation == 90 || d.rotation == 180 || d.rotation == 270) {
        m_videoCtx->VideoProcessorSetStreamRotation(vp, 0, TRUE,
            (D3D11_VIDEO_PROCESSOR_ROTATION)(d.rotation / 90));
    } else {
        m_videoCtx->VideoProcessorSetStreamRotation(vp, 0, FALSE,
            D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY);
    }
    D3D11_VIDEO_PROCESSOR_STREAM s{};
    s.Enable = TRUE;
    s.OutputIndex = 0;
    s.InputFrameOrField = 0;
    s.PastFrames = 0;
    s.FutureFrames = 0;
    s.ppPastSurfaces = nullptr;
    s.ppFutureSurfaces = nullptr;
    s.pInputSurface = inView.Get();

    HRESULT hr = m_videoCtx->VideoProcessorBlt(vp, outView.Get(), 0, 1, &s);
    return SUCCEEDED(hr);
}

bool Gfx::Present(bool vsync) {
    if (!m_swap) return false;
    return SUCCEEDED(m_swap->Present(vsync ? 1u : 0u, 0));
}

void Gfx::EndFrame() {
    m_backBuffer.Reset();
    m_rtv = nullptr;
    m_inFrame = false;
}

bool Gfx::EnsureCapture(int w, int h, DXGI_FORMAT fmt) {
    if (m_capTex && m_capInW == w && m_capInH == h && m_capFmt == fmt) return true;

    m_capVp.Reset(); m_capEnum.Reset(); m_capTex.Reset(); m_capStaging.Reset();

    D3D11_VIDEO_PROCESSOR_CONTENT_DESC cd{};
    cd.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    cd.InputFrameRate  = { 60, 1 };
    cd.OutputFrameRate = { 60, 1 };
    cd.InputWidth  = (UINT)w;
    cd.InputHeight = (UINT)h;
    cd.OutputWidth  = (UINT)w;
    cd.OutputHeight = (UINT)h;
    cd.Usage = D3D11_VIDEO_USAGE_PLAYBACK_NORMAL;
    if (FAILED(m_videoDev->CreateVideoProcessorEnumerator(&cd, &m_capEnum))) return false;

    UINT sup = 0;
    if (FAILED(m_capEnum->CheckVideoProcessorFormat(fmt, &sup)) ||
        !(sup & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT)) return false;
    if (FAILED(m_videoDev->CreateVideoProcessor(m_capEnum.Get(), 0, &m_capVp))) return false;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_capTex))) return false;

    td.Usage = D3D11_USAGE_STAGING;
    td.BindFlags = 0;
    td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(m_dev->CreateTexture2D(&td, nullptr, &m_capStaging))) return false;

    m_capInW = w; m_capInH = h; m_capFmt = fmt;
    return true;
}

// 截图要跟屏幕一致：屏幕上是「先按 rotation 顺时针转，再按 H/V 镜像」（与 DrawVideo /
// BltVideoOffscreen 的合成顺序相同），所以这里在 CPU 上做同样两步。
// 一张 1080p 约 8MB，转一次几毫秒，只在按 F12 时发生，不值得为它建第二套 VP 管线。
static void RotateFlipBGRA(std::vector<uint8_t>& buf, int& w, int& h, int rotation,
                           bool flipX, bool flipY) {
    const int rot = ((rotation % 360) + 360) % 360;
    if (rot || flipX || flipY) {
        const int sw = w, sh = h;
        const int dw = (rot == 90 || rot == 270) ? sh : sw;
        const int dh = (rot == 90 || rot == 270) ? sw : sh;
        std::vector<uint8_t> dst((size_t)dw * dh * 4);
        for (int y = 0; y < dh; ++y) {
            for (int x = 0; x < dw; ++x) {
                // 先镜像（在成品坐标里翻），再按旋转反查源像素 —— 与屏幕合成顺序一致
                const int x2 = flipX ? dw - 1 - x : x;
                const int y2 = flipY ? dh - 1 - y : y;
                int sx = x2, sy = y2;
                if (rot == 90)       { sx = y2;          sy = sh - 1 - x2; }
                else if (rot == 180) { sx = sw - 1 - x2; sy = sh - 1 - y2; }
                else if (rot == 270) { sx = sw - 1 - y2; sy = x2; }
                memcpy(dst.data() + ((size_t)y * dw + x) * 4,
                       buf.data() + ((size_t)sy * sw + sx) * 4, 4);
            }
        }
        buf.swap(dst);
        w = dw;
        h = dh;
    }
}

bool Gfx::CaptureVideoBGRA(ID3D11Texture2D* tex, UINT slice, DXGI_FORMAT fmt,
                           int w, int h, std::vector<uint8_t>& out, int& outW, int& outH,
                           int rotation, bool flipX, bool flipY) {
    std::lock_guard lk(m_gpu);
    if (!tex || w <= 0 || h <= 0) return false;
    if (!EnsureCapture(w, h, fmt)) return false;

    D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC ivd{};
    ivd.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
    ivd.Texture2D.MipSlice = 0;
    ivd.Texture2D.ArraySlice = slice;
    ComPtr<ID3D11VideoProcessorInputView> inView;
    if (FAILED(m_videoDev->CreateVideoProcessorInputView(tex, m_capEnum.Get(), &ivd, &inView)))
        return false;

    D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC ovd{};
    ovd.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
    ovd.Texture2D.MipSlice = 0;
    ComPtr<ID3D11VideoProcessorOutputView> outView;
    if (FAILED(m_videoDev->CreateVideoProcessorOutputView(m_capTex.Get(), m_capEnum.Get(), &ovd,
                                                          &outView))) return false;

    RECT src{ 0, 0, w, h };
    RECT dst{ 0, 0, w, h };
    m_videoCtx->VideoProcessorSetStreamSourceRect(m_capVp.Get(), 0, TRUE, &src);
    m_videoCtx->VideoProcessorSetStreamDestRect(m_capVp.Get(), 0, TRUE, &dst);
    m_videoCtx->VideoProcessorSetOutputTargetRect(m_capVp.Get(), FALSE, nullptr);
    m_videoCtx->VideoProcessorSetStreamRotation(m_capVp.Get(), 0, FALSE,
        D3D11_VIDEO_PROCESSOR_ROTATION_IDENTITY);

    D3D11_VIDEO_PROCESSOR_STREAM s{};
    s.Enable = TRUE;
    s.pInputSurface = inView.Get();
    if (FAILED(m_videoCtx->VideoProcessorBlt(m_capVp.Get(), outView.Get(), 0, 1, &s)))
        return false;

    m_ctx->CopyResource(m_capStaging.Get(), m_capTex.Get());

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(m_ctx->Map(m_capStaging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) {
        memcpy(out.data() + (size_t)y * w * 4,
               (const uint8_t*)m.pData + (size_t)y * m.RowPitch,
               (size_t)w * 4);
    }
    m_ctx->Unmap(m_capStaging.Get(), 0);
    RotateFlipBGRA(out, w, h, rotation, flipX, flipY);
    outW = w; outH = h;
    return true;
}


