#include "App.h"
#include "Util.h"
#include "Shot.h"

#include <commdlg.h>
#include <dwmapi.h>
#include <imm.h>

extern "C" {
#include "libavutil/hwcontext.h"
}

static constexpr UINT WM_APP_ADVANCE = WM_APP + 1;
static constexpr UINT WM_APP_OPEN_FAIL = WM_APP + 2;   // 异步开片失败：渲染线程发现 → UI 线程弹框

// 标题栏跟视图一个色：系统默认标题栏是白底黑字，和视图背景（btheme::window_back 0x1d1d1d）打架。
// 本机是 Win10 21H2（19044）：DWMWA_CAPTION_COLOR/TEXT_COLOR 是 Win11 才有（返回 E_INVALIDARG），
// 能用的只有 DWMWA_USE_IMMERSIVE_DARK_MODE —— 深色底 + 白字 + 白图标，与视图背景几乎同色。
static void ApplyDarkCaption(HWND hwnd) {
    BOOL dark = TRUE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE（20H1 起），19 = 1809 的旧编号
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
}

// 同目录外挂字幕：语义照 mpv player/external_files.c:136-168——
// 后缀在 sub_auto_exts 里（options.c:1124-1145，这里只取能渲染的文本字幕），
// 文件名主干完全同名 prio 32，同名 + 分隔符后接语言/标签 prio 4，包含片名 prio 2，取最高。
static bool IsTextSubExt(const std::wstring& ext) {
    static const wchar_t* kExts[] = { L".ass", L".ssa", L".srt", L".vtt", L".sub", L".smi", L".sbv" };
    for (const wchar_t* e : kExts)
        if (_wcsicmp(ext.c_str(), e) == 0) return true;
    return false;
}

static std::wstring FindSidecarSub(const std::wstring& media) {
    const std::wstring dir  = DirOf(media);
    const std::wstring stem = StemOf(media);
    if (dir.empty() || stem.empty()) return {};
    WIN32_FIND_DATAW fd{};
    // 只列「以片名开头」的那些：外挂字幕的名字必然以片名打头（同名、片名.zh、片名_1）。
    // 以前扫整个目录（"*"），收藏目录几千个文件时这一步要遍历一遍才轮到换片；
    // 现在 FindFirstFile 自己就按前缀过滤，主目录再大也只回几条。
    HANDLE h = FindFirstFileW((dir + L"\\" + stem + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring best;
    int bestPrio = 0;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const std::wstring name = fd.cFileName;
        const std::wstring ext  = ExtOf(name);
        if (!IsTextSubExt(ext)) continue;
        const std::wstring s = name.substr(0, name.size() - ext.size());
        int prio = 0;
        if (_wcsicmp(s.c_str(), stem.c_str()) == 0) {
            prio = 32;
        } else if (s.size() > stem.size() && _wcsnicmp(s.c_str(), stem.c_str(), stem.size()) == 0) {
            const wchar_t sep = s[stem.size()];
            if (sep == L'.' || sep == L'_' || sep == L' ' || sep == L'-') prio = 4;
        } else if (s.find(stem) != std::wstring::npos) {
            prio = 2;
        }
        if (prio > bestPrio) { bestPrio = prio; best = dir + L"\\" + name; }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return best;
}

static void EnableDpiAwareness() {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

LRESULT CALLBACK App::WndProcStatic(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    App* self = (App*)GetWindowLongPtrW(hwnd, GWLP_USERDATA);
    if (msg == WM_NCCREATE) {
        auto* cs = (CREATESTRUCTW*)lp;
        self = (App*)cs->lpCreateParams;
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, (LONG_PTR)self);
        if (self) self->m_hwnd = hwnd;
    }
    if (self) return self->Handle(hwnd, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool App::CreateMainWindow(HINSTANCE hInst) {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = WndProcStatic;
    wc.hInstance = hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    // 背景刷子：类背景留空 + 不擦背景，客户区在首帧到来前是"未定义"（往往是白）。
    // 用纯黑库存刷子做底，即使系统提前擦一次也是黑的，不是白的。
    wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
    wc.lpszClassName = L"VideoPlayerMain";
    // 标题栏左上角与任务栏用 VideoPlayer.rc 里编进 exe 的同一份图标（资源 ID 1）
    wc.hIcon = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                 GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), 0);
    if (!wc.hIcon) wc.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
    if (!wc.hIconSm) wc.hIconSm = LoadIconW(nullptr, IDI_APPLICATION);
    RegisterClassExW(&wc);

    m_hwnd = CreateWindowExW(0, L"VideoPlayerMain", L"VideoPlayer - ClassRonin",
                             WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                             1280, 720, nullptr, nullptr, hInst, this);
    if (!m_hwnd) return false;
    ApplyDarkCaption(m_hwnd);   // 深色标题栏：跟视图背景一个色、标题白字
    // 默认尺寸按客户区 1280x720 算（比例锁锁的是客户区，默认值也得用同一把尺子）
    SetClientSizeKeepingCenter(1280, 720);
    // 摘掉窗口的输入法上下文：中文输入法激活时空格会被当作上屏键吞掉，
    // 播放器的空格是"暂停"。（mpv 同做法：w32_common.c:1264-1273 ImmAssociateContext(win, NULL)）
    ImmAssociateContext(m_hwnd, nullptr);
    DragAcceptFiles(m_hwnd, TRUE);
    // 提权运行时（UIPI）资源管理器（中完整性）发来的拖放会被直接丢掉，且没有任何提示。
    // 显式放行这三条：WM_DROPFILES = 拖文件、WM_COPYDATA 与 WM_COPYGLOBALDATA = 拖放取路径/数据。
    ChangeWindowMessageFilterEx(m_hwnd, WM_DROPFILES, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(m_hwnd, WM_COPYDATA, MSGFLT_ALLOW, nullptr);
    ChangeWindowMessageFilterEx(m_hwnd, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, nullptr);
    return true;
}

// 定义在下方（FrameExtents 旁边）；这里先声明，因为启动恢复与关窗保存都要用
static void AdjustRectByFrame(HWND hwnd, RECT& r, bool clientToWindow);
static bool ClientRectOnScreen(HWND hwnd, RECT& r);

void App::ApplyWindowPlacement() {
    // [window] 两个开关：
    //   restore_size=0（默认）普通窗口固定 1280x720；1 = 用 ini 记的宽高
    //   restore_pos =1（默认）位置沿用 ini 记的左上角，超出显示器就贴到工作区边上；0 = 居中（主显示器工作区）
    // 最大化/全屏不受这两个开关影响，各看 maximized / fullscreen。
    // DWM 不可见缩放边：Win10/11 给标准窗口外框裹着一圈看不见的边（左右下约 7px @100%，顶 0）。
    // 贴边要让「看得见的矩形」贴工作区，所以先把这圈厚度量出来：live 量 DWM 可见外框，
    // 量不到（隐藏/未合成）就退回系统度量（SM_CXPADDEDBORDER + SM_CXFIXEDFRAME）。
    int invL = 0, invT = 0, invR = 0, invB = 0;
    {
        using DwmFn = HRESULT(WINAPI*)(HWND, DWORD, PVOID, DWORD);
        static const DwmFn dwm = []() -> DwmFn {
            HMODULE m = LoadLibraryW(L"dwmapi.dll");
            return m ? (DwmFn)GetProcAddress(m, "DwmGetWindowAttribute") : nullptr;
        }();
        RECT wr{}, vb{};
        if (dwm && SUCCEEDED(dwm(m_hwnd, 9 /* DWMWA_EXTENDED_FRAME_BOUNDS */, &vb, sizeof(vb))) &&
            GetWindowRect(m_hwnd, &wr)) {
            invL = vb.left - wr.left;
            invT = vb.top - wr.top;
            invR = wr.right - vb.right;
            invB = wr.bottom - vb.bottom;
        }
        if (invL < 0 || invL > 64 || invR < 0 || invR > 64 || invB < 0 || invB > 64 || invT < 0 || invT > 64)
            invL = invT = invR = invB = 0;
        if (invL == 0 && invR == 0 && invB == 0) {
            const UINT dpi = GetDpiForWindow(m_hwnd);
            const int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
            const int fx  = GetSystemMetricsForDpi(SM_CXFIXEDFRAME, dpi);
            invL = invR = invB = pad + fx;   // 4 + 3 = 7 @100%
        }
    }
    RECT saved{};
    bool haveSize = false;
    if (m_cfg.hasRect) {
        saved = m_cfg.rect;
        if (!m_cfg.restoreSize) {
            saved.right  = saved.left + 1280;
            saved.bottom = saved.top + 720;
        }
        haveSize = true;
    }
    bool usable = false;
    if (m_cfg.restorePos) {
        usable = haveSize;
    } else {
        // 居中：主显示器工作区中央（不管 ini 有没有记位置）
        const int w = haveSize ? (int)(saved.right - saved.left) : 1280;
        const int h = haveSize ? (int)(saved.bottom - saved.top) : 720;
        POINT zero{ 0, 0 };
        HMONITOR mon = MonitorFromPoint(zero, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        if (mon && GetMonitorInfoW(mon, &mi)) {
            const int wl = mi.rcWork.left, wt = mi.rcWork.top;
            const int ww = mi.rcWork.right - wl, wh = mi.rcWork.bottom - wt;
            const int l = wl + std::max(0, (ww - w) / 2);
            const int t = wt + std::max(0, (wh - h) / 2);
            saved = RECT{ l, t, l + w, t + h };
            usable = true;
        }
    }
    if (usable) {
        WINDOWPLACEMENT wp{ sizeof(wp) };
        GetWindowPlacement(m_hwnd, &wp);
        // ini 里存的一律是客户区（画面区）。窗口此刻是标准有边框窗口，
        // 先换算成外框再交给 SetWindowPlacement，否则恢复出来的客户区小一圈。
        RECT target = saved;
        AdjustRectByFrame(m_hwnd, target, true);
        // 智能贴边按「外框」夹：工作区边缘就是整扇窗（含标题栏/边框）的边，
        // 所以贴到顶时标题栏完整可见，不会被工作区上沿吃掉一截。
        HMONITOR mon = MonitorFromRect(&target, MONITOR_DEFAULTTONEAREST);
        MONITORINFO mi{ sizeof(mi) };
        if (mon && GetMonitorInfoW(mon, &mi)) {
            const int w = target.right - target.left, h = target.bottom - target.top;
            const int wl = mi.rcWork.left, wt = mi.rcWork.top;
            const int ww = mi.rcWork.right - wl, wh = mi.rcWork.bottom - wt;
            const int l = (w >= ww) ? wl - invL : std::clamp((int)target.left, wl - invL, wl + ww - w + invR);
            const int t = (h >= wh) ? wt - invT : std::clamp((int)target.top, wt - invT, wt + wh - h + invB);
            target = RECT{ l, t, l + w, t + h };
        }
        wp.rcNormalPosition = target;
        wp.showCmd = m_cfg.maximized ? SW_SHOWMAXIMIZED : SW_SHOWNORMAL;
        SetWindowPlacement(m_hwnd, &wp);
        m_frameW = (int)(saved.right - saved.left);
        m_frameH = (int)(saved.bottom - saved.top);
    }
    ShowWindow(m_hwnd, (usable && m_cfg.maximized) ? SW_SHOWMAXIMIZED : SW_SHOW);
    SyncFrameFromClient();   // 没 ini 时是上面的 1280×720；最大化时里面会跳过
    // ini 里记着全屏：摆好窗口再切，切的时候正好把"还原态"记成 ini 里的那份。
    if (m_cfg.fullscreen) ToggleFullscreen();
}

int App::Run(HINSTANCE hInst, const std::wstring& openPath, unsigned long long t0) {
    if (t0 == 0) t0 = GetTickCount64();
    m_t0 = t0;   // 渲染线程也要这个零点（记 ms_video：mpv 第一格真上屏的时刻）
    auto msSince = [t0] { return (int)(GetTickCount64() - t0); };
    EnableDpiAwareness();
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    m_cfg.Load();
    m_db.Open();   // 打不开就降级（什么也不记），不能因此让程序起不来
    if (!CreateMainWindow(hInst)) return 1;
    if (!m_gfx.Init(m_hwnd)) {
        MessageBoxW(m_hwnd, L"D3D11 初始化失败", L"VideoPlayer", MB_ICONERROR);
        return 1;
    }
    if (m_cfg.diagStartup) m_cfg.msGfx = msSince();
    m_audio.Init();
    m_dpi = (float)GetDpiForWindow(m_hwnd);

    // ini 里的开关：循环/静音在建好音频之后套上，避免和默认值打架
    m_loop = m_cfg.loop;
    m_muted = m_cfg.muted;
    m_hudHidden = m_cfg.hudHidden;   // 底栏隐藏状态跟着 ini 走（极客风俗：关掉就关掉）
    m_subPx = m_cfg.subPx;
    m_subShift = m_cfg.subShift;
    m_player.SetMuted(m_muted);
    m_player.SetLoop(m_loop);      // ini 里的 loop 要真的交给 mpv，光在 App 里记一个 bool 不循环
    m_audio.SetMuted(m_muted);

    RECT rc{};
    GetClientRect(m_hwnd, &rc);
    m_gfx.Resize((UINT)rc.right, (UINT)rc.bottom);

    // Render2D 接在 Gfx 的设备与交换链上：视频和 HUD 用同一块 backbuffer
    m_gfx.BeginFrame();
    m_r2dReady = m_r2d.init_ex(m_gfx.Dev(), m_gfx.Ctx(), m_gfx.Swap(), m_gfx.Rtv(),
                               (int)(rc.right - rc.left), (int)(rc.bottom - rc.top));
    m_gfx.EndFrame();
    if (!m_r2dReady) {
        MessageBoxW(m_hwnd, m_r2d.fail_reason().c_str(), L"VideoPlayer", MB_ICONERROR);
        return 1;
    }
    m_hud.Init(&m_r2d);

    // 先把引擎立起来再进消息循环：mpv 起不来（缺后端/缺 DLL/设备不支持）当场报，
    // 不要等到用户双击一个视频才发现"什么都没发生"。
    if (!m_player.PreInit(&m_gfx)) {
        std::wstring msg = L"mpv 引擎初始化失败";
        const std::string e = m_player.LastError();
        if (!e.empty()) msg += L"\n\n" + Utf8ToWide(e);
        MessageBoxW(m_hwnd, msg.c_str(), L"VideoPlayer", MB_ICONERROR);
        return 1;
    }
    if (m_cfg.diagStartup) m_cfg.msMpv = msSince();

    // 双击视频文件（"打开方式"里选本项目）时，命令行第一个参数就是文件。
    // 【顺序要紧】必须先发 loadfile、再起渲染线程、最后才显示窗口：
    // 原来这步在窗口已可见之后，用户看到的就是"窗口先黑着脸站一秒，画面才出现"。
    // 现在加载和首帧并行，窗口等首帧那一趟（下面 600ms 上限）基本能等到画面。
    if (!openPath.empty() && GetFileAttributesW(openPath.c_str()) != INVALID_FILE_ATTRIBUTES)
        OpenPath(openPath);   // 带片启动也保持 1280x720：适配只由手动拖四边/四角触发

    StartRender();

    // 白闪的根：窗口先显示、首帧后到，客户区中间那一小段露出系统给的空底（白）。
    // 这里先等渲染线程把第一帧真正 Present 进交换链，再显示窗口。
    // 上限放到 600ms：有片时这一趟正好等到 mpv 的首帧，窗口一出现就是画面，
    // 不再"黑底站一秒"；纯启动（没有片）第一帧是 HUD，16ms 量级就到，不耽误。
    for (int i = 0; i < 300 && !m_presented; ++i) Sleep(2);
    if (m_cfg.diagStartup) m_cfg.msFirst = msSince();

    ApplyWindowPlacement();   // 恢复上次的矩形/最大化，再显示
    SetWindowPos(m_hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    SetForegroundWindow(m_hwnd);
    if (m_cfg.diagStartup) {
        m_cfg.msTotal = msSince();
        m_cfg.Save();   // 四个毫秒数写回 ini（[diag] 段），用户看一眼就能定位是哪一段慢
    }

    RegisterOpenWith();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    StopRender();
    m_player.Close();
    m_audio.Shutdown();
    m_hud.Shutdown();
    m_r2d.shutdown();
    m_gfx.Shutdown();
    CoUninitialize();
    return 0;
}

void App::StartRender() {
    m_renderQuit = false;
    m_render = std::thread([this] { RenderLoop(); });
}

void App::StopRender() {
    m_renderQuit = true;
    if (m_render.joinable()) m_render.join();
}

double App::ViewSpan() const {
    double dur = m_player.Duration();
    // 换片空窗/新片首帧未到：mpv 的 duration 还是 0，但 HUD 的 st.dur 已经回落到库里的缓存时长。
    // 这里若直接返回 1.0，时间轴会在换片中途短暂变成"1 秒钟的视窗"（一格一帧、只有 fps 格），
    // 等真实时长到了再跳回全片帧数——用户看到的"中间帧格数不一样"就是这条。视窗必须和 st.dur 同源。
    if (dur <= 0.0) dur = m_openCacheDur.load();
    if (dur <= 0.0) return 1.0;
    // 时间轴缩放倍率：1 = 全片铺满宽度；>1 = 只显示其中一段（滚轮在进度条上缩放）
    return dur / std::max(1.0, m_stretch.load());
}

// 侧边翻页箭头矩形：160×160·dpi，距左右边 50·dpi，画布（底栏以上）垂直居中。
// 与 Hud::DrawSideArrows 的几何必须一致（命中区和画出来的是同一块）。
HudRect App::SideArrowRect(int side) const {
    const float d = m_dpi / 96.0f;
    HudLayout L = m_hud.Compute((float)m_gfx.Width(), (float)m_gfx.Height(), d);
    const float sz = 160.0f * d, margin = 50.0f * d;
    const float top = std::round((L.bar.top - sz) * 0.5f);
    const float left = (side < 0) ? margin : ((float)m_gfx.Width() - margin - sz);
    return HudRect(left, top, left + sz, top + sz);
}
HudLayout App::LayoutForHit() {
    if (m_hudHidden) return HudLayout{};   // 底栏隐起来就等于不存在：那块地方归画面（可拖窗、可缩放）
    return m_hud.Compute((float)m_gfx.Width(), (float)m_gfx.Height(), m_dpi / 96.0f);
}

double App::OpenFps() const {
    const double f = m_player.Fps();
    if (f > 1.0) return f;
    if (m_curRec.hasMeta && m_curRec.fps > 1.0) return m_curRec.fps;
    return 0.0;
}

double App::TimeAtX(float x) {
    HudLayout L = LayoutForHit();
    double dur = m_player.Duration();
    if (!L.valid || dur <= 0) return 0;
    float w = L.track.right - L.track.left;
    if (w <= 0) return 0;
    double f = std::clamp((double)(x - L.track.left) / w, 0.0, 1.0);
    return m_viewStart + f * ViewSpan();
}

// 时间轴缩放：以光标所在时刻为锚点，把可视窗口拉长/缩短（两端始终锁在片头/片尾内）。
void App::SetStretch(double s, float anchorX) {
    double dur = m_player.Duration();
    if (dur <= 0) return;
    if (s <= 0.0) return;
    StretchToSpan(dur / s, anchorX);
}

// 缩放核心：把可视跨度直接设成 span 秒，anchorX 那一格的时刻在屏幕上不动。
// 视窗两端 clamp 在 [0, dur] 内（同 Blender view2d 的 V2D_KEEPTOT_BOUNDS），所以片头/片尾
// 永远不会被拉出空白，也不会被截断。
void App::StretchToSpan(double span, float anchorX) {
    double dur = m_player.Duration();
    if (dur <= 0) return;
    HudLayout L = LayoutForHit();
    if (!L.valid) return;
    float w = L.track.right - L.track.left;
    if (w <= 0) return;

    // 最深保留 [seek] max_frames 帧（默认 60）：任何长度的片子都能缩到「一格 = 一帧」
    const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
    const double mf = (double)std::clamp(m_cfg.seekMaxFrames, 2, 500);
    const double maxNs = std::clamp(dur * fps / mf, 1.0, 100000.0);
    const double minSpan = std::max(dur / maxNs, 1e-3);

    const double oldSpan = ViewSpan();
    double f = std::clamp((double)(anchorX - L.track.left) / w, 0.0, 1.0);
    double tAnchor = m_viewStart + f * oldSpan;

    span = std::clamp(span, minSpan, dur);
    m_viewStart = std::clamp(tAnchor - f * span, 0.0, std::max(0.0, dur - span));
    m_stretch = dur / span;
    m_zoomT = GetTickCount64();
    m_dirty = true;
}

void App::ResetTimeline() {
    if (m_stretch <= 1.0 && m_viewStart == 0.0) return;
    m_stretch = 1.0;
    m_viewStart = 0.0;
    m_dirty = true;
}

void App::ApplyZoom(float factor, float ax, float ay) {
    if (!m_player.Opened()) return;   // 没有视频源 = 没有画面可缩放，滚轮一律不接
    float k0 = m_k;
    // 下限不是 1.0：k=1 是「适配窗口」，而「实际尺寸」（1 视频像素 = 1 屏幕像素）在
    // 窗口比视频大时是 k = 1/s < 1。所以下限取 min(1, 1/s)——跟 Photoshop 那条一样，
    // 允许缩到 100% 为止，再小就只是把画面缩成邮票，没有意义。
    const double s = FitScale();
    const float kMin = (s > 0.0) ? (std::min)(1.0f, (float)(1.0 / s)) : 1.0f;
    const float kMax = (s > 0.0) ? (std::max)(8.0f, (float)(1.0 / s)) : 8.0f;
    float k1 = std::clamp(k0 * factor, kMin, kMax);
    if (k1 == k0) return;
    if (k1 <= kMin + 1e-6f) {
        m_k = kMin;
        m_ox = 0.0f;
        m_oy = 0.0f;
        m_dirty = true;
        return;
    }
    const RECT cv = CanvasRect();
    float W = (float)(cv.right - cv.left), H = (float)(cv.bottom - cv.top);
    float cx = W * 0.5f + m_ox;
    float cy = H * 0.5f + m_oy;
    float ncx = ax + (cx - ax) * (k1 / k0);
    float ncy = ay + (cy - ay) * (k1 / k0);
    m_ox = ncx - W * 0.5f;
    m_oy = ncy - H * 0.5f;
    m_k = k1;
    ClampPan();
    m_dirty = true;
}

// 「打开方式」注册：只写 HKCU，不接管系统默认关联、不需要管理员。
// 值没变就不写，避免每次启动都摸一遍注册表。
static void RegWriteIfChanged(const std::wstring& sub, const wchar_t* name, const std::wstring& data) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, nullptr, 0,
                        KEY_SET_VALUE | KEY_QUERY_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS)
        return;
    wchar_t old[2048]{};
    DWORD cb = sizeof(old), type = 0;
    bool same = RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)old, &cb) == ERROR_SUCCESS &&
                type == REG_SZ && data == old;
    if (!same) {
        RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)data.c_str(),
                       (DWORD)((data.size() + 1) * sizeof(wchar_t)));
    }
    RegCloseKey(k);
}

static std::wstring RegReadString(const std::wstring& sub, const wchar_t* name) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, sub.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS)
        return {};
    wchar_t buf[2048]{};
    DWORD cb = sizeof(buf), type = 0;
    std::wstring out;
    if (RegQueryValueExW(k, name, nullptr, &type, (LPBYTE)buf, &cb) == ERROR_SUCCESS &&
        type == REG_SZ)
        out = buf;
    RegCloseKey(k);
    return out;
}

// 从 "\"C:\a\b\VideoPlayer.exe\" \"%1\"" 里取出 C:\a\b\VideoPlayer.exe
static std::wstring CommandExePath(const std::wstring& cmd) {
    size_t a = cmd.find(L'"');
    if (a != std::wstring::npos) {
        size_t b = cmd.find(L'"', a + 1);
        if (b != std::wstring::npos && b > a + 1) return cmd.substr(a + 1, b - a - 1);
    }
    size_t sp = cmd.find(L' ');
    return cmd.substr(0, sp == std::wstring::npos ? cmd.size() : sp);
}

void App::RegisterOpenWith() {
    wchar_t exe[MAX_PATH * 2]{};
    if (!GetModuleFileNameW(nullptr, exe, (DWORD)(sizeof(exe) / sizeof(exe[0])))) return;

    const std::wstring base = L"Software\\Classes\\Applications\\VideoPlayer.exe";
    const std::wstring cmd  = L"\"" + std::wstring(exe) + L"\" \"%1\"";

    // Windows 用「exe 文件名」索引打开方式（Applications\VideoPlayer.exe），不是完整路径：
    // 两份同名的 VideoPlayer.exe（比如 E:\Apps 里装的那份和 build\Release 里编的那份）
    // 共用同一个键，谁后启动谁把 command 改成自己。规则定成「已登记的那份还在磁盘上就不抢」，
    // 这样开发用的拷贝不会把用户装好的那份顶掉；反过来，装的那份被移走/删除后，
    // 路径失效，下一次启动的实例就能接管。
    const std::wstring owner = RegReadString(base + L"\\shell\\open\\command", nullptr);
    if (!owner.empty() && owner != cmd) {
        const std::wstring ownerExe = CommandExePath(owner);
        if (!ownerExe.empty() &&
            GetFileAttributesW(ownerExe.c_str()) != INVALID_FILE_ATTRIBUTES)
            return;
    }

    RegWriteIfChanged(base, nullptr, L"VideoPlayer");
    RegWriteIfChanged(base, L"FriendlyAppName", L"VideoPlayer - ClassRonin");
    RegWriteIfChanged(base + L"\\DefaultIcon", nullptr, std::wstring(exe) + L",0");
    RegWriteIfChanged(base + L"\\shell\\open\\command", nullptr, cmd);

    // SupportedTypes = 这个应用"能开"的类型（属性→打开方式→更改 靠它列出来）；
    // OpenWithList = 右键「打开方式」子菜单里直接出现一项。
    for (const auto& ext : VideoExtList()) {
        RegWriteIfChanged(base + L"\\SupportedTypes\\" + ext, nullptr, L"");
        RegWriteIfChanged(L"Software\\Classes\\" + ext + L"\\OpenWithList\\VideoPlayer.exe",
                          nullptr, L"");
    }
}

// 同一时刻几个实例一起关：串行化「读 ini → 改自己那几行 → 写回」，不然后写的会读到旧内容。
static const wchar_t* kSaveLock = L"Local\\VideoPlayer.SaveLock";

void App::SaveSettingsIfLast() {
    // 「最后一个实例才写」的闸门已经拆了：它会静默吞掉一次关闭（另一个实例或残留句柄在，
    // 就一个字都不落盘，用户看到的就是"关了 exe 却没保存 ini"，而且无从判断）。
    // 现在每次干净关闭都写，谁最后关谁的值生效——多实例并存也只会覆盖成自己那份，不会丢状态。
    // 唯一还要防的是两个实例同时写同一个文件：留一把写锁把「读—改—写」串起来。
    HANDLE lock = CreateMutexW(nullptr, FALSE, kSaveLock);
    if (!lock) { m_cfg.Save(); return; }
    WaitForSingleObject(lock, 3000);
    m_cfg.Save();
    ReleaseMutex(lock);
    CloseHandle(lock);
}

// 视频源比例按旋转折算：90/270 时宽高互换（16:9 横版转 90° 就是 9:16 竖窗）
double App::EffectiveAspect() const {
    if (m_aspect <= 0.0) return 0.0;
    const int rot = m_rot.load() % 360;
    return ((rot == 90 || rot == 270) ? 1.0 / m_aspect : m_aspect);
}

// 比例锁只属于窗口态（标准有边框窗口；最大化/全屏没有边界可拖）：
// 拖边默认自由，按住 Shift 才锁视频比例。
// 另两个豁免：最大化（没有边界可拖）、画面被缩放过（交给用户自由拖，HOME 复位再锁回来）。
bool App::AspectLocked() const {
    if (!m_hwnd || IsZoomed(m_hwnd) || m_fullscreen) return false;
    if (EffectiveAspect() <= 0.0) return false;
    return std::fabs(m_k.load() - 1.0f) < 1e-4f && std::fabs(m_ox.load()) < 0.5f &&
           std::fabs(m_oy.load()) < 0.5f;
}

// 外框比客户区多出来的厚度：按窗口当前 style/exstyle 和 DPI 算，不读当前矩形。
// （WM_SIZING 里 GetWindowRect 已经是"提议中的"尺寸，用它减客户区会算出荒唐的边框厚度。）
static void FrameExtents(HWND hwnd, int& fx, int& fy) {
    RECT r{};
    const DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    const DWORD ex = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    using Fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static Fn pfn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    if (pfn) pfn(&r, style, FALSE, ex, GetDpiForWindow(hwnd));
    else AdjustWindowRectEx(&r, style, FALSE, ex);
    fx = r.right - r.left;
    fy = r.bottom - r.top;
}

// 客户区矩形 ↔ 外框矩形（都是屏幕坐标），按当前 style/exstyle + DPI 换算。
// clientToWindow=false 时是"外框 → 客户区"：ini 里记的永远是客户区（画面区），
// 启动时再换回外框，不会因为边框厚度缩一圈。
static void AdjustRectByFrame(HWND hwnd, RECT& r, bool clientToWindow) {
    const DWORD style = (DWORD)GetWindowLongPtrW(hwnd, GWL_STYLE);
    const DWORD ex = (DWORD)GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    RECT f{};   // 空矩形做输入：AdjustWindowRectEx 输出就是纯边框厚度（left/top 为负）
    using Fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static Fn pfn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    if (pfn) pfn(&f, style, FALSE, ex, GetDpiForWindow(hwnd));
    else AdjustWindowRectEx(&f, style, FALSE, ex);
    const int fx = f.right - f.left, fy = f.bottom - f.top;
    const int w = r.right - r.left, h = r.bottom - r.top;
    if (clientToWindow) {          // 客户区 → 外框：往外长出去
        r.left += f.left;  r.top += f.top;
        r.right = r.left + w + fx;   r.bottom = r.top + h + fy;
    } else {                       // 外框 → 客户区：往里收
        r.left -= f.left;  r.top -= f.top;
        r.right = r.left + w - fx;   r.bottom = r.top + h - fy;
    }
}

// 当前客户区的屏幕矩形（含左上角屏幕坐标）
static bool ClientRectOnScreen(HWND hwnd, RECT& r) {
    RECT cr{};
    if (!GetClientRect(hwnd, &cr)) return false;
    POINT tl{ 0, 0 };
    if (!ClientToScreen(hwnd, &tl)) return false;
    r = RECT{ tl.x, tl.y, tl.x + (cr.right - cr.left), tl.y + (cr.bottom - cr.top) };
    return true;
}

void App::SetClientSizeKeepingCenter(int cw, int ch) {
    if (!m_hwnd || cw <= 0 || ch <= 0) return;
    RECT wr{};
    GetWindowRect(m_hwnd, &wr);
    int fx = 0, fy = 0;
    FrameExtents(m_hwnd, fx, fy);
    const int ow = cw + fx, oh = ch + fy;
    const int cx = (wr.left + wr.right) / 2, cy = (wr.top + wr.bottom) / 2;
    SetWindowPos(m_hwnd, nullptr, cx - ow / 2, cy - oh / 2, ow, oh,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

// 画框基准 = 用户手上的客户区。只在"用户自己定过尺寸"的时刻同步：
// 启动/ini 恢复之后、手动拖完边之后。适配本身不改它。
void App::SyncFrameFromClient() {
    if (!m_hwnd) return;
    if (IsZoomed(m_hwnd)) return;   // 最大化时客户区是整块工作区，不能当画框
    RECT cr{};
    if (!GetClientRect(m_hwnd, &cr)) return;
    const int w = (int)(cr.right - cr.left), h = (int)(cr.bottom - cr.top);
    if (w < 320 || h < 180) return;
    m_frameW = w;
    m_frameH = h;
}

// 曾经的 FitWindowToVideo / ClampWindowIntoWork 已删除（2026-12-15）：
// 窗口尺寸不再跟随视频比例。

void App::ResetView() {
    // 把画框归零：缩放、位移、旋转、翻转全回到"原样"。
    // 窗口一概不动——窗口尺寸是用户的地盘（拖边/最大化/全屏），视频自己缩进画框里。
    m_k = 1.0f;
    m_ox = 0.0f;
    m_oy = 0.0f;
    m_rot = 0;
    m_flipH = false;
    m_flipV = false;
    m_pendingViewReset = false;
    m_dirty = true;
}

// 放掉冻结帧（自己 AddRef 的那一份引用）
void App::ClearFreeze() {
    if (m_freeze.tex) { m_freeze.tex->Release(); m_freeze.tex = nullptr; }
    m_freeze = VidFrameInfo{};
    m_freezeOn = false;
    // mpv 那份冻帧一起放掉：开片失败时若留着，会一直显示上一部片的画面，
    // 看上去像"文件其实播起来了"，比黑屏更误导。
    // mpv 那份快照由引擎自己持有，这里只把「用不用它」的开关关掉：
    // 开片失败时若还开着，会一直显示上一部片的画面，看着像"文件其实播起来了"。
    m_freezeMpvOn = false;
}

// 画面画布 = 客户区减掉实体底栏那一整块（底栏高由 Hud::Compute 算，现为三行 100·dpi（40+40+20））。
// 底栏不再是浮在画面上的半透明层，而是占自己的一行：画面在画布内适配/缩放/平移，
// 永远不会钻到进度板底下。Ctrl 隐藏底栏时画布长回整个客户区（画面随之按全高重新适配）。
// 整个 App 里"画面多大"只有这一个入口，不许再直接拿 m_gfx 的宽高当画布。
RECT App::CanvasRect() const {
    const int W = (int)m_gfx.Width(), H = (int)m_gfx.Height();
    int barH = 0;
    if (!m_hudHidden && W > 0 && H > 0) {
        const HudLayout L = m_hud.Compute((float)W, (float)H, m_dpi / 96.0f);
        barH = (int)std::lround(L.barH);
    }
    return RECT{ 0, 0, W, std::max(0, H - barH) };
}

// 「适配窗口」时的缩放比（1 视频像素 → s 屏幕像素）；0 = 还算不出来。
// 「实际尺寸」= k 取 1/s：视频按原始像素铺开，画布不动，超出画框的部分被裁掉。
double App::FitScale() const {
    const RECT c = CanvasRect();
    const int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    const int vw = m_vidW.load(), vh = m_vidH.load();
    const bool rot90 = (m_rot == 90 || m_rot == 270);
    const int rw = rot90 ? vh : vw, rh = rot90 ? vw : vh;
    if (W <= 0 || H <= 0 || rw <= 0 || rh <= 0) return 0.0;
    return std::min((double)W / rw, (double)H / rh);
}

// 时间轴最深跨度：一格 = 一帧，画面上大约留 [seek] max_frames 帧。和 StretchToSpan 里的 clamp 同一套算法。
double App::MinSpanSeconds() const {
    const double dur = m_player.Duration();
    if (dur <= 0.0) return 0.0;
    const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
    const double mf = (double)std::clamp(m_cfg.seekMaxFrames, 2, 500);
    const double maxNs = std::clamp(dur * fps / mf, 1.0, 100000.0);
    return std::max(dur / maxNs, 1e-3);
}

// 位移边界，语义照 ImageBrowser\src\ImageBrowser.cpp:679-683
// 画面比窗口多出来的那一半就是允许的位移极限；某一轴不比窗口大时该轴位移强制为 0（居中）
void App::ClampPan() {
    const RECT c = CanvasRect();
    int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    int vw = m_vidW.load(), vh = m_vidH.load();
    if (W <= 0 || H <= 0 || vw <= 0 || vh <= 0) { m_ox = 0.0f; m_oy = 0.0f; return; }
    bool rot90 = (m_rot == 90 || m_rot == 270);
    int rw = rot90 ? vh : vw, rh = rot90 ? vw : vh;
    float s  = std::min((float)W / rw, (float)H / rh);
    float k  = rot90 ? 1.0f : (float)m_k;
    float dw = rw * s * k, dh = rh * s * k;
    float mx = std::max(0.0f, (dw - (float)W) * 0.5f);
    float my = std::max(0.0f, (dh - (float)H) * 0.5f);
    m_ox = std::clamp((float)m_ox, -mx, mx);
    m_oy = std::clamp((float)m_oy, -my, my);
}

// 计算本次呈现的源矩形与目标矩形。
// 目标矩形一律裁在窗口内，放大与平移全部用源矩形裁剪表达，
// 不依赖驱动是否接受"超出输出面"的目标矩形。
bool App::VideoPlacement(int vw, int vh, RECT& dst, RECT& src, RECT* full) {
    // 画布 = 客户区减实体底栏那一行（CanvasRect）。dst 裁在画布内，
    // 所以画面永远不会画到进度板底下；居中、适配比例、位移边界也都是相对画布的。
    const RECT c = CanvasRect();
    int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    bool rot90 = (m_rot == 90 || m_rot == 270);
    int rw = rot90 ? vh : vw;
    int rh = rot90 ? vw : vh;
    if (rw <= 0 || rh <= 0 || W <= 0 || H <= 0) return false;

    float s  = std::min((float)W / rw, (float)H / rh);   // 适配比例
    float k  = rot90 ? 1.0f : (float)m_k;                // 旋转 90/270 时不做源裁剪
    float fw = rw * s, fh = rh * s;
    float dw = fw * k, dh = fh * k;
    float ox = rot90 ? 0.0f : (float)m_ox;
    float oy = rot90 ? 0.0f : (float)m_oy;
    // 同一套边界语义（ImageBrowser:679-683）：位移不超过画面比窗口多出的部分
    float mx = std::max(0.0f, (dw - (float)W) * 0.5f);
    float my = std::max(0.0f, (dh - (float)H) * 0.5f);
    ox = std::clamp(ox, -mx, mx);
    oy = std::clamp(oy, -my, my);
    float cx = W * 0.5f + ox, cy = H * 0.5f + oy;

    float L = cx - dw * 0.5f, T = cy - dh * 0.5f;
    float R = cx + dw * 0.5f, B = cy + dh * 0.5f;

    // 未裁剪的画面框：字幕按它排版（放大后字幕跟着放大，且不会被窗口边裁掉坐标）
    if (full) {
        full->left   = (LONG)lround(L);
        full->top    = (LONG)lround(T);
        full->right  = (LONG)lround(R);
        full->bottom = (LONG)lround(B);
    }

    float vl = std::max(L, 0.0f), vt = std::max(T, 0.0f);
    float vr = std::min(R, (float)W), vb = std::min(B, (float)H);
    if (vr - vl < 1.0f || vb - vt < 1.0f) return false;

    dst.left   = (LONG)lround(vl);
    dst.top    = (LONG)lround(vt);
    dst.right  = (LONG)lround(vr);
    dst.bottom = (LONG)lround(vb);

    if (k <= 1.0001f) {
        src = RECT{ 0, 0, vw, vh };
        return true;
    }
    // 可见窗口反算到帧像素坐标
    double u0 = (vl - L) / dw, u1 = (vr - L) / dw;
    double v0 = (vt - T) / dh, v1 = (vb - T) / dh;
    src.left   = (LONG)floor(u0 * vw);
    src.top    = (LONG)floor(v0 * vh);
    src.right  = (LONG)ceil (u1 * vw);
    src.bottom = (LONG)ceil (v1 * vh);
    src.left   = std::clamp<LONG>(src.left,   0, vw - 1);
    src.top    = std::clamp<LONG>(src.top,    0, vh - 1);
    src.right  = std::clamp<LONG>(src.right,  1, vw);
    src.bottom = std::clamp<LONG>(src.bottom, 1, vh);
    return src.right > src.left && src.bottom > src.top;
}

void App::RenderLoop() {
    while (!m_renderQuit) {
        // 最小化时不画也不 Present：交换链在遮挡态下 Present 只是空转，
        // 还会把"尺寸 0"这类中间态塞进 Resize 路径。还原后由 WM_SIZE 的 pending 补一帧。
        if (IsIconic(m_hwnd)) { Sleep(20); continue; }
        if (m_pendingResize.exchange(false)) {
            // R2D 持有 backbuffer 的 RTV 引用，ResizeBuffers 前必须先放掉（否则 0x887A0001）；
            // 尺寸没变时 ResizeBuffers 会走空转分支，那就别放，否则 R2D 会失去绘制目标。
            if ((UINT)m_newW != m_gfx.Width() || (UINT)m_newH != m_gfx.Height())
                m_r2d.release_target();
            if (m_gfx.Resize((UINT)m_newW, (UINT)m_newH)) {
                ClampPan();
                m_dirty = true;
                m_resizeFailStreak = 0;
            } else {
                // 失败（0x887A0001 等）：窗口与交换链尺寸会永久错位，R2D 的绘制目标又已放掉，
                // 底栏会整层消失。留着 pending 节流重试（每 30 轮一次，别每帧打 ResizeBuffers）。
                if (m_resizeFailStreak == 0) m_dirty = true;
                if (++m_resizeFailStreak % 30 == 0) m_pendingResize = true;
            }
        }

        // 媒体锁从「读帧」一支持到「最后一笔绘制」。UI 线程的 PlayIndex() 在同一把锁里
        // Close()/Open()（会换掉 mpv 目标纹理与播放状态），不互斥的话这边可能正在画旧纹理。
        // Present 之前显式放锁：Present(1,0) 要等垂直同步，压着锁会让按键最多晚一帧。
        std::unique_lock<std::mutex> media(m_mediaMtx);
        bool mpvDrew = false;
        if (m_player.Opened()) {
            m_player.RefreshMeta();   // 时长/帧率/尺寸异步补（loadfile 不再等它）
            // 异步开片失败收口：mpv 报了错，或等到离谱（10 秒）还没尺寸 —— 只提示一次
            if (m_player.Width() <= 0 && !m_openFailReported) {
                const bool err = !m_player.LastError().empty();
                if (err || (m_openWatch > 0.0 && NowSeconds() - m_openWatch > 10.0)) {
                    m_openFailReported = true;
                    PostMessageW(m_hwnd, WM_APP_OPEN_FAIL, 0, 0);
                }
            }
            // 每帧让 mpv 出一次画（有新帧才动）。预览态也必须走：Scrub/Seek 之后
            // 「mpv 落地 → 画面交还 mpv」就在这一步判，不调它会永远停在预览那一格。
            mpvDrew = m_player.RenderMpv();

            VidFrameInfo fi{};
            const bool gotStore = m_player.PollFrame(fi);   // 只为推进字幕；画面已全交 mpv
            if (gotStore) {
                m_last = fi;
                m_haveFrame = true;
                m_dirty = true;
            }
            // 尺寸以播放器为准：mpv 这条路平时不出仓帧，尺寸/视图复位不能只挂在 gotStore 上，
            // 否则 m_vidW 一直是 0，视图复位、窗口适配、时间轴算格全走空。
            const int pw = m_player.Width(), ph = m_player.Height();
            const bool newSize = pw > 0 && ph > 0 && (pw != m_vidW || ph != m_vidH);
            if (newSize) {
                m_vidW = pw;
                m_vidH = ph;
                if (m_aspect <= 0.0) m_aspect = (double)pw / (double)ph;
                m_dirty = true;
            }
            // 新片首帧真出来了才算换片空窗结束：视图复位补上，上一片冻住的那一帧放掉。
            // 【别用 newSize 当判据】尺寸比首帧早到得多（loadfile 一返回 mpv 就有尺寸），
            // 那一刻进度条还没被"新片归 0"覆盖住，就会拿新片时长去配旧片的 time-pos。
            if ((mpvDrew || gotStore) && m_pendingViewReset) {
                m_pendingViewReset = false;
                ResetView();
                ResetTimeline();
            }
            if ((gotStore || mpvDrew) && m_freezeOn) ClearFreeze();
            if (mpvDrew) m_mpvFirst = true;   // 新片第一格真出来了：从此不再用冻帧顶画面
            // ms_video：mpv 第一格真上屏的时刻（从进程启动算）。ms_first 记的是"交换链里
            // 有了第一帧"，那一帧可能只是 HUD 空底——用户看到的"打开后干等"就是这两者之差。
            // 只在第一次启动时记一次（换片不覆盖），要重测就删掉 ini 里这一行。
            if (mpvDrew && m_cfg.diagStartup && m_cfg.msVideo == 0)
                m_cfg.msVideo = (int)(GetTickCount64() - m_t0);
            // 元数据回写：每片只写一次，且等时长与尺寸都到齐再写（半条记录比没有更糟）。
            // 渲染线程写库（sqlite 串行化 + busy_timeout），一次 UPDATE，发生在首帧之后，不挡起播。
            if (!m_metaSaved && m_player.Width() > 0 && m_player.Duration() > 0.0) {
                m_metaSaved = true;
                m_db.PutMeta(m_player.Path(), m_player.Duration(), m_player.Width(),
                             m_player.Height(), m_player.Fps());
            }
            if (!m_player.Eof()) m_finished = false;
            if (m_player.AtEnd() && !m_advancePosted && !m_finished) {
                m_advancePosted = true;
                PostMessageW(m_hwnd, WM_APP_ADVANCE, 0, 0);
            }
        }

        if (m_shotRequest.exchange(false)) DoScreenshotInRender();

        // 【关键】mpv 有帧就必须立刻上屏，不能看 m_dirty。
        // RenderMpv() 里的 mpv_render_context_update 已经把「这一帧」认领走了：
        // 这一轮若不呈现，这一帧就凭空消失，mpv 下一帧再追上来 —— 用户看到的就是
        // 「一顿、然后快进、又一堆」。m_dirty 只负责非视频的变化（HUD、鼠标、缩放）。
        // 侧边悬停箭头：渲染线程每轮自己比对状态变化，变了才置脏重画（鼠标事件不再直接驱动重绘）。
        {
            const int want = m_sideHover.load();
            if (want != m_sideShown) { m_sideShown = want; m_dirty = true; }
        }
        const bool dirtyNow = m_dirty.exchange(false);
        // 【停等必须先解锁】下面两个 Sleep(1) 原来在 media 锁作用域里：暂停/静置时
        // 渲染线程每轮「持锁睡 1ms → 解锁 → 立刻再抢锁」，UI 线程点 ◀/▶ 走 PlayIndex
        // 卡在 m_mediaMtx 上抢不到，饿 0.5~7 秒 = Windows 把窗口标成"未响应"
        // （符号栈实证：UI 停在 App.cpp:1174 mtx_do_lock，渲染线程停在 RenderLoop 的 SleepEx）。
        // 停等期间不能占着媒体锁：放掉再睡，UI 随时能进来换片。
        if (!mpvDrew && !dirtyNow) { media.unlock(); Sleep(1); continue; }

        // 上限 ~60 次呈现/秒，只约束「纯 UI 变化」；mpv 的帧一帧都不许丢。
        // Present(1,0) 自己就等垂直同步，播放中本来也到不了 60 次以上。
        static double lastPresent = 0.0;
        const double nowS = NowSeconds();
        if (!mpvDrew && nowS - lastPresent < 1.0 / 62.0) { m_dirty = true; media.unlock(); Sleep(1); continue; }
        lastPresent = nowS;

        UINT W = m_gfx.Width(), H = m_gfx.Height();
        m_gfx.BeginFrame();
        // 交换链尺寸变了要把新的 RTV 交给 Render2D（flip 模型的 buffer 0 恒为后备缓冲，
        // 所以一个 RTV 就够，只在重建时换一次）
        static UINT r2dW = 0, r2dH = 0;
        // 除了尺寸变化，还要盯住「R2D 手里的 RTV 是否就是当前 backbuffer 的」：
        // Resize/换缓冲会给新 RTV，R2D 若还捏着旧的或空的，HUD 会整层不画（表现为底栏消失）。
        if (m_r2dReady &&
            (W != r2dW || H != r2dH || m_r2d.target() != m_gfx.Rtv())) {
            m_r2d.on_resized(m_gfx.Rtv(), (int)W, (int)H);
            r2dW = W; r2dH = H;
        }

        RECT subRect{};          // 未裁剪的画面框，字幕按它排
        bool haveSubRect = false;
        // H/V 翻转：VP 的 StreamMirror 要 FEATURE_CAPS_MIRROR（本机 0x1EF 没有这一位），
        // 所以走「VP 转 BGRA 离屏 → Render2D 交换纹理坐标」的路线；不翻转时仍是零拷贝直绘。
        bool flipPending = false;
        VideoDraw flipDraw{};
        // 换片间隙（旧片已关、新片首帧还没解出来）没有"当前帧"，这时画冻住的上一帧，
        // 而不是让 backbuffer 空着——那一瞬间的黑就是"黑闪"。
        const VidFrameInfo* src = nullptr;
        // 画面只有一个源：mpv。拖动、点进度条、跳转都由 mpv 的**精确** seek 出帧，
        // 所以"拖动时看到的那一格"和"松手后播放的那一格"必然是同一帧 —— 没有第二个
        // 坐标系可以跟它打架（曾经用仓帧/关键帧近似帧顶替，于是"说谎/被欺骗"）。
        const bool mpvPic = m_player.Opened() && m_mpvFirst;
        // 顺手把 mpv 首帧出来的信号记下来：冻帧（换片那张旧图）到此可以放掉
        if (mpvDrew) m_freezeMpvOn = false;
        if (!mpvPic && m_freezeOn && m_freeze.tex) src = &m_freeze;
        if (src) {
            VideoDraw d{};
            d.tex = src->tex;
            d.slice = src->slice;
            d.fmt = src->fmt;
            d.w = src->w;
            d.h = src->h;
            d.rotation = m_rot;
            const bool wantFlip = m_flipH || m_flipV;
            if (VideoPlacement(src->w, src->h, d.dst, d.src, &subRect)) {
                if (wantFlip) {
                    flipDraw = d;
                    flipPending = true;
                } else {
                    m_gfx.DrawVideo(d);
                    haveSubRect = true;
                }
            }
        }

        if (m_r2dReady) m_r2d.begin_frame(false);   // 视频已经 blt 进 backbuffer，不能再清屏

        // mpv 这条路：它把整帧渲染进我们的原生分辨率纹理，放大/平移/旋转全部用 UV 裁切表达
        // （和 VideoProcessor 那条 src 裁剪同一套语义），字幕仍然由我们在窗口底部自绘。
        if (!src && mpvPic && m_r2dReady) {
            ID3D11ShaderResourceView* srv = m_player.MpvSrv();
            const int vw = m_player.Width(), vh = m_player.Height();
            RECT mdst{}, msrc{}, mfull{};
            if (srv && VideoPlacement(vw, vh, mdst, msrc, &mfull)) {
                const float u0 = vw > 0 ? (float)msrc.left / (float)vw : 0.0f;
                const float v0 = vh > 0 ? (float)msrc.top / (float)vh : 0.0f;
                const float u1 = vw > 0 ? (float)msrc.right / (float)vw : 1.0f;
                const float v1 = vh > 0 ? (float)msrc.bottom / (float)vh : 1.0f;
                const Rect vr((float)mdst.left, (float)mdst.top,
                              (float)(mdst.right - mdst.left), (float)(mdst.bottom - mdst.top));
                m_r2d.image_srv_uv_opaque(vr, srv, u0, v0, u1, v1, m_rot, m_flipH, m_flipV);
                subRect = mfull;
                haveSubRect = true;
            }
        }

        if (flipPending && m_r2dReady) {
            ID3D11ShaderResourceView* srv = nullptr;
            if (m_gfx.BltVideoOffscreen(flipDraw, &srv) && srv) {
                const Rect rr((float)flipDraw.dst.left, (float)flipDraw.dst.top,
                              (float)(flipDraw.dst.right - flipDraw.dst.left),
                              (float)(flipDraw.dst.bottom - flipDraw.dst.top));
                m_r2d.image_srv(rr, srv, m_flipH, m_flipV);
                haveSubRect = true;
            }
        }

        // 最后一层垫底：既没有仓帧、也没有 mpv 画面（换片空窗 / 预览目标格还没解出来），
        // 就画静态快照（自己拷的那份，不是 mpv 的活纹理）。绝不让 backbuffer 空着。
        int snw = 0, snh = 0;
        m_player.MpvSnapSize(snw, snh);
        // 换片空窗（m_freezeMpvOn）与预览态（拖进度板 / seek 落地前，InPreview）都要垫底
        const bool canSnap = m_freezeMpvOn || m_player.InPreview();
        if (!src && !mpvPic && m_r2dReady && canSnap &&
            m_player.MpvSnapSrv() && snw > 0 && snh > 0) {
            RECT fdst{}, fsrc{}, ffull{};
            if (VideoPlacement(snw, snh, fdst, fsrc, &ffull)) {
                const Rect vr((float)fdst.left, (float)fdst.top,
                              (float)(fdst.right - fdst.left), (float)(fdst.bottom - fdst.top));
                m_r2d.image_srv_uv_opaque(vr, m_player.MpvSnapSrv(), 0.0f, 0.0f, 1.0f, 1.0f,
                                          m_rot, m_flipH, m_flipV);
                subRect = ffull;
                haveSubRect = true;
            }
        }

        HudState st{};
        st.dur = m_player.Duration();
        // 真实时长还没到（大 mkv 要一两秒）：用库里记过的先画，进度条不会先灰一下再亮回来
        if (st.dur <= 0.0) st.dur = m_openCacheDur.load();
        st.enabled = m_player.Opened();    // 没有视频源：整个进度板只画成灰的，不接收操作
        double pos = m_player.Clock();
        // 换片空窗（新片首帧还没到）：进度条一律按「新片」画 —— pos 归 0，长度用库里记过的。
        //
        // 【别改回"钉在旧片那一格"】旧版就是那么写的，代价用户当场看到过：
        // 按 A/Z 那一刻进度条会停在旧片的播放位置，而 `Clock()` 在拖动/悬停预览时返回的是
        // **光标所在的位置**（m_previewPts / m_waitMpv），不是真实播放位置 —— 于是进度条
        // 先跳到 50~80%（正好是鼠标刚才停过的地方），再被新片首帧拉回 0。
        // 冻帧只管画面（`m_freezeMpvOn` 那条路），进度条从按下的那一刻起就该表示"新片、从 0 开始"。
        // 换片空窗（新片首帧还没到）：长度先用库里记过的（真实时长要等 mpv 报），
        // 位置**不在这里改** —— 播放头在 Player 那边已经停在新片的起点（0 或续播点）上了。
        // 曾经这里写死 pos=0.0，那是"外部替播放头走路"：续播时会把起点显示成 0，
        // 而且掩盖了真正的问题（播放头没有自己的驱动力）。
        if (m_pendingViewReset) {
            st.dur = m_openCacheDur.load();   // 新片的缓存时长；第一次看这个文件就是 0（画灰）
            st.enabled = true;
        }
        if (m_dragSeek) pos = TimeAtX(m_hoverX);   // 拖动时进度条跟手，不等解码线程
        if (st.dur > 0) pos = std::clamp(pos, 0.0, st.dur);
        st.pos = pos;
        st.fps = OpenFps();
        st.speed = m_player.Speed();   // 第一行 » x1.0
        st.viewStart = m_viewStart;   // 缩放后视窗左端（1 倍时是 0 = 从片头铺起）
        st.viewSpan = ViewSpan();     // 视窗宽度：1 倍 = 全片，>1 倍 = 其中一段
        st.paused = m_pendingViewReset ? false : m_player.Paused();   // 换片空窗不算暂停（没在播也没停住）
        st.loop = m_loop;
        st.muted = m_muted;
        st.hoverBar = m_hoverBar && m_dragSeek;
        st.hoverX = m_hoverX;
        st.dragging = m_dragSeek;
        st.dpi = m_dpi / 96.0f;

        // 缩放之后播放头走出视窗才把窗口往前带：一次挪半屏，连续跟随，不做"一出界就居中"的跳变。
        // 视窗两端始终被 clamp 在 [0, dur] 里，所以左端永远贴片头、右端永远贴片尾，不会被截断。
        if (m_stretch > 1.001 && st.dur > 0) {
            double span = st.viewSpan;
            double vs = m_viewStart;
            if (st.pos < vs || st.pos > vs + span) {
                vs = std::clamp(st.pos - span * 0.5, 0.0, std::max(0.0, st.dur - span));
                m_viewStart = vs;
                st.viewStart = vs;
            }
        }

        // 字幕：坐标系是**画面画布**（客户区减实体底栏那一行），不是画面框。
        // 缩放/平移只作用于视频，字幕锚在画布底部，字号也不随画面放大而变。
        // 底栏是实体的一行，字幕画在它上面、绝不会被它盖住；Ctrl 隐藏底栏时画布长回整窗，
        // 字幕也跟着下移 40px 回到窗口底。只有内容变了（token 变）才重新上传纹理。
        if (m_r2dReady && m_player.Opened()) {
            std::lock_guard<std::mutex> lk(m_subMtx);
            // seek 之后 libass 里那些事件已经作废：解封装线程从关键帧重读，同一条 cue 会再喂一遍，
            // 不清就会堆成两三行（mpv 同款开关 --sub-clear-on-seek，DOCS/man/options.rst:3049）
            const uint64_t gen = m_player.SeekGen();
            if (gen != m_subSeekGen) { m_subSeekGen = gen; m_sub.FlushEvents(); }
            // 内嵌字幕：解封装线程解出的 chunk 在这里喂给 libass（同一把锁，与 UI 线程共用 Sub）
            Player::SubChunk sc;
            while (m_player.PollSubtitle(sc)) m_sub.FeedAss(sc.startMs, sc.durMs, sc.line.c_str());
            m_sub.SetAdjust(m_subPx, m_subShift);   // Alt + - / Alt ↑↓ 的增量（屏幕像素）
            // 字幕的底距是它自己的常量（58px @96dpi），量的是**画布底边**（= 底栏上沿）。
            // 底栏高 100（40+40+20），所以字幕看起来在底栏上方 58px；底栏隐藏时画布底边就是窗口底，同样的 58。
            const RECT cv = CanvasRect();
            const int cvW = (int)(cv.right - cv.left), cvH = (int)(cv.bottom - cv.top);
            const int mb = (int)std::lround(58.0f * (m_dpi / 96.0f));
            if (m_sub.Loaded() && cvW > 0 && cvH > 0 && m_sub.Render(pos, cvW, cvH, mb) && m_sub.Bw() > 0) {
                // 垂直位移在这里施加：libass 只给"屏幕高度百分比"，给不出 2px 一格，所以自己挪像素。
                // 必须**在 Render 之后**取 By：Render 里画面尺寸一变就把 by_ 清零重算，
                // 先取就是拿上一帧（旧窗口高度）的坐标去画新窗口——暂停时不会再重绘，
                // 一次还原/最大化就能把字幕钉在半空（实测 1040 高窗口里落在 y=604）。
                const float sy = (float)m_sub.By() - (float)m_sub.ShiftPx();
                m_r2d.image(Rect((float)m_sub.Bx(), sy,
                                 (float)m_sub.Bw(), (float)m_sub.Bh()),
                            m_sub.Pixels(), m_sub.Bw(), m_sub.Bh(), Color{}, 0, 0, 0, 0, m_sub.Token());
            }
        }

        // 补字幕还没落地：暂停时没有新帧，m_dirty 只会在按 S 那一下亮一次，亮完就没人再画了——
        // 事件晚到半个节拍也看不见。补的这一趟就几十毫秒，这段时间连着刷，落地即停。
        if (m_player.SubRefilling()) m_dirty = true;

        // 内嵌字幕轨是后台探测出来的（Player::StartSubProbe）：探完才知道有没有轨，
        // 到这里补挂第一条——以前这一步在 Open 里做，代价是开片当场同步等 avformat。
        if (m_autoSubPending && m_player.SubStreamsReady()) {
            m_autoSubPending = false;
            const std::vector<Player::SubStreamInfo> ts = m_player.SubStreams();
            // 上次在这部片上选过哪条就还选哪条：-2 = 没记录（挂第一条）、-1 = 上次是关的（保持关）、
            // >=0 = 指定那条（轨没了就退回第一条，总不能因为记录过期就没字幕）
            int pick = -1;
            if (m_wantSub == -2) pick = ts.empty() ? -1 : 0;
            else if (m_wantSub >= 0) pick = (m_wantSub < (int)ts.size()) ? m_wantSub : (ts.empty() ? -1 : 0);
            if (pick >= 0 && m_r2dReady) {
                m_player.SetSubStream(pick);
                const std::string hdr = m_player.SubHeader();   // 内部锁 subMtx，必须在锁外取
                std::lock_guard<std::mutex> lk(m_subMtx);
                m_sub.BeginEmbedded(hdr, ts[pick].assScript, (int)CanvasRect().bottom);
                m_dirty = true;
            }
        }

        if (m_r2dReady && !m_hudHidden) m_hud.Draw((float)W, (float)H, st);
        if (m_r2dReady) { const int side = m_sideHover.load(); if (side != 0 && m_k.load() <= 1.001f) m_hud.DrawSideArrows((float)W, (float)H, st.dpi, side, m_player.Opened()); }
        // F1 快捷信息：独立覆盖层，底栏隐藏时也照样显示（是"帮助"，不是进度板的一部分）
        if (m_r2dReady && m_help) {
            // 装不下就自动关板：开着看不见、Esc 还要多按一次，是多余的。
            // 窗口放大后不会自己再弹回来，要重新按 F1——这是有意的，板子不该自己长出来。
            if (!m_hud.DrawHelp((float)W, (float)H, st.dpi, m_cfg.escKey, m_cfg.enterFullscreen, m_cfg.dblclickFullscreen)) { m_help = false; m_dirty = true; }
        }

        media.unlock();   // 绘制指令已全部入队；Present 等垂直同步时不再占着媒体锁

        // 只有播放中才吃垂直同步；静置/悬停用 Present(0,0)，与 VideoEditor
        // draw.cpp:1981 的 end_frame(a.playing) 同一策略
        // 暂停时也用 Present(1,0) 跟垂直同步：0 间隔在窗口失焦/被遮挡时会把帧堆在 DWM 那边，
        // 鼠标一动就 60 次/秒不停 Present，渲染线程卡在队列里；1 间隔天然限到 60Hz 并且让 DWM 按时取走。
        const bool vsync = true;
        if (m_r2dReady) m_r2d.end_frame(vsync);
        else m_gfx.Present(vsync);
        if (mpvDrew) m_player.ReportSwap();   // 帧真进交换链了，mpv 才好算下一帧的节奏
        m_gfx.EndFrame();
        m_presented = true;   // 首帧已进交换链：Run 里据此才显示窗口
    }
}

void App::DoScreenshotInRender() {
    // 调用点为 RenderLoop 内的帧体，媒体锁已由那边持有（同线程再锁一次会死锁）
    std::vector<uint8_t> px;
    int w = 0, h = 0;

    // 1) 画面归 mpv：直接从它画进去的那张目标纹理（原生分辨率）拷，旋转/镜像由 VideoProcessor 一并做掉
    if (m_mpvFirst && m_player.Opened()) {
        int tw = 0, th = 0;
        m_player.MpvTexSize(tw, th);
        ID3D11Texture2D* tex = m_player.MpvTex();
        if (tex && tw > 0 && th > 0 &&
            m_gfx.CaptureVideoBGRA(tex, 0, DXGI_FORMAT_B8G8R8A8_UNORM, tw, th, px, w, h,
                                   m_rot, m_flipH, m_flipV) && w > 0 && h > 0) {
            SavePngBGRA(m_shotPath, px.data(), w, h);
            return;
        }
    }

    // 2) 没有 mpv 画面（新片还没出首帧）就不截图
}

void App::OpenPath(const std::wstring& path) {
    std::wstring dir = DirOf(path);
    m_files = ListVideoFiles(dir);
    int idx = -1;
    for (int i = 0; i < (int)m_files.size(); ++i) {
        if (_wcsicmp(m_files[i].c_str(), path.c_str()) == 0) { idx = i; break; }
    }
    if (idx < 0) {
        m_files.push_back(path);
        idx = (int)m_files.size() - 1;
    }
    PlayIndex(idx, /*resume=*/true);   // 用户主动打开：按库里的位置续播
}

// 把当前片的位置写进库。换片前、关窗前各调一次：不靠定时器，也不靠"退出时统一写"——
// 崩溃/强杀时最后那段位置丢了就丢了，但"正常换片/正常关窗"这两种一定会记住。
void App::SavePlayPos() {
    if (!m_db.Ready() || !m_player.Opened()) return;
    const double pos = m_player.Clock();
    if (pos > 0.5) m_db.PutPos(m_player.Path(), pos);
}

void App::PlayIndex(int idx, bool resume) {
    if (idx < 0 || idx >= (int)m_files.size()) return;
    // 重入保护：开片失败的 MessageBoxW 是模态循环，里面的按键会再走一遍
    // StepFile()→PlayIndex()。m_mediaMtx 是非递归锁，同一线程二次加锁会抛
    // std::system_error（C++ 标准 30.4.1.2）→ 没人接 → std::terminate → 进程消失。
    // 这就是"偶发崩"里最典型的一条：换片失败 + 弹窗期间按键。
    if (m_inPlayIndex) return;   // 重入直接丢弃：模态框里连按 Z/A，只算一次换片
    const unsigned long long tSwap = GetTickCount64();   // 换片耗时（[diag] ms_switch）
    m_inPlayIndex = true;

    // 换片前先把旧片停在哪记住（锁外：PutPos 会碰磁盘，别捏着媒体锁）
    SavePlayPos();

    // 本次开片的库记录：尺寸/时长缓存、上次位置、字幕轨偏好。读一次就够，之后不再查。
    m_curRec = MediaRec{};
    m_metaSaved = false;
    m_wantSub = -2;
    m_openCacheDur = 0.0;
    double startSec = 0.0;   // 续播点：直接当 mpv 的 loadfile start 选项传下去
    const bool haveRec = m_db.Get(m_files[idx], m_curRec);
    if (haveRec) {
        if (m_curRec.hasMeta && m_curRec.dur > 0.0) m_openCacheDur = m_curRec.dur;
        if (m_curRec.sub != -2) m_wantSub = m_curRec.sub;
        // 续播的边界：太靠前（<5 秒）等于没看，太靠后（离结尾 <10 秒）不如从头
        if (resume && m_cfg.resume && m_curRec.pos >= 5.0) {
            const double d = m_curRec.hasMeta ? m_curRec.dur : 0.0;
            if (d <= 0.0 || m_curRec.pos < d - 10.0) startSec = m_curRec.pos;
        }
    }

    bool opened = false;
    {
        std::lock_guard<std::mutex> media(m_mediaMtx);
        // 切之前先把当前这帧冻住：Close 之后新文件要开容器、开解码器、解出首帧，
        // 这段时间一帧都没有，backbuffer 清成黑就是用户看到的"黑闪"。
        // 纹理自己 AddRef 一份，解码器释放它也没事，后面照样能用 VideoProcessor 画。
        if (m_haveFrame && m_last.tex) {
            m_freeze = m_last;
            m_freeze.tex->AddRef();
            m_freezeOn = true;
        }
        // mpv 这条路没有仓帧：把当前画面拷成静态快照再 Close。
        // 注意必须是 CopyResource 出来的自己那张——目标纹理是 mpv 每帧现写的活纹理，
        // 拿它的引用不叫冻帧，新片一开就被改写（而且半透明叠上去会泛白）。
        if (m_mpvFirst && m_player.Opened()) {
            m_player.SnapshotMpv();          // 拷一份静态快照（内部失败就保持空）
            int sw = 0, sh = 0;
            m_player.MpvSnapSize(sw, sh);
            if (sw > 0 && sh > 0) m_freezeMpvOn = true;
        }
        m_player.Close();
        m_index = idx;
        m_advancePosted = false;
        m_finished = false;
        m_haveFrame = false;
        m_last = VidFrameInfo{};
        m_mpvFirst = false;   // 新片：mpv 第一格出来之前先用冻帧顶住画面
        // 时间轴立刻回全片：不然旧片的缩放窗口还在（m_stretch>1、m_viewStart 指着片中），
        // 新片 pos=0 会被 clamp 到旧视窗左端——进度条看起来"先快进到一半，再跳回来"。
        // 画面视图（缩放/平移）仍然等到首帧再 ResetView，避免冻帧被拉伸跳一下。
        ResetTimeline();
        // 视图复位（缩放/旋转/翻转/进度条拉伸）留到新片首帧再走，
        // 否则冻结帧会被立刻拉回 100%，画面会"跳"一下。
        m_pendingViewReset = true;

        if (m_player.Open(m_files[idx], &m_gfx, &m_audio, startSec)) {
            opened = true;
            m_openWatch = NowSeconds();      // 异步开片：从这里开始计时，10 秒还没尺寸才算失败
            m_openFailReported = false;
            m_player.SetMuted(m_muted);
            m_audio.SetMuted(m_muted);
            m_audio.SetPaused(false);
            // 窗口比例锁（Shift+拖边）的基准：视频源宽高比（换片只换基准，不挪窗口）。
            // 真实宽高常常要一两秒才从 mpv 出来；库里记过的就用它先顶上，不用等旧片的值。
            // 文件换过（size/mtime 不一致）时 hasMeta 为假，不信缓存。
            const int vw = m_player.Width(), vh = m_player.Height();
            if (vw > 0 && vh > 0) m_aspect = (double)vw / (double)vh;
            else if (m_curRec.hasMeta && m_curRec.w > 0 && m_curRec.h > 0)
                m_aspect = (double)m_curRec.w / (double)m_curRec.h;
            else m_aspect = 0.0;
            // 换片先卸字幕，再按「同目录同名」自动挂一份；没有外挂就看内嵌轨（mkv）。
            // 内嵌轨现在由 Player 的后台线程探测（Open 不再同步等 avformat），
            // 所以这里只挂"待自动挂"的标记，探到之后由渲染线程补挂第一条。
            // 【锁序】SetSubStream 内部先拿 readMtx 再拿 subMtx；这里必须先放掉 subMtx 再调，
            // 否则遇到探测线程持 readMtx 时就是经典的 AB-BA。
            {
                std::lock_guard<std::mutex> lk(m_subMtx);
                m_sub.Unload();
            }
            const std::wstring side = FindSidecarSub(m_files[idx]);
            m_player.SetSubStream(-1);            // 先都关：外挂/内嵌只留一个
            if (!side.empty()) {
                std::lock_guard<std::mutex> lk(m_subMtx);
                m_sub.Load(side);                 // 外挂字幕不经过 demux 探测，立刻可用
                m_autoSubPending = false;
            } else {
                m_autoSubPending = true;          // 探到文本字幕轨就自动挂第一条
            }
        } else {
            ClearFreeze();                    // 开失败：不要留一张假画面让人误以为在播
        }
    }

    m_dirty = true;   // 标题固定为「VideoPlayer - ClassRonin」：换文件不再改窗口标题

    // 窗口尺寸不再跟片子走：换片一律不动窗口。
    // 尺寸只由三件事决定——用户拖边/拖角、最大化、全屏。
    // 这不只是口味问题：窗口尺寸一变，libplacebo 就按新分辨率重编一批 pass，
    // shadercache 会为每个尺寸长出一套文件，换片时画面还要跟着跳一下。

    // 弹窗一律在锁外：模态循环期间渲染线程不能因为等媒体锁而整块冻住（那就是"卡"）
    if (!opened) {
        // 带上引擎的原话：是「找不到解码器」还是「渲染上下文起不来」，一眼能分。
        std::wstring msg = L"无法打开该文件";
        const std::string e = m_player.LastError();
        if (!e.empty()) msg += L"\n\n" + Utf8ToWide(e);
        MessageBoxW(m_hwnd, msg.c_str(), L"VideoPlayer", MB_ICONWARNING);
    }

    // 但重入门要一直关到弹窗关掉为止：否则模态循环里每按一次 Z/A 都会再试一次开片、
    // 再叠一个模态框（实测能叠出一串），关掉一个还有一个。
    // 换片耗时写进 ini：这是判断"沙漏是不是换片本身造成的"的唯一确定性依据。
    // 开片是异步的（mpv loadfile 立刻返回），所以这里量到的是"UI 线程被占了多久"，
    // 正好是鼠标会不会变沙漏的那个量。
    if (m_cfg.diagStartup) m_cfg.msSwitch = (int)(GetTickCount64() - tSwap);
    m_inPlayIndex = false;
}

// S：内嵌字幕轨循环 —— 关 → 第 1 条 → 第 2 条 → … → 关。
// 只有文本轨（srt/ass 家族）会被列出来；PGS 之类位图字幕在 Player::EnumSubStreams 里就被排除。
void App::CycleSubtitle() {
    // 拷贝：探测线程/换片随时可能改这份列表（SubStreams 内部已加锁，返回的是快照）
    const std::vector<Player::SubStreamInfo> tracks = m_player.SubStreams();
    if (tracks.empty()) return;
    int next = m_player.SubSel() + 1;
    if (next >= (int)tracks.size()) next = -1;

    if (next < 0) {
        m_player.SetSubStream(-1);            // 锁外调（SetSubStream 自己拿 readMtx）
        std::lock_guard<std::mutex> lk(m_subMtx);
        m_sub.Unload();
    } else {
        const double cur = m_player.Clock();
        m_player.SetSubStream(next);
        const std::string hdr = m_player.SubHeader();   // 锁 subMtx，必须在下面那把锁之外取
        {
            std::lock_guard<std::mutex> lk(m_subMtx);
            m_sub.BeginEmbedded(hdr, tracks[next].assScript,
                                (int)CanvasRect().bottom);
        }
        // 换轨会 CloseSubCodec() 清掉解码器与已解包的字幕队列，而 libass 只认「喂进来的事件」：
        // 不补一次，得等到下一句台词才有字幕（实测这片能等好几分钟）。
        // 按当前位置重喂一遍即可回填——位置不变，对用户只是不丢字幕，不是一次跳转。
        // 注意不能只叫 Seek：暂停时仓是满的，预取闸门会把解码线程拦在 av_read_frame 之前，
        // 字幕包根本读不到（按 S 没反应、一按播放才出现）。RefillSubtitles 会顺手放开闸门。
        if (!m_player.Eof()) m_player.RefillSubtitles(cur);
    }
    // 把这个选择记住：下次打开同一部片直接套用（-1 = 关，也是选择，要记）
    if (m_db.Ready() && m_player.Opened()) m_db.PutSub(m_player.Path(), next);
    m_dirty = true;
}

void App::StepFile(int delta) {
    if (m_files.empty()) {
        // 没有片也能翻：A/Z 走库里的"最近文件"（按最后播放时间倒序）。
        // 以前这里直接 return，用户按 A/Z 毫无反应，还把目录当唯一列表来源。
        std::vector<std::wstring> rec = m_db.Recent(40);
        if (rec.empty()) return;
        m_files = std::move(rec);
        m_index = -1;   // 交给下面的环绕规则：前进从首个开始，后退从末个开始
    }
    // 环绕：首序的前一个 = 尾序，尾序的后一个 = 首序
    const int n = (int)m_files.size();
    int from = (m_index >= 0 && m_index < n) ? m_index : (delta > 0 ? -1 : n);
    int next = from + delta;
    if (next >= n) next = 0;
    if (next < 0) next = n - 1;
    if (next == m_index) return;
    PlayIndex(next, /*resume=*/false);   // 步进不续播
}

// 【连下播】：循环关 = 播完自动接下一个（首尾环绕，走 StepFile 同一套环绕规则）；
// 循环开 = 当前文件从头重播，连下播闲置。两条路互斥，不会同时发生。
void App::Advance() {
    if (!m_player.Opened()) return;
    if (m_loop) {
        m_player.Seek(0);
        return;
    }
    if (m_files.size() > 1) StepFile(+1);
    else m_finished = true;   // 目录里只有这一个：无处可接，停在尾帧
}

// 键盘快进退 = 时长的百分比（←/→ 1%，↑/↓ 10%，ini 里可改）。
// 不用固定秒数：5 秒的片按 5 秒一步等于"一步到头"，而 2 小时的片按 1% 是 72 秒——
// 精确定位交给进度条手动点，键盘只管快速预览，所以两头都不加夹取。
void App::SeekByPercent(double pct, int sign) {
    const double dur = m_player.Duration();
    if (!(dur > 0.0) || !(pct > 0.0)) return;   // 时长未知（刚打开/流）：没有百分比可算，不动
    m_player.SeekRelative(sign * dur * pct / 100.0);
    m_advancePosted = false;
    m_dirty = true;
}

void App::StepSpeed(int dir) {
    double s = m_player.Speed() + 0.1 * dir;
    if (s < 0.1) s = 0.1;
    m_player.SetSpeed(s);
    m_dirty = true;
}

void App::BeginSpeedHold(int dir) {
    m_speedHold = true;
    m_speedDir = dir;
    SetTimer(m_hwnd, 2, 400, nullptr);   // 先等 400ms 再开始连发
    SetCapture(m_hwnd);
}

void App::EndSpeedHold() {
    if (!m_speedHold) return;
    m_speedHold = false;
    KillTimer(m_hwnd, 2);
}

void App::TogglePause() {
    if (!m_player.Opened()) return;
    if (m_player.Eof()) {
        // 停在结尾时按空格 = 从头再放一遍，而不是对着死画面空切暂停
        m_player.Seek(0);
        m_player.SetPaused(false);
        m_finished = false;
        m_advancePosted = false;
        m_dirty = true;
        return;
    }
    m_player.TogglePause();
    m_dirty = true;
}

// 底栏显示/隐藏。底栏是实体的一行（不是浮层），所以隐藏 = 画布长回整个客户区，
// 画面按新画布重新适配（k=1 仍是"适配画布"）。进度照走、连下播照排、按键照收。
// 隐藏时命中区返回无效（LayoutForHit）→ 那块区域归画面，可拖窗/缩放/双击全屏。
void App::ToggleHud() {
    // 当前恰好在「实际尺寸」（1 视频像素 = 1 屏幕像素）时，画布一换 s 就变了，
    // 记一下这个状态，切换后把 k 重新对准新画布的 1/s —— 否则右键的「实际尺寸 ↔ 适配」会认不出它。
    const double sOld = FitScale();
    const bool atActual = sOld > 0.0 && std::fabs(m_k.load() - (float)(1.0 / sOld)) <= 0.01f;
    m_hudHidden = !m_hudHidden;
    if (atActual) {
        const double sNew = FitScale();
        if (sNew > 0.0) m_k = (float)(1.0 / sNew);
    }
    if (m_hudHidden) {
        m_hoverBar = false;
        if (m_dragSeek) {   // 拖动中途隐藏底栏：先把预览收尾，否则 scrubbing 会一直挂着
            m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
            m_scrubSec = -1.0;
        }
        m_dragSeek = false;
    }
    ClampPan();   // 画布高度变了，位移边界跟着变
    m_dirty = true;
}

void App::ToggleMaximize() {
    // 最大化/还原（系统标准窗口）；全屏时先把全屏退掉。回车、双击切最大化时都走这里。
    if (m_fullscreen) { ToggleFullscreen(); m_dirty = true; return; }
    ShowWindow(m_hwnd, IsZoomed(m_hwnd) ? SW_RESTORE : SW_MAXIMIZE);
    m_dirty = true;
}

// 双击：真全屏 = 无边框 + 铺满监视器的 rcMonitor（不是 rcWork，任务栏也盖住）+ 置顶。
void App::ToggleFullscreen() {
    if (!m_fullscreen) {
        if (!GetWindowPlacement(m_hwnd, &m_fsPl)) return;
        m_fsStyle = GetWindowLongPtrW(m_hwnd, GWL_STYLE);
        m_fsExStyle = GetWindowLongPtrW(m_hwnd, GWL_EXSTYLE);
        if (!ClientRectOnScreen(m_hwnd, m_fsClient)) m_fsClient = RECT{ 0, 0, 0, 0 };

        MONITORINFO mi{ sizeof(mi) };
        if (!GetMonitorInfoW(MonitorFromWindow(m_hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return;
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, WS_POPUP | WS_VISIBLE | WS_CLIPCHILDREN | WS_MINIMIZEBOX);
        // 同上：全屏也是一次整体覆盖 exstyle，WS_EX_ACCEPTFILES 必须跟着走
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, WS_EX_APPWINDOW | WS_EX_ACCEPTFILES | WS_EX_TOPMOST);
        SetWindowPos(m_hwnd, HWND_TOPMOST, mi.rcMonitor.left, mi.rcMonitor.top,
                     mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top,
                     SWP_FRAMECHANGED | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        m_fullscreen = true;
        m_cfg.fullscreen = true;
    } else {
        // 退回全屏前的样子（style / 摆放原样还回）
        SetWindowLongPtrW(m_hwnd, GWL_STYLE, m_fsStyle);
        SetWindowLongPtrW(m_hwnd, GWL_EXSTYLE, m_fsExStyle);
        m_fullscreen = false;
        m_cfg.fullscreen = false;
        SetWindowPlacement(m_hwnd, &m_fsPl);
        SetWindowPos(m_hwnd, HWND_NOTOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    m_dirty = true;
}

void App::RequestScreenshot() {
    if (!m_player.Opened()) return;
    std::wstring dir = DirOf(m_player.Path());
    std::wstring name = StemOf(m_player.Path()) + L"_" +
                        Utf8ToWide(FormatTimeFile(m_player.Clock())) + L".png";
    m_shotPath = UniquePath(dir + L"\\" + name);
    m_shotRequest = true;
}

void App::OpenMediaDialog() {
    wchar_t buf[MAX_PATH] = L"";
    OPENFILENAMEW ofn{ sizeof(ofn) };
    ofn.hwndOwner = m_hwnd;
    ofn.lpstrFilter = L"视频文件\0*.mp4;*.mkv;*.avi;*.mov;*.webm;*.flv;*.wmv;*.m4v;*.ts;*.m2ts;*.mpg;*.mpeg;*.3gp\0所有文件\0*.*\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) OpenPath(buf);
}

void App::LoadSubtitle(const std::wstring& path) {
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(m_subMtx);
        ok = m_sub.Load(path);
    }
    if (!ok) {
        MessageBoxW(m_hwnd, L"无法载入该字幕文件", L"VideoPlayer", MB_ICONWARNING);
        return;
    }
    m_dirty = true;
}

void App::OpenSubDialog() {
    if (!m_player.Opened()) return;
    const std::wstring dir = DirOf(m_player.Path());
    wchar_t buf[MAX_PATH] = L"";
    OPENFILENAMEW ofn{ sizeof(ofn) };
    ofn.hwndOwner = m_hwnd;
    ofn.lpstrFilter = L"字幕文件\0*.ass;*.ssa;*.srt;*.vtt;*.sub;*.smi;*.sbv\0所有文件\0*.*\0\0";
    ofn.lpstrFile = buf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = dir.c_str();
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&ofn)) LoadSubtitle(buf);
}

// 右键菜单整块删除：右键 = HOME（ResetView），打开/字幕/截图交给 F3/F4/F12，循环/静音点底栏图标。

LRESULT App::Handle(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    // 窗口就是标准 WS_OVERLAPPEDWINDOW（无边框/F11 已删，2026-12-17）：
    // 标题栏、边框、系统菜单、任务栏、双击标题栏最大化/还原全交给系统
    case WM_GETMINMAXINFO: {
        auto* mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 320;
        mmi->ptMinTrackSize.y = 180;   // 与 WM_SIZING 的下限一致
        return 0;
    }

    // 拖边/拖角：**默认自由**（窗口是用户的地盘，想拉成什么比例就什么比例）；
    // 按住 Shift 才把客户区锁在视频比例上（外框 = 客户区 + 当前 DPI 实测的边框厚度）。
    // 有边框、最大化、画面缩放过，AspectLocked() 全返回 false —— 那时按 Shift 也不锁。
    case WM_SIZING: {
        if ((GetKeyState(VK_SHIFT) & 0x8000) == 0) return TRUE;   // 没按 Shift：交给系统原样拖
        if (!AspectLocked()) return TRUE;
        RECT* r = (RECT*)lp;
        int fx = 0, fy = 0;
        FrameExtents(hwnd, fx, fy);
        RECT cr{};
        GetClientRect(hwnd, &cr);
        const int baseW = cr.right > 0 ? cr.right : 1;
        const int baseH = cr.bottom > 0 ? cr.bottom : 1;
        const double aspect = EffectiveAspect();
        int cw = (r->right - r->left) - fx;
        int ch = (r->bottom - r->top) - fy;

        // 拖哪条边就以哪个轴为准；拖角时取变化更明显的那个轴，另一轴按比例算出来
        const UINT edge = (UINT)wp;
        const bool horizontal = (edge == WMSZ_LEFT || edge == WMSZ_RIGHT);
        const bool vertical = (edge == WMSZ_TOP || edge == WMSZ_BOTTOM);
        bool useW;
        if (horizontal) useW = true;
        else if (vertical) useW = false;
        else useW = std::fabs((double)cw / baseW - 1.0) >= std::fabs((double)ch / baseH - 1.0);

        if (useW) ch = (int)std::lround(cw / aspect);
        else cw = (int)std::lround(ch * aspect);

        // 客户区下限 320x180，两轴都保证；按比例修正后可能再次越界，再修一次
        if (cw < 320) { cw = 320; ch = (int)std::lround(cw / aspect); }
        if (ch < 180) { ch = 180; cw = (int)std::lround(ch * aspect); }

        // 上限：工作区。比例锁把窗口撑到屏幕外没有意义（4:3 拉到 1500 宽要 1125 高，屏幕放不下），
        // 所以超出时按比例两头一起收，比例仍然不乱，窗口也还看得见。
        // 用「窗口所在那台显示器」的工作区：副屏拖到头不该被主屏 1920×1040 封顶。
        RECT work{};
        MONITORINFO mi{ sizeof(MONITORINFO) };
        if (GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) {
            work = mi.rcWork;
            const int maxCW = (work.right - work.left) - fx;
            const int maxCH = (work.bottom - work.top) - fy;
            if (maxCW > 0 && maxCH > 0) {
                if (cw > maxCW) { cw = maxCW; ch = (int)std::lround(cw / aspect); }
                if (ch > maxCH) { ch = maxCH; cw = (int)std::lround(ch * aspect); }
            }
        }

        // 锚住"没被拖"的那条边/那个角，窗口不会跳着走
        switch (edge) {
        case WMSZ_LEFT:        r->left = r->right - (cw + fx); r->bottom = r->top + (ch + fy); break;
        case WMSZ_RIGHT:       r->right = r->left + (cw + fx); r->bottom = r->top + (ch + fy); break;
        case WMSZ_TOP:         r->top = r->bottom - (ch + fy); r->right = r->left + (cw + fx); break;
        case WMSZ_BOTTOM:      r->bottom = r->top + (ch + fy); r->right = r->left + (cw + fx); break;
        case WMSZ_TOPLEFT:     r->left = r->right - (cw + fx); r->top = r->bottom - (ch + fy); break;
        case WMSZ_TOPRIGHT:    r->right = r->left + (cw + fx); r->top = r->bottom - (ch + fy); break;
        case WMSZ_BOTTOMLEFT:  r->left = r->right - (cw + fx); r->bottom = r->top + (ch + fy); break;
        case WMSZ_BOTTOMRIGHT: r->right = r->left + (cw + fx); r->bottom = r->top + (ch + fy); break;
        default: break;
        }
        return TRUE;
    }

    // 手动拖边/挪位结束：用户自己定的客户区成为新的画框基准。
    case WM_EXITSIZEMOVE: {
        if (!m_fullscreen) SyncFrameFromClient();
        break;
    }

    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            m_newW = LOWORD(lp);
            m_newH = HIWORD(lp);
            m_pendingResize = true;
            m_dirty = true;
        }
        return 0;

    case WM_DPICHANGED: {
        m_dpi = (float)HIWORD(wp);
        RECT* r = (RECT*)lp;
        SetWindowPos(hwnd, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        m_dirty = true;
        return 0;
    }

    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_MOUSEACTIVATE: return MA_ACTIVATE;

    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            if (m_clickPending) {
                m_clickPending = false;
                TogglePause();
            }
        } else if (wp == 2 && m_speedHold) {
            if (m_player.Opened()) StepSpeed(m_speedDir);
            SetTimer(hwnd, 2, 100, nullptr);   // 按住连发：每 100ms 一档
        }
        return 0;

    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        // 侧边悬停翻页箭头：光标在画布（底栏以上）最左/最右 96·d 的竖条里就亮 ◀ / ▶。
        // 拖拽/按住时不更新（避免拖窗时跟着窗口坐标乱闪）。
        {
            int side = 0;
            if (!m_mmbDown && !m_lbDown && !m_dragPan && !m_dragSeek && m_k.load() <= 1.001f) {
                const RECT cv = CanvasRect();
                const int W = (int)(cv.right - cv.left);
                const float zone = 210.0f * (m_dpi / 96.0f);
                if (p.y >= cv.top && p.y < cv.bottom && p.x >= 0 && p.x < W) {
                    if (p.x <= zone) side = -1;
                    else if (p.x >= W - zone) side = +1;
                }
            }
            // 只记状态，不在这里置脏位：由渲染线程逐轮比对变化后自己决定重画（鼠标移动风暴不再直接驱动重绘）。
            if (side != m_sideHover.load()) m_sideHover = side;
            if (side != 0) {
                TRACKMOUSEEVENT tme{ sizeof(tme) };
                tme.dwFlags = TME_LEAVE;
                tme.hwndTrack = hwnd;
                TrackMouseEvent(&tme);
            }
        }
        // 按住滚轮左右拖 = 平移时间轴（Blender view2d 的 VIEW2D_OT_pan）：
// view_pan_apply_ex() 就是 `cur.xmin += dx; cur.xmax += dx`，两端一起移、跨度不变。
// 内 容跟手走：往右拖，视窗往片头方向退（画面向右滑）。
        if (m_mmbDown) {
            double dur = m_player.Duration();
            HudLayout L = LayoutForHit();
            if (dur > 0 && L.valid) {
                const float w = L.track.right - L.track.left;
                const double span = ViewSpan();
                if (w > 0) {
                    const double dx = (double)(p.x - m_mmbX) * (span / (double)w);   // 像素 → 秒
                    m_viewStart = std::clamp(m_mmbStart0 - dx, 0.0, std::max(0.0, dur - span));
                    m_zoomT = GetTickCount64();
                    m_dirty = true;
                }
            }
            return 0;
        }
        if (m_lbDown && !m_dragPan && !m_winDragMoved) {
            POINT cur{};
            GetCursorPos(&cur);
            if (std::abs(cur.x - m_dragOrigin.x) >= GetSystemMetrics(SM_CXDRAG) ||
                std::abs(cur.y - m_dragOrigin.y) >= GetSystemMetrics(SM_CYDRAG)) {
                m_winDragMoved = true;   // 越阈值 = 拖，不再算单击
                if (!IsZoomed(hwnd) && !m_fullscreen) m_dragWin = true;
            }
        }
        if (m_dragWin) {
            POINT cur{};
            GetCursorPos(&cur);
            int nx = m_winOrigin.left + (cur.x - m_dragOrigin.x);
            int ny = m_winOrigin.top + (cur.y - m_dragOrigin.y);
            SetWindowPos(hwnd, nullptr, nx, ny, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            return 0;
        }
        if (m_dragPan) {
            m_ox = m_originOx + (float)(p.x - m_dragOrigin.x);
            m_oy = m_originOy + (float)(p.y - m_dragOrigin.y);
            ClampPan();
            m_dirty = true;
            return 0;
        }
        if (m_dragSeek) {
            m_hoverX = (float)p.x;
            m_hoverBar = true;
            // 拖动预览：目标量化到帧，变一格才发一次。发的是 Scrub（只丢帧不回头重建），
            // 松手再 EndScrub 补一次完整 seek。
            const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
            const double t = std::round(TimeAtX((float)p.x) * fps) / fps;
            if (std::abs(t - m_scrubSec) > 1e-9) {
                m_scrubSec = t;
                m_player.Scrub(t);
            }
            m_advancePosted = false;
            m_dirty = true;
            return 0;
        }

        HudLayout L = LayoutForHit();
        bool overBar = L.valid && p.y >= L.bar.top;
        if (overBar != m_hoverBar || (overBar && (int)m_hoverX != (int)p.x)) {
            m_hoverBar = overBar;
            m_hoverX = (float)p.x;
            m_dirty = true;   // 指针没跨像素就不重画：悬停提示只按像素变化刷新
        }

        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }

    case WM_MOUSELEAVE:
        m_hoverBar = false;
        m_sideHover = 0;
        m_dirty = true;
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        HudLayout L = LayoutForHit();

        if (L.valid && p.y >= L.bar.top) {
            // 没有视频源：整块进度板关闭，点击不接（不翻页、不改循环、不拖进度、不静音）
            if (!m_player.Opened()) return 0;
            auto in = [&](const HudRect& r) {
                return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom;
            };
            // ◀ ▶ 暂时隐藏闲置：L.btnPrev / L.btnNext 几何仍保留在 HudLayout 里，但不画也不接点击。
            if (in(L.btnPlay)) {
                TogglePause();
                return 0;
            }
            if (in(L.speed)) {
                // 点倍速数字：回 x1.0；已经在 1.0 就什么都不做（不脏帧、不调 mpv）
                if (std::fabs(m_player.Speed() - 1.0) > 0.0005) {
                    m_player.SetSpeed(1.0);
                    m_dirty = true;
                }
                return 0;
            }
            if (in(L.btnSlow)) {
                StepSpeed(-1);
                BeginSpeedHold(-1);
                return 0;
            }
            if (in(L.btnFast)) {
                StepSpeed(+1);
                BeginSpeedHold(+1);
                return 0;
            }
            if (in(L.btnLoop)) {
                m_loop = !m_loop;
                m_player.SetLoop(m_loop);   // 立刻交给 mpv（loop-file），不只是画个高亮
                m_dirty = true;
                return 0;
            }
            if (in(L.btnMute)) {
                m_muted = !m_muted;
                m_player.SetMuted(m_muted);
                m_audio.SetMuted(m_muted);
                m_dirty = true;
                return 0;
            }
            // 第二行进度条与第三行时间轴同轴：两处都能点击/拖动跳转（TimeAtX 只认 x）
            if (in(L.track) || in(L.ruler)) {
                m_dragSeek = true;
                SetCapture(hwnd);
                // 按下即进入预览态：跟手的那一帧先进来，松手才做完整 seek
                const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
                m_scrubSec = std::round(TimeAtX((float)p.x) * fps) / fps;
                m_player.Scrub(m_scrubSec);
                m_advancePosted = false;
                m_dirty = true;
                return 0;
            }
            return 0;
        }

        // 侧边箭头：点中箭头 = 和底栏 ◀ ▶ 一样，上/下一个文件（不算画面单击、不进拖窗）
        if (m_sideHover.load() != 0 && m_k.load() <= 1.001f) {
            const int sd = m_sideHover.load();
            const HudRect a = SideArrowRect(sd);
            if (p.x >= a.left && p.x <= a.right && p.y >= a.top && p.y <= a.bottom) {
                if (sd < 0) StepFile(-1); else StepFile(+1);
                return 0;
            }
        }
        // 画面已缩放（k > 1）→ 拖动是平移画面（Blender 语义），不是拖窗口，也不算单击。
        // 画面未缩放：按下先记着，越过系统拖动阈值才算拖（只有非最大化/非全屏能拖窗）；
        // 松手没拖 = 单击 → 等一个双击窗口期，没等到双击就播放/暂停。
        const bool viewZoomed = m_k > 1.001f;
        if (viewZoomed) {
            m_dragPan = true;
            m_dragOrigin = p;
            m_originOx = m_ox;
            m_originOy = m_oy;
            SetCapture(hwnd);
        } else {
            m_lbDown = true;
            m_clickRevertTick = 0;
            m_downTick = GetTickCount64();
            m_winDragMoved = false;
            m_clickPending = false;
            KillTimer(hwnd, 1);
            POINT cur{};
            GetCursorPos(&cur);
            m_dragOrigin = cur;
            GetWindowRect(hwnd, &m_winOrigin);
            SetCapture(hwnd);
        }
        return 0;
    }

    case WM_LBUTTONUP: {
        if (m_speedHold) {
            EndSpeedHold();
            ReleaseCapture();
            return 0;
        }
        const bool had = m_dragSeek || m_dragPan || m_dragWin;
        if (m_dragSeek) {
            // 松手补一次完整 seek：音频重置、字幕按新位置重解、时钟对齐
            m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
            m_scrubSec = -1.0;
            m_dirty = true;
        }
        const bool hadDown = m_lbDown;
        // 未缩放画面的单击 = 松手没拖 + 按住不足 500ms（按住 ≥500ms 视为「按住等待」，松手作废）
        const bool click = m_lbDown && !m_winDragMoved && (GetTickCount64() - m_downTick) < 500;
        m_lbDown = false;
        m_winDragMoved = false;
        m_dragPan = m_dragWin = m_dragSeek = false;
        if (had || hadDown) ReleaseCapture();
        if (click) {
            // 先等 dblclick_ms（[keys]，默认 300ms）：期间来了 WM_LBUTTONDBLCLK 就作废，否则到点才播放/暂停。
            if (m_cfg.dblclickMs <= 0) {
                TogglePause();   // 不等：立即响应；若这一下其实是双击的前半，WM_LBUTTONDBLCLK 会通知撤销
                m_clickRevertTick = GetTickCount64();
            } else {
                m_clickPending = true;
                SetTimer(hwnd, 1, (UINT)m_cfg.dblclickMs, nullptr);
            }
        }
        return 0;
    }

    // 捕获被别人拿走（Alt-Tab、弹出对话框、另一个窗口抢捕获）时不会再有 LBUTTONUP：
    // 不在这里收尾，拖拽状态就一直为真——鼠标一动进度乱跳 / 窗口跟着跑。
    case WM_CAPTURECHANGED:
        if ((HWND)lp != hwnd) {
            if (m_dragSeek) {
                m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
                m_scrubSec = -1.0;
            }
            if (m_speedHold) EndSpeedHold();
            m_dragPan = m_dragWin = m_dragSeek = false;
            m_lbDown = false;
            m_winDragMoved = false;
            m_dirty = true;
        }
        return 0;

    case WM_LBUTTONDBLCLK: {
        {
            POINT p2{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            HudLayout L2 = LayoutForHit();
            if (L2.valid && p2.y >= L2.bar.top && m_player.Opened()) {
                auto in2 = [&](const HudRect& r) {
                    return p2.x >= r.left && p2.x <= r.right && p2.y >= r.top && p2.y <= r.bottom;
                };
                if (in2(L2.btnPlay)) { TogglePause(); return 0; }
                if (in2(L2.speed)) {
                    if (std::fabs(m_player.Speed() - 1.0) > 0.0005) {
                        m_player.SetSpeed(1.0);
                        m_dirty = true;
                    }
                    return 0;
                }
                if (in2(L2.btnSlow)) { StepSpeed(-1); BeginSpeedHold(-1); return 0; }
                if (in2(L2.btnFast)) { StepSpeed(+1); BeginSpeedHold(+1); return 0; }
            }
        }
        // 侧边箭头上双击：免疫穿透到画面（不切全屏/最大化），第二下仍按箭头语义翻文件
        {
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            HudLayout L0 = LayoutForHit();
            if (!(L0.valid && p.y >= L0.bar.top) && m_k.load() <= 1.001f) {
                for (int sd = -1; sd <= 1; sd += 2) {
                    const HudRect a = SideArrowRect(sd);
                    if (p.x >= a.left && p.x <= a.right && p.y >= a.top && p.y <= a.bottom) {
                        if (m_clickPending) { m_clickPending = false; KillTimer(hwnd, 1); }
                        m_clickRevertTick = 0;
                        if (m_player.Opened()) { if (sd < 0) StepFile(-1); else StepFile(+1); }
                        return 0;
                    }
                }
            }
        }
        if (m_clickPending) { m_clickPending = false; KillTimer(hwnd, 1); }   // 双击来了：取消挂着的单击
        // dblclick_ms=0（立即响应）时，前面那次松手已经切换过播放/暂停；双击来了 = 画面要换窗口态，
        // 通知播放头把刚才那一次撤销（再切一次回去），双击只切窗口、不动播放状态。
        if (m_clickRevertTick && GetTickCount64() - m_clickRevertTick <= (uint64_t)GetDoubleClickTime() + 100u) {
            m_clickRevertTick = 0;
            TogglePause();
        } else {
            m_clickRevertTick = 0;
        }
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        HudLayout L = LayoutForHit();
        // 在轨道/时间轴行（第二、三行）双击：时间轴缩放归 1（回到全片铺满），不触发真全屏；
            // 第一行按钮区（如播放/暂停）不属于轨道，双击不能重置进度板。
        if (L.valid && p.y >= L.track.top && p.x >= L.track.left && p.x <= L.track.right) {
            m_stretch = 1.0;
            m_viewStart = 0.0;
            m_dirty = true;
            return 0;
        }
        if (!(L.valid && p.y >= L.bar.top)) { if (m_cfg.dblclickFullscreen) ToggleFullscreen(); else ToggleMaximize(); }   // 双击：全屏/最大化（ini [keys] dblclick）
        return 0;
    }

    // 标题栏双击：有边框时双击标题 = 真全屏（不走系统的「最大化」）
    case WM_NCLBUTTONDBLCLK: {
        if (SendMessageW(hwnd, WM_NCHITTEST, 0, lp) == HTCAPTION) { if (m_cfg.dblclickFullscreen) ToggleFullscreen(); else ToggleMaximize(); return 0; }
        break;
    }

    case WM_RBUTTONUP: {
        // 右键 = 「眼前这块东西」在两种状态之间来回：
        //   底栏上：时间轴全片铺满  ←→  放大到上限（一格一帧，约 max_frames 帧可见）
        //   画面上：适配窗口        ←→  实际尺寸（1 视频像素 = 1 屏幕像素，窗口不动）
        // 两者互不牵连：缩时间轴不会清掉画面缩放，反之亦然。
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        HudLayout L = LayoutForHit();
        if (L.valid && p.y >= L.bar.top) {
            const double minSpan = MinSpanSeconds();
            // 已经贴在最大放大 → 回全片；否则一路放大到上限（锚在播放头那一格上）
            if (minSpan > 0.0 && ViewSpan() <= minSpan * 1.02) {
                ResetTimeline();
            } else {
                const double span = ViewSpan();
                const double pos = m_player.Clock();
                float f = span > 0.0 ? (float)((pos - m_viewStart.load()) / span) : 0.5f;
                f = std::clamp(f, 0.0f, 1.0f);
                const float ax = L.track.left + f * (float)(L.track.right - L.track.left);
                StretchToSpan(0.0, ax);   // 0 → 内部 clamp 到 minSpan，就是"上限"
            }
        } else {
            const double s = FitScale();
            const float kActual = s > 0.0 ? (float)(1.0 / s) : 1.0f;
            // 只有未缩放（k=1，适配窗口）→ 切到视频实际尺寸；
            // 已缩放（含实际尺寸与任意滚轮缩放）→ 一律回"适配窗口"。
            if (std::fabs(m_k.load() - 1.0f) <= 1e-4f) {
                m_k = kActual;
                m_ox = 0.0f;
                m_oy = 0.0f;
            } else {
                ResetView();
            }
            m_dirty = true;
        }
        return 0;
    }

    case WM_MOUSEWHEEL: {
        if (!m_player.Opened()) return 0;   // 空窗口：滚轮什么都不做（之前空画面也能把 k 推上去）
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        ScreenToClient(hwnd, &p);
        int delta = GET_WHEEL_DELTA_WPARAM(wp);
        float f = delta > 0 ? 1.1f : 1.0f / 1.1f;
        HudLayout L = LayoutForHit();
        // 底栏轨道上滚轮 = 时间轴缩放（以光标所在时刻为锚点，两端锁在片头/片尾内）；
        // 底栏其它位置与画面上滚轮 = 画面缩放。步长取 Blender 的 view_zoomfac_default
        // （0.0375，等效 1.075），不是 1.2：Blender 一格一格挪的手感。
        if (L.valid && p.y >= L.bar.top) {
            if (p.x >= L.track.left && p.x <= L.track.right)
                SetStretch(m_stretch * (delta > 0 ? 1.075 : 1.0 / 1.075), (float)p.x);
        } else {
            ApplyZoom(f, (float)p.x, (float)p.y);
        }
        return 0;
    }

    // 按住滚轮：开始平移时间轴（不改变播放位置，不触发画面缩放）
    case WM_MBUTTONDOWN: {
        if (!m_player.Opened()) return 0;
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        HudLayout L = LayoutForHit();
        if (L.valid && p.y >= L.bar.top) {
            m_mmbDown = true;
            m_mmbX = p.x;
            m_mmbStart0 = m_viewStart;
            SetCapture(hwnd);
            return 0;
        }
        break;
    }

    case WM_MBUTTONUP:
        if (m_mmbDown) {
            m_mmbDown = false;
            ReleaseCapture();
            return 0;
        }
        break;

    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {          // Alt 处于按下状态时，空格走 WM_SYSKEYDOWN
        // 有模态框（打开失败提示）时主窗口是禁用态：此时一律吞掉快捷键。
        // 否则在弹框期间最大化/还原会把这个模态框的按钮搅成"点了没反应"（实测：
        // 弹框里按回车 5 次后再发 BM_CLICK 关不掉，真鼠标还能点）。真实用户
        // 敲键盘时消息本来进的是对话框，这里只挡合成/残留消息。
        if (!IsWindowEnabled(hwnd)) return 0;
        // Ctrl 现在没有任何组合：它单独一个键 = 进度板显示/隐藏（松手时切换，见 WM_KEYUP）。
        if (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL) {
            m_ctrlDown = true;
            return 0;
        }
        // Alt 判定用「消息本身」而不是 GetKeyState：Alt 组合键到的是 WM_SYSKEYDOWN
        // （窗口过程里 lParam 的 bit29 就是 context code），这条通路永远自洽；
        // GetKeyState 取的是队列快照，遇到注入/远控/输入法改写时会与实际按键错位，
        // 表现为"按住 Alt 敲 + 没反应"。两者取或，任何一种成立都算 Alt。
        const bool alt = (msg == WM_SYSKEYDOWN) || ((GetKeyState(VK_MENU) & 0x8000) != 0);
        if (alt && (wp == VK_UP || wp == VK_DOWN)) {
            // Alt ↑ / ↓：字幕整体上下移 2px（正 = 往上）。按住不放时系统重复 keydown，自然连续移。
            m_subShift += (wp == VK_UP) ? 2 : -2;
            if (m_subShift > 400) m_subShift = 400;
            if (m_subShift < -400) m_subShift = -400;
            m_dirty = true;
            return 0;
        }
        switch (wp) {
        case VK_SPACE:
            TogglePause();                           // 与 mpv 一致：每个 keydown 都响应
            m_spaceFromKey = true;                   // 告诉随后的 WM_CHAR 别再切一次
            break;
        case VK_LEFT:  SeekByPercent(m_cfg.seekPctLeft, -1); break;
        case VK_RIGHT: SeekByPercent(m_cfg.seekPctLeft, +1); break;
        case VK_UP:    SeekByPercent(m_cfg.seekPctUp, +1); break;
        case VK_DOWN:  SeekByPercent(m_cfg.seekPctUp, -1); break;
        case VK_HOME:
            // Alt + HOME：字幕归零（字号增量 + 位移），和 Alt ↑↓ / Alt ± 是同一个键族：
            // Alt 限定"字幕"，HOME 就是"复位"。不加 Alt 时照旧复位整个视图与速度。
            if (alt) {
                if (m_subPx != 0 || m_subShift != 0) {
                    m_subPx = 0;
                    m_subShift = 0;
                    m_dirty = true;
                }
                break;
            }
            // HOME 也按光标分家：底栏上 = 时间轴归 1，画面上 = 画面归零 + 速度归 1。
            {
                POINT cp{};
                GetCursorPos(&cp);
                ScreenToClient(hwnd, &cp);
                HudLayout L = LayoutForHit();
                if (L.valid && cp.y >= L.bar.top) {
                    ResetTimeline();
                } else {
                    ResetView();
                    m_player.SetSpeed(1.0);
                }
            }
            break;
        // A/Z 与底栏 ◀ ▶ 同一语义：A = 上一个（首序时绕到尾序），Z = 下一个（尾序时绕回首序）
        case 'A': StepFile(-1); break;
        case 'Z': StepFile(+1); break;
        // 功能键：F3 打开、F4 字幕、F12 截图；回车 = 最大化/还原（与双击标题栏同一入口）
        case VK_F1:
            m_help = !m_help;   // 快捷信息：F1 开关，Esc 也能关
            m_dirty = true;
            break;
        case VK_ESCAPE:
            if (!m_cfg.escKey) break;   // ini [keys] esc=0：ESC 什么都不做
            // 帮助板开着时，Esc 只关帮助——人的惯性是"Esc 关掉眼前这块东西"，
            // 直接退程序等于把一次误按变成一次退出（片子进度全没了）。
            if (m_help) { m_help = false; m_dirty = true; break; }
            PostMessageW(hwnd, WM_CLOSE, 0, 0);   // 其余情况 Esc = 退出
            break;
        case VK_F3:  OpenMediaDialog(); break;
        case VK_F4:  OpenSubDialog(); break;
        case VK_F12: RequestScreenshot(); break;
        case VK_RETURN: case VK_SEPARATOR: if (m_cfg.enterFullscreen) ToggleFullscreen(); else ToggleMaximize(); break;
        // R / H / V：旋转、水平翻转、垂直翻转。三者都是「看画面」的操作，叠加生效。
        case 'R':
            m_rot = (m_rot + 90) % 360;   // 只转画面，不动窗口尺寸（适配只由手动拖边触发）
            m_dirty = true;
            break;
        case 'H':
            m_flipH = !m_flipH;
            m_dirty = true;
            break;
        case 'S': CycleSubtitle(); break;   // 内嵌字幕轨循环：关 → 1 → 2 → …
        case 'V':
            m_flipV = !m_flipV;
            m_dirty = true;
            break;
        case VK_OEM_PLUS: case VK_ADD:
            if (alt) {                       // Alt + +（含小键盘 +）：字幕字号 +2px
                m_subPx = std::min(m_subPx + 2, 200);
                m_dirty = true;
                break;
            }
            m_player.SetSpeed(m_player.Speed() + 0.1);
            m_dirty = true;
            break;
        case VK_OEM_MINUS: case VK_SUBTRACT:
            if (alt) {                       // Alt + -（含小键盘 -）：字幕字号 -2px
                m_subPx = std::max(m_subPx - 2, -14);
                m_dirty = true;
                break;
            }
            m_player.SetSpeed(m_player.Speed() - 0.1);
            m_dirty = true;
            break;
        default: return DefWindowProcW(hwnd, msg, wp, lp);
        }
        return 0;
    }

    case WM_KEYUP:
    case WM_SYSKEYUP:
        // 松 Ctrl 就切进度板：现在 Ctrl 没有任何组合键，按下即"这就是 Ctrl 的用途"
        if (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL) {
            const bool tapped = m_ctrlDown;
            m_ctrlDown = false;
            if (tapped) ToggleHud();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_CHAR:
        // 兜底：万一 WM_KEYDOWN 被输入法/系统吞掉，字符消息仍是空格，就在这里补一次切换
        if (wp == L' ') {
            if (m_spaceFromKey) m_spaceFromKey = false;
            else TogglePause();
        }
        return 0;   // 其余字符吞掉，避免系统响铃

    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
        if (n > 0) {
            UINT len = DragQueryFileW(hd, 0, nullptr, 0);
            std::wstring path(len, L'\0');
            DragQueryFileW(hd, 0, path.data(), len + 1);
            DragFinish(hd);
            SetForegroundWindow(hwnd);
            OpenPath(path);
            return 0;
        }
        DragFinish(hd);
        return 0;
    }

    case WM_APP_MPV_FRAME:
        // mpv 从它自己的线程告诉我们「有下一帧要画」：立脏位，交给渲染线程
        m_dirty = true;
        return 0;

    case WM_APP_OPEN_FAIL: {
        // 异步开片失败（文件损坏 / 无解码器）：带到引擎原话，别只说"打不开"
        std::wstring msg = L"无法打开该文件";
        const std::string e = m_player.LastError();
        if (!e.empty()) msg += L"\n\n" + Utf8ToWide(e);
        m_player.Close();
        ClearFreeze();
        MessageBoxW(m_hwnd, msg.c_str(), L"VideoPlayer", MB_ICONWARNING);
        return 0;
    }

    case WM_APP_ADVANCE:
        m_advancePosted = false;
        Advance();
        return 0;

    case WM_CLOSE: {
        // 关窗口时把「还原态矩形 + 是否最大化 + 循环/静音」写进 exe 同级的 VideoPlayer.ini。
        // rcNormalPosition 就是还原后的矩形：最大化状态下关掉，下次仍以最大化开、还原时回到原尺寸。
        WINDOWPLACEMENT wp{ sizeof(wp) };
        if (m_fullscreen) {
            // 全屏时窗口摆放是临时值，存进全屏前那块客户区
            m_cfg.rect = m_fsClient;
            m_cfg.hasRect = (m_cfg.rect.right > m_cfg.rect.left);
            m_cfg.maximized = (m_fsPl.showCmd == SW_SHOWMAXIMIZED);
        } else if (GetWindowPlacement(hwnd, &wp)) {
            m_cfg.rect = wp.rcNormalPosition;                 // 最大化时这是"还原后的外框"
            AdjustRectByFrame(hwnd, m_cfg.rect, false);       // 外框 → 客户区，ini 只存客户区
            m_cfg.hasRect = true;
            m_cfg.maximized = (wp.showCmd == SW_SHOWMAXIMIZED);
        }
        m_cfg.fullscreen = m_fullscreen;
        m_cfg.loop = m_loop;
        m_cfg.muted = m_muted;
        m_cfg.hudHidden = m_hudHidden;
        m_cfg.subPx = m_subPx;
        m_cfg.subShift = m_subShift;
        SavePlayPos();   // 停在哪写进 VideoPlayer.db（位置，不是 ini：ini 只管界面状态）
        // 多个实例并存时：先关的那几个不写，只留最后关的那个写（它自己的矩形与开关）
        SaveSettingsIfLast();

        StopRender();
        m_player.Close();
        DestroyWindow(hwnd);
        return 0;
    }

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;

    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}


