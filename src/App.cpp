#include "App.h"
#include "Util.h"

#include <dwmapi.h>
#include <imm.h>

// 标题栏跟视图一个色：系统默认标题栏是白底黑字，和视图背景（btheme::window_back 0x1d1d1d）打架。
// 本机是 Win10 21H2（19044）：DWMWA_CAPTION_COLOR/TEXT_COLOR 是 Win11 才有（返回 E_INVALIDARG），
// 能用的只有 DWMWA_USE_IMMERSIVE_DARK_MODE —— 深色底 + 白字 + 白图标，与视图背景几乎同色。
static void ApplyDarkCaption(HWND hwnd) {
    BOOL dark = TRUE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE（20H1 起），19 = 1809 的旧编号
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark))))
        DwmSetWindowAttribute(hwnd, 19, &dark, sizeof(dark));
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
    m_dpi = (float)GetDpiForWindow(m_hwnd);

    // ini 里的开关：循环/静音套上，避免和默认值打架
    m_loop = m_cfg.loop;
    m_muted = m_cfg.muted;
    m_volume = m_cfg.volume;
    m_hudHidden = m_cfg.hudHidden;   // 底栏隐藏状态跟着 ini 走（极客风俗：关掉就关掉）
    m_subPx = m_cfg.subPx;
    m_subShift = m_cfg.subShift;
    m_player.SetMuted(m_muted);
    m_player.SetLoop(m_loop);      // ini 里的 loop 要真的交给 mpv，光在 App 里记一个 bool 不循环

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
    ApplyAccent();

    // 先把引擎立起来再进消息循环：mpv 起不来（缺后端/缺 DLL/设备不支持）当场报，
    // 不要等到用户双击一个视频才发现"什么都没发生"。
    if (!m_player.PreInit(&m_gfx)) {
        std::wstring msg = L"mpv 引擎初始化失败";
        const std::string e = m_player.LastError();
        if (!e.empty()) msg += L"\n\n" + Utf8ToWide(e);
        MessageBoxW(m_hwnd, msg.c_str(), L"VideoPlayer", MB_ICONERROR);
        return 1;
    }
    m_player.SetMuted(m_muted);
    m_player.SetVolume((double)m_volume.load());
    ApplySavedAudioDevice();   // ini audio_device → mpv；设备已拔掉/名字失效则回 auto
    if (m_cfg.audio) m_player.SetAudio(true);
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
    m_lastActivity = GetTickCount64();
    m_hudAutoHidden = false;
    EvaluateIdle();   // 启动即把指针 2 秒计时挂上（不需要先动一下鼠标）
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
    m_hud.Shutdown();
    m_r2d.shutdown();
    m_gfx.Shutdown();
    CoUninitialize();
    return 0;
}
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
void App::StepSpeed(int dir) {
    // « / » 使用 [playback] speed_step（默认 ±1.0）
    StepSpeedBy(m_cfg.speedStep * dir);
}

void App::StepSpeedBy(double delta) {
    double s = m_player.Speed() + delta;
    if (s < 0.1) s = 0.1;
    if (s > m_cfg.speedMax) s = m_cfg.speedMax;
    m_player.SetSpeed(s);
    m_dirty = true;
}

void App::BeginSpeedHold(int dir, double delta) {
    m_speedHold = true;
    m_speedDir = dir;
    m_speedHoldDelta = delta;
    SetTimer(m_hwnd, 2, 400, nullptr);   // 先等 400ms 再开始连发
    SetCapture(m_hwnd);
}

void App::EndSpeedHold() {
    if (!m_speedHold) return;
    m_speedHold = false;
    KillTimer(m_hwnd, 2);
}
void App::ApplyMuted(bool muted) {
    m_muted = muted;
    m_player.SetMuted(muted);
    m_dirty = true;
}

void App::ApplyVolume(int volume, bool fromSlider) {
    volume = std::clamp(volume, 0, 100);
    m_volume = volume;
    m_player.SetVolume((double)volume);
    if (fromSlider) {
        // 拖滑块 >0 自动解除静音；拖到 0 视为静音（图标同步）
        if (volume == 0 && !m_muted.load()) ApplyMuted(true);
        else if (volume > 0 && m_muted.load()) ApplyMuted(false);
    }
    m_dirty = true;
}
void App::ApplyAccent() {
    const uint32_t rgb = m_cfg.accentRgb;
    m_hud.SetAccent(Color{ uint8_t((rgb >> 16) & 0xFF), uint8_t((rgb >> 8) & 0xFF),
                           uint8_t(rgb & 0xFF), 255 });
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

    case WM_SETCURSOR:
        // 指针闲置隐藏：只藏在本窗口客户区里，移动鼠标（WM_MOUSEMOVE）立即恢复。
        if (LOWORD(lp) == HTCLIENT && m_cursorHidden) {
            SetCursor(nullptr);
            return TRUE;
        }
        break;

    case WM_ACTIVATE:
        if (LOWORD(wp) == WA_INACTIVE) {
            m_cursorHidden = false;
            m_hoverBar = false;
            m_sideHover = 0;
            m_dirty = true;
        } else {
            m_lastActivity = GetTickCount64();
            EvaluateIdle();
        }
        break;

    case WM_TIMER:
        if (wp == 1) {
            KillTimer(hwnd, 1);
            if (m_clickPending) {
                m_clickPending = false;
                TogglePause();
            }
        } else if (wp == 2 && m_speedHold) {
            if (m_player.Opened()) StepSpeedBy(m_speedDir * m_speedHoldDelta);
            SetTimer(hwnd, 2, 100, nullptr);   // 按住连发：每 100ms 一档
        } else if (wp == 3) {
            KillTimer(hwnd, 3);
            EvaluateIdle();
        }
        return 0;

    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        TouchMouseActivity();   // 鼠标一动：指针和自动收起的进度板立即恢复，并从此刻重新计时
        if (m_setOpen) return HandleSettingsMouse(hwnd, msg, wp, lp);
        if (m_volBarDrag) {
            const HudLayout Lv = m_hud.HitLayout((float)m_gfx.Width(), (float)m_gfx.Height(), m_dpi / 96.0f);
            if (Lv.valid) {
                const float bw = std::max(1.0f, Lv.volBar.right - Lv.volBar.left);
                const float f = std::clamp(((float)p.x - Lv.volBar.left) / bw, 0.0f, 1.0f);
                ApplyVolume((int)std::lround(f * 100.0f), true);
            }
            return 0;
        }
        // 居中列表弹层开着：鼠标移到哪项就聚焦哪项（mpv console selectable：离开面板后焦点保持不消失）
        if (m_menuOpen.load() != kMenuNone) {
            const int hit = m_hud.MenuHit((float)p.x, (float)p.y);
            if (hit >= 0 && hit != m_menuHover) {
                m_menuHover = hit;
                m_dirty = true;
            }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            return 0;
        }
        // 侧边悬停翻页箭头：光标在画布（底栏以上）最左/最右 96·d 的竖条里就亮 ◀ / ▶。
        // 拖拽/按住时不更新（避免拖窗时跟着窗口坐标乱闪）。
        {
            int side = 0;
            if (m_cfg.sideArrows && !m_mmbDown && !m_lbDown && !m_dragPan && !m_dragSeek && m_k.load() <= 1.001f) {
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
                if (m_lbZoomed) {
                    m_dragPan = true;    // 已缩放：越阈值后平移画面
                } else if (!IsZoomed(hwnd) && !m_fullscreen) {
                    m_dragWin = true;    // 未缩放：仅标准窗口非最大化/全屏才移窗
                }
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
            m_ox = m_originOx + (float)(p.x - m_panOrigin.x);
            m_oy = m_originOy + (float)(p.y - m_panOrigin.y);
            ClampPan();
            m_dirty = true;
            return 0;
        }
        if (m_dragSeek) {
            m_hoverX.store((float)p.x);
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
        if (overBar != m_hoverBar || (overBar && (int)m_hoverX.load() != (int)p.x)) {
            m_hoverBar = overBar;
            m_hoverX.store((float)p.x);
            m_dirty = true;   // 指针没跨像素就不重画：悬停提示只按像素变化刷新
        }

        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        ArmIdleTimer();   // m_hoverBar 更新后重排：光标停在进度板上方时取消本次自动隐藏
        return 0;
    }

    case WM_MOUSELEAVE:
        m_hoverBar = false;
        m_sideHover = 0;
        m_cursorHidden = false;
        if (m_setOpen) {
            m_setHot = -1;   // 鼠标离开：悬停控件立即熄灭（键盘焦点条状态保留）
            m_setHoverPart = SetPart::None;
        }
        m_lastActivity = GetTickCount64();
        m_dirty = true;
        ArmIdleTimer();
        return 0;

    case WM_LBUTTONDOWN: {
        SetFocus(hwnd);
        TouchMouseActivity();
        if (m_setOpen) return HandleSettingsMouse(hwnd, msg, wp, lp);
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        if (m_menuOpen.load() != kMenuNone) {
            const int hit = m_hud.MenuHit((float)p.x, (float)p.y);
            if (hit >= 0) ActivateMenuItem(hit);
            if (hit >= 0 || hit == -1) {
                CloseMenu();
                m_lastActivity = GetTickCount64();
                ArmIdleTimer();
            }
            return 0;
        }
        if (m_help && m_hud.HelpCloseHit((float)p.x, (float)p.y)) {
            m_help = false;
            m_dirty = true;
            return 0;
        }
        HudLayout L = LayoutForHit();

        if (L.valid && p.y >= L.bar.top) {
            // 没有视频源：整块进度板关闭，点击不接（不翻页、不改循环、不拖进度、不静音）
            if (!m_player.Opened()) return 0;
            auto in = [&](const HudRect& r) {
                return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom;
            };
            // 第一行播放/暂停左右 ◀ / ▶：和 A/Z 同功能（上一个 / 下一个文件）
            if (in(L.btnPrev)) { StepFile(-1); return 0; }
            if (in(L.btnNext)) { StepFile(+1); return 0; }
            if (in(L.btnPlay)) {
                TogglePause();
                return 0;
            }
            if (in(L.speed)) {
                // 点 x1.0 数字：左半 −0.1、右半 +0.1；按住继续同向加，右键回 x1.0
                const bool leftHalf = p.x < (L.speed.left + L.speed.right) * 0.5f;
                StepSpeedBy(leftHalf ? -0.1 : 0.1);
                BeginSpeedHold(leftHalf ? -1 : +1, 0.1);
                return 0;
            }
            if (in(L.btnSlow)) {
                StepSpeed(-1);
                BeginSpeedHold(-1, m_cfg.speedStep);
                return 0;
            }
            if (in(L.btnFast)) {
                StepSpeed(+1);
                BeginSpeedHold(+1, m_cfg.speedStep);
                return 0;
            }
            if (in(L.btnLoop)) {
                m_loop = !m_loop;
                m_player.SetLoop(m_loop);   // 立刻交给 mpv（loop-file），不只是画个高亮
                m_dirty = true;
                return 0;
            }
            if (in(L.btnSub)) {
                // 字幕按钮单击：按顺序切换内置字幕轨（同 S 键；右键仍是列表）
                CycleSubtitle();
                return 0;
            }
            if (in(L.btnAudio)) {
                // 音轨按钮单击：按顺序切换音频轨；右键弹出音轨列表
                CycleAudioTrack();
                return 0;
            }
            if (in(L.btnMute)) {
                // 声音图标只保留单击开关：切换静音/取消静音（不再支持按住）
                ApplyMuted(!m_muted.load());
                m_lastActivity = GetTickCount64();
                m_dirty = true;
                return 0;
            }
            if (in(L.volHit)) {
                // 音量条：点击 = 跳到该位置；按住拖动 = 连续调整 0~100%
                m_volBarDrag = true;
                SetCapture(hwnd);
                const float bw = std::max(1.0f, L.volBar.right - L.volBar.left);
                const float f = std::clamp(((float)p.x - L.volBar.left) / bw, 0.0f, 1.0f);
                ApplyVolume((int)std::lround(f * 100.0f), true);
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

        // 侧边箭头：点中箭头 = 和底栏第一行 ◀ ▶ 一样，上/下一个文件（不算画面单击、不进拖窗）
        if (m_cfg.sideArrows && m_sideHover.load() != 0 && m_k.load() <= 1.001f) {
            const int sd = m_sideHover.load();
            const HudRect a = SideArrowRect(sd);
            if (p.x >= a.left && p.x <= a.right && p.y >= a.top && p.y <= a.bottom) {
                if (sd < 0) StepFile(-1); else StepFile(+1);
                return 0;
            }
        }
        // 画面左键统一三态（未缩放 / 已缩放共用同一套单击判定）：
        // 按下只记候选；移动越过系统拖动阈值后：缩放 → 平移画面，未缩放且可移窗 → 移窗。
        // 松手没拖 = 单击 → 等一个双击窗口期，没等到双击就播放/暂停。
        m_lbDown = true;
        m_lbZoomed = m_k > 1.001f;
        m_clickRevertTick = 0;
        m_downTick = GetTickCount64();
        m_winDragMoved = false;
        m_clickPending = false;
        KillTimer(hwnd, 1);
        m_panOrigin = p;
        m_originOx = m_ox;
        m_originOy = m_oy;
        POINT cur{};
        GetCursorPos(&cur);
        m_dragOrigin = cur;
        GetWindowRect(hwnd, &m_winOrigin);
        SetCapture(hwnd);
        return 0;
    }

    case WM_LBUTTONUP: {
        if (m_setOpen) return HandleSettingsMouse(hwnd, msg, wp, lp);
        if (m_volBarDrag) {
            m_volBarDrag = false;
            ReleaseCapture();
            POINT cp{};
            GetCursorPos(&cp);
            ScreenToClient(hwnd, &cp);
            HudLayout Lh = LayoutForHit();
            m_hoverBar = Lh.valid && cp.y >= Lh.bar.top;
            m_lastActivity = GetTickCount64();
            m_dirty = true;
            ArmIdleTimer();
            return 0;
        }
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
        // 画面单击（未缩放/已缩放同口径）= 松手没拖 + 按住不足 500ms（按住 ≥500ms 视为「按住等待」，松手作废）
        const bool click = m_lbDown && !m_winDragMoved && (GetTickCount64() - m_downTick) < 500;
        m_lbDown = false;
        m_lbZoomed = false;
        m_winDragMoved = false;
        m_dragPan = m_dragWin = m_dragSeek = false;
        if (had || hadDown) ReleaseCapture();
        if (click) {
            // 先等 dblclick_ms（[keys]，默认 200ms）：期间来了 WM_LBUTTONDBLCLK 就作废，否则到点才播放/暂停。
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
            if (m_setDragId >= 0) m_setDragId = -1;
            if (m_setEditDrag) m_setEditDrag = false;
            if (m_dragSeek) {
                m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
                m_scrubSec = -1.0;
            }
            if (m_speedHold) EndSpeedHold();
            if (m_volBarDrag) {
                m_volBarDrag = false;
                m_hoverBar = false;
            }
            m_dragPan = m_dragWin = m_dragSeek = false;
            m_lbDown = false;
            m_lbZoomed = false;
            m_winDragMoved = false;
            m_dirty = true;
        }
        return 0;

    case WM_LBUTTONDBLCLK: {
        TouchMouseActivity();
        if (m_setOpen) return m_pickOpen ? HandlePickerMouse(hwnd, WM_LBUTTONDOWN, wp, lp) : 0;   // 面板模态：双击控件/空白都不穿透；拾色器里第二下仍算按下（可继续拖）
        if (m_menuOpen.load() != kMenuNone) return 0;
        {
            POINT p2{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            HudLayout L2 = LayoutForHit();
            if (L2.valid && p2.y >= L2.bar.top && m_player.Opened()) {
                auto in2 = [&](const HudRect& r) {
                    return p2.x >= r.left && p2.x <= r.right && p2.y >= r.top && p2.y <= r.bottom;
                };
                if (in2(L2.btnPrev)) { StepFile(-1); return 0; }
                if (in2(L2.btnNext)) { StepFile(+1); return 0; }
                if (in2(L2.btnPlay)) { TogglePause(); return 0; }
                if (in2(L2.speed)) {
                    // 连点/按住数字 = 连续加减 0.1（不是重置；重置交给右键）
                    const bool leftHalf = p2.x < (L2.speed.left + L2.speed.right) * 0.5f;
                    const int dir = leftHalf ? -1 : +1;
                    StepSpeedBy(dir * 0.1);
                    BeginSpeedHold(dir, 0.1);
                    return 0;
                }
                if (in2(L2.btnSlow)) { StepSpeed(-1); BeginSpeedHold(-1, m_cfg.speedStep); return 0; }
                if (in2(L2.btnFast)) { StepSpeed(+1); BeginSpeedHold(+1, m_cfg.speedStep); return 0; }
            }
        }
        // 侧边箭头上双击：免疫穿透到画面（不切全屏/最大化），第二下仍按箭头语义翻文件
        {
            POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            HudLayout L0 = LayoutForHit();
            if (m_cfg.sideArrows && !(L0.valid && p.y >= L0.bar.top) && m_k.load() <= 1.001f) {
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
        // 撤销窗口 = 系统双击间隔 + 100ms 容差：双击消息可能因队列延迟晚到，不靠项目的 dblclick_ms。
        if (m_clickRevertTick && GetTickCount64() - m_clickRevertTick <= (uint64_t)GetDoubleClickTime() + 100u) {
            m_clickRevertTick = 0;
            TogglePause();
        } else {
            m_clickRevertTick = 0;
        }
        POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        HudLayout L = LayoutForHit();
        // 第二行轨道 / 第三行时间轴的双击功能已移除：底栏上任何双击都不动作、不穿透到画面。
        if (L.valid && p.y >= L.bar.top) return 0;
        if (m_cfg.dblclickFullscreen) ToggleFullscreen(); else ToggleMaximize();   // 双击画面：全屏/最大化
        return 0;
    }

    // 标题栏双击：有边框时双击标题 = 真全屏（不走系统的「最大化」）
    case WM_NCLBUTTONDBLCLK: {
        if (SendMessageW(hwnd, WM_NCHITTEST, 0, lp) == HTCAPTION) { if (m_cfg.dblclickFullscreen) ToggleFullscreen(); else ToggleMaximize(); return 0; }
        break;
    }

    case WM_RBUTTONDOWN: {
        TouchMouseActivity();
        if (m_setOpen) return 0;   // 面板模态：右键也不穿透
        break;
    }

    case WM_RBUTTONUP: {
        TouchMouseActivity();
        if (m_setOpen) return 0;
        // 右键 = 「眼前这块东西」在两种状态之间来回：
        //   底栏上：时间轴全片铺满  ←→  放大到上限（一格一帧，约 max_frames 帧可见）
        //   画面上：适配窗口        ←→  实际尺寸（1 视频像素 = 1 屏幕像素，窗口不动）
        // 两者互不牵连：缩时间轴不会清掉画面缩放，反之亦然。
        POINT p{};
        GetCursorPos(&p);
        ScreenToClient(hwnd, &p);
        HudLayout L = LayoutForHit();
        auto inb = [&](const HudRect& r) {
            return p.x >= r.left && p.x <= r.right && p.y >= r.top && p.y <= r.bottom;
        };
        // 右键字幕按钮：弹出/收起画面居中的字幕轨道列表；右键声音按钮：弹出/收起音频设备列表。
        // 列表开着时右键其它地方只关列表。
        if (L.valid && inb(L.btnSub)) {
            OpenSubtitleMenu();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        }
        if (L.valid && inb(L.btnAudio)) {
            OpenAudioTrackMenu();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        }
        if (L.valid && inb(L.btnMute)) {
            OpenAudioMenu();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        }
        if (m_menuOpen.load() != kMenuNone) {
            CloseMenu();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        }
        if (L.valid && p.y >= L.bar.top) {
            // 第一行（时间/调速/循环/字幕/音轨/声音等）：右键只认 x1.0 回 1.0，
            // 其余位置不做任何动作，也不落到下面第二/三行时间轴缩放和画面缩放。
            if (p.y < L.track.top) {
                if (inb(L.speed) && std::fabs(m_player.Speed() - 1.0) > 0.0005) {
                    m_player.SetSpeed(1.0);
                    m_dirty = true;
                }
                return 0;
            }
            // 第二/三行（进度条/时间轴）：全片 ↔ 帧级上限切换，锚在播放头那一格上。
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
        TouchMouseActivity();
        // F2 设置面板开着：滚轮滚动设置列表，不缩放画面/时间轴
        if (m_setOpen) {
            if (m_setDropId >= 0) return 0;   // 下拉列表打开时滚轮不滚底下的设置行
            const int cap = std::max(1, Hud::SettingsRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
            const int maxFirst = std::max(0, SettingsTotalRows() - cap);
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            m_setFirst = std::clamp(m_setFirst + (delta > 0 ? -3 : 3), 0, maxFirst);
            // 同 mpv console.lua move_history(is_wheel)：滚动后按光标位置重算悬停控件（逐帧 hover 语义）
            // （编辑框 active 时不抢焦点）
            POINT cp{};
            int nh = -1;
            SetPart np = SetPart::None;
            if (m_setEditId < 0 && GetCursorPos(&cp)) {
                ScreenToClient(hwnd, &cp);
                int hid = -1;
                SetPart hpart = SetPart::None;
                if (m_hud.SettingsHit((float)cp.x, (float)cp.y, hid, hpart) && hid >= 0 &&
                    hpart != SetPart::None) {
                    nh = hid;
                    np = hpart;
                }
            }
            m_setHot = nh;
            m_setHoverPart = np;
            m_setNavVisible = false;
            m_dirty = true;
            return 0;
        }
        // 居中列表弹层开着：滚轮滚动列表（每格 3 行），不缩放画面/时间轴
        if (m_menuOpen.load() != kMenuNone) {
            const int total = MenuCount();
            const int rows = std::max(1, Hud::MenuRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
            const int maxFirst = std::max(0, total - rows);
            const int delta = GET_WHEEL_DELTA_WPARAM(wp);
            m_menuFirst = std::clamp(m_menuFirst + (delta > 0 ? -3 : 3), 0, maxFirst);
            m_dirty = true;
            return 0;
        }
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
        TouchMouseActivity();
        if (m_setOpen) return 0;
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
        if (m_setOpen) return 0;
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
        // F2 设置面板开着：模态吃掉所有键盘，只放行使面板操作的键
        if (m_setOpen) return HandleSettingsKey(msg, wp, lp);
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
        // 居中列表弹层开着：键盘导航参考 mpv context_menu.lua（↑↓ 移动焦点，PgUp/PgDn 翻页，
        // Home/End 首尾，Enter 选中，Esc 关闭；其它按键吞掉，不让底下的快捷键串进来）
        if (m_menuOpen.load() != kMenuNone) {
            const int total = MenuCount();
            if (total <= 0) {
                CloseMenu();
                ArmIdleTimer();
                return 0;
            }
            const int rows = std::max(1, Hud::MenuRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
            const int maxFirst = std::max(0, total - rows);
            auto ensureVisible = [&]() {
                if (m_menuHover < m_menuFirst) m_menuFirst = m_menuHover;
                if (m_menuHover >= m_menuFirst + rows) m_menuFirst = m_menuHover - rows + 1;
                m_menuFirst = std::clamp(m_menuFirst, 0, maxFirst);
            };
            auto selected = [&]() { return std::clamp(MenuSelected(), 0, total - 1); };
            switch (wp) {
            case VK_ESCAPE:
                CloseMenu();
                ArmIdleTimer();
                return 0;
            case VK_UP: case VK_DOWN:
                if (m_menuHover < 0) m_menuHover = selected();
                else m_menuHover = std::clamp(m_menuHover + (wp == VK_UP ? -1 : 1), 0, total - 1);
                ensureVisible();
                m_dirty = true;
                return 0;
            case VK_PRIOR: case VK_NEXT:
                if (m_menuHover < 0) m_menuHover = selected();
                m_menuHover = std::clamp(m_menuHover + (wp == VK_PRIOR ? -rows : rows), 0, total - 1);
                ensureVisible();
                m_dirty = true;
                return 0;
            case VK_HOME:
                m_menuHover = 0;
                ensureVisible();
                m_dirty = true;
                return 0;
            case VK_END:
                m_menuHover = total - 1;
                ensureVisible();
                m_dirty = true;
                return 0;
            case VK_RETURN:
                ActivateMenuItem(m_menuHover >= 0 ? m_menuHover : selected());
                CloseMenu();
                ArmIdleTimer();
                return 0;
            default:
                return 0;
            }
        }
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
        case VK_LEFT:  SeekStep(-1, false); break;
        case VK_RIGHT: SeekStep(+1, false); break;
        case VK_UP:    SeekStep(+1, true); break;
        case VK_DOWN:  SeekStep(-1, true); break;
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
        case VK_F2:
            OpenSettings();     // F2 设置面板（模态，鼠标全拦截）
            break;
        case VK_ESCAPE:
            if (!m_cfg.escKey) break;   // ini [keys] esc=0：ESC 什么都不做
            // 帮助板开着时，Esc 只关帮助——人的惯性是"Esc 关掉眼前这块东西"，
            // 直接退程序等于把一次误按变成一次退出（片子进度全没了）。
            if (m_help) { m_help = false; m_dirty = true; break; }
            if (m_menuOpen.load() != kMenuNone) {
                CloseMenu();
                ArmIdleTimer();
                break;
            }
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
            if (alt) {                       // Alt + +（含小键盘 +）：字幕字号 +step px
                m_subPx = std::min(m_subPx + m_cfg.subStep, 200);
                m_dirty = true;
                break;
            }
            StepSpeedBy(m_cfg.keySpeedStep);
            break;
        case VK_OEM_MINUS: case VK_SUBTRACT:
            if (alt) {                       // Alt + -（含小键盘 -）：字幕字号 -step px
                m_subPx = std::max(m_subPx - m_cfg.subStep, -14);
                m_dirty = true;
                break;
            }
            StepSpeedBy(-m_cfg.keySpeedStep);
            break;
        default: return DefWindowProcW(hwnd, msg, wp, lp);
        }
        return 0;
    }

    case WM_KEYUP:
    case WM_SYSKEYUP:
        if (m_setOpen) return 0;   // 面板模态：Ctrl 等松键不触发底栏/快捷键
        // 松 Ctrl 就切进度板：现在 Ctrl 没有任何组合键，按下即"这就是 Ctrl 的用途"
        if (wp == VK_CONTROL || wp == VK_LCONTROL || wp == VK_RCONTROL) {
            const bool tapped = m_ctrlDown;
            m_ctrlDown = false;
            if (tapped) ToggleHud();
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);

    case WM_CHAR:
        // F2 设置面板：文本编辑只收数字/小数点/负号或十六进制字符（不需要中文输入法）
        if (m_setOpen) return HandleSettingsKey(msg, wp, lp);
        // 兜底：万一 WM_KEYDOWN 被输入法/系统吞掉，字符消息仍是空格，就在这里补一次切换
        if (wp == L' ') {
            if (m_spaceFromKey) m_spaceFromKey = false;
            else TogglePause();
        }
        return 0;   // 其余字符吞掉，避免系统响铃

    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        if (m_setOpen) { DragFinish(hd); return 0; }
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
        m_cfg.volume = m_volume.load();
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


