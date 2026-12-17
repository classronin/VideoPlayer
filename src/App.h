#pragma once
#include "Common.h"
#include "Db.h"
#include "Gfx.h"
#include "Hud.h"
#include "Player.h"
#include "Render2D.h"
#include "Settings.h"
#include "Sub.h"

class App {
public:
    // t0：进程启动时刻（GetTickCount64，main.cpp 里取）。只有 [diag] startup=1 时才有意义，
    // 用来把"从点开文件到看见窗口"拆成 gfx/mpv/first/total 四段。
    int Run(HINSTANCE hInst, const std::wstring& openPath = L"", unsigned long long t0 = 0);

private:
    static LRESULT CALLBACK WndProcStatic(HWND, UINT, WPARAM, LPARAM);
    LRESULT Handle(HWND, UINT, WPARAM, LPARAM);

    bool CreateMainWindow(HINSTANCE hInst);
    void StartRender();
    void StopRender();
    void RenderLoop();
    void DoScreenshotInRender();

    void OpenPath(const std::wstring& path);
    // resume=true：用户主动打开（双击/拖入/F3/命令行），按库里的位置续播；
    // false：A/Z 步进与连播，一律从头（那里要的是"接着看下一集"，不是"接着上次"）。
    void PlayIndex(int idx, bool resume = false);
    void SavePlayPos();        // 把当前片的位置写进 VideoPlayer.db；[playback] save_pos_on_close=0 时直接跳过
    void Advance();
    void ToggleMaximize();
    // 双击 = 真全屏：WS_POPUP + 铺满监视器 rcMonitor（连任务栏一起盖住）+ 置顶，写 ini。
    void ToggleFullscreen();
    void TogglePause();
    void StepSpeed(int dir);        // « / » 一档，用 [playback] speed_step（默认 ±1.0）
    void StepSpeedBy(double delta); // 任意增量（x1.0 数字固定 ±0.1）
    void BeginSpeedHold(int dir, double delta);   // 按住连续调速：立即已走一档，400ms 后每 100ms 再走
    void EndSpeedHold();
    bool m_speedHold = false;
    int  m_speedDir = 0;
    double m_speedHoldDelta = 0.1;
    void SeekByPercent(double pct, int sign);   // ←/→ = 1%，↑/↓ = 10%（时长百分比，ini 可改）
    void SeekStep(int sign, bool vertical);     // 键盘快进退：按 [seek] mode 分派秒 / 比例
    void ToggleHud();          // 中键 / Tab：只切 UI 渲染，不动播放与连播逻辑
    void ApplyAccent();        // 把 ini [theme] accent 同步到 HUD/播放头
    void PickAccentColor();    // F2 强调色色块 → 打开自绘拾色器（同 F1/F2/右键菜单风格）
    void OpenPicker();         // 拾色器：以当前 accentRgb 初始化 HSV + 记原色
    void ClosePicker(bool commit);   // 关拾色器：commit=false 还原原色
    uint32_t PickerRgb() const;      // 当前 HSV → 0xRRGGBB
    void ApplyPickerLive();          // 把当前 HSV 立即写进 accent 并刷新底栏/播放头
    LRESULT HandlePickerMouse(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandlePickerKey(UINT msg, WPARAM wp, LPARAM lp);
    // F2 设置面板（模态；覆盖 ini 所有有效设置；鼠标事件全部拦截不穿透）
    void OpenSettings();
    void CloseSettings();
    void BuildSettingRows(std::vector<HudSetRow>& rows) const;
    void SetSettingBool(int id, bool v);
    void SetSettingNum(int id, double v);
    void ResetAllSettings();
    void CycleSettingSelect(int id, int dir);
    void BuildSelectOptions(int id, std::vector<std::wstring>& opts, int& cur) const;
    void ApplySelectOption(int id, int idx);
    void OpenSettingDropdown(int id);
    void CloseSettingDropdown();
    double GetSettingNum(int id) const;
    bool GetSettingBool(int id) const;
    void SettingBeginEdit(int id);
    void SettingCommitEdit(bool cancel);
    void SettingAdjust(int id, int dir);
    int SettingsTotalRows() const;
    int SettingsVisualIndex(int id) const;
    void SettingEnsureVisible(int id);
    bool ParseHexSetting(const wchar_t* s, uint32_t& outRgb, std::wstring& outHex) const;
    // F2 面板开着时的鼠标/键盘事件：从 Handle 里抽出，避免窗口消息分发直接摸 F2 内部表（kSetMeta）。
    LRESULT HandleSettingsMouse(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    LRESULT HandleSettingsKey(UINT msg, WPARAM wp, LPARAM lp);
    // 底栏/指针的闲置逻辑：进度板自动隐藏只在「底栏不占位 + 播放中 + 未被 Ctrl 硬隐藏」时生效；
    // 指针自动隐藏不看播放状态，但鼠标停在进度板上方时不藏。鼠标一动两者立即恢复。
    bool CanAutoHideHud() const;
    bool PointerBusy() const;
    void EvaluateIdle();
    void ArmIdleTimer();
    void TouchMouseActivity();
    void ApplyMuted(bool muted);
    void ApplyVolume(int volume, bool fromSlider);
    void RequestScreenshot();
    void OpenMediaDialog();
    void OpenSubDialog();
    void LoadSubtitle(const std::wstring& path);
    void CycleSubtitle();      // S：字幕轨循环（关 → 1 → 2 → …；统一序号：内嵌在前、外挂在后）
    void SetSubtitleTrack(int next);   // 选字幕轨（统一序号：-1 = 关；0..N-1 内嵌；N.. 外挂）
    int  ApplySubtitlePick(int next);  // 内实现：切换并返回实际生效的统一序号（-1 = 关）
    int  SubTotal() const;             // 字幕轨总数 = 内嵌 + 外挂
    int  SubCur() const;               // 当前字幕轨统一序号（-1 = 关）
    std::vector<std::wstring> ExtSubs() const;   // 当前片同目录外挂字幕快照
    int  ExtSubCount() const;
    void CycleAudioTrack();    // 音轨图标左键：循环（关 → 1 → 2 → …）
    void SetAudioTrack(int next);      // 选音轨（-1 = 关；>=0 = 第 next 条，落库）
    // 居中列表弹层（右键字幕 = 字幕轨道；右键音轨 = 音轨；右键声音 = 音频设备）共用一套开关/滚动/键盘/命中
    enum MenuKind { kMenuNone = 0, kMenuSubtitle = 1, kMenuAudioDevice = 2, kMenuAudioTrack = 3 };
    void CloseMenu();
    void OpenSubtitleMenu();
    void OpenAudioMenu();
    void OpenAudioTrackMenu();
    int  MenuCount() const;
    int  MenuSelected() const;
    int  AudioDeviceIndex() const;
    void ActivateMenuItem(int idx);
    void ApplySavedAudioDevice();
    void ApplyWindowPlacement();   // 用 ini 里的矩形/最大化状态摆窗口并显示
    // 往 HKCU 写 Applications\VideoPlayer.exe（FriendlyAppName / DefaultIcon / shell\open\command）
    // 与 SupportedTypes + 各扩展名的 OpenWithList：这样「属性→打开方式」和右键「打开方式」里都有本项目，
    // 而且命令带 "%1"（双击文件时把路径传进来）。只写 HKCU，不动系统默认关联、不需要管理员。
    void RegisterOpenWith();
    // ini：每次干净关窗都写（谁最后关谁的值生效），只有"同一时刻几个实例一起写"这一件事
    // 需要用一把命名互斥量串起来。
    void SaveSettingsIfLast();
    // 目录内步进：delta = +1 下一个、-1 上一个；到列表两端按环绕处理
    // （最后一个再往后 → 首序第一个；第一个再往前 → 尾序最后一个），与循环开关无关。
    void StepFile(int delta);

    HudLayout LayoutForHit();
    HudRect SideArrowRect(int side) const;   // 侧边翻页箭头矩形（side = -1 左 / +1 右）
    double ViewSpan() const;
    // 帧率：真实值优先；刚开片还没到时就先用库里记过的（时间轴量化、一格一帧的缩放都吃它）
    double OpenFps() const;
    double TimeAtX(float x);
    void ApplyZoom(float factor, float ax, float ay);
    void SetStretch(double s, float anchorX);   // 时间轴缩放：1 = 全片铺满，>1 = 只显示一段
    void StretchToSpan(double span, float anchorX);   // 直接给可视跨度（秒），按住滚轮连续缩放用
    void ResetTimeline();                             // 时间轴归 1（只归时间轴，不碰画面）
    // 画面画布 = 客户区减掉实体底栏那一块（底栏高由 Hud::Compute 算；隐藏时 = 整个客户区）。
    // 画面适配/缩放/平移、字幕坐标系、「实际尺寸」的 1/s 全部以它为基准，不再拿客户区当画布。
    RECT CanvasRect() const;
    bool VideoPlacement(int vw, int vh, RECT& dst, RECT& src, RECT* full = nullptr);
    // 「适配窗口」时的缩放比（1 视频像素 → s 屏幕像素）；0 = 还算不出来。
    // 「实际尺寸」就是 k = 1/s：一个视频像素占一个屏幕像素，窗口不变、超出部分裁掉。
    double FitScale() const;
    // 时间轴最深能缩到的跨度（一格一帧，可见帧数 = [seek] max_frames）；0 = 片长还不知道
    double MinSpanSeconds() const;
    void ClampPan();          // 位移边界：照 ImageBrowser::ComputeLayout 的 LimitOffsets
    void ResetView();
    // 窗口尺寸（客户区，不是外框）与视频比例。
    //   **窗口尺寸不跟随视频比例**（2026-12-15）：窗口尺寸只由用户拖边/拖角、
    //   最大化、全屏决定。默认 1280x720，换片时窗口一动不动——这不只是口味：
    //   窗口尺寸一变，libplacebo 就按新尺寸重编一批 pass，shadercache 会为每个尺寸
    //   长出一套文件，换片画面还要跟着跳一下。
    // 最大化 / 真全屏一律不参与（画面适配窗口，窗口从不迁就视频）。
    bool AspectLocked() const; // 窗口态：未最大化 且 画面未缩放（m_k/m_ox/m_oy 都是默认值）
    double EffectiveAspect() const;  // 源宽高比按当前旋转换算后的有效比例（0 = 未知）
    void SetClientSizeKeepingCenter(int cw, int ch);   // 默认 1280x720
    void SyncFrameFromClient();   // 把当前客户区记进 m_frameW/H（窗口尺寸的镜像）

    // 客户区尺寸的镜像（拖完边/换模式时同步）。现在没有任何"适配"消费它，
    // 留着是为了万一要回答"窗口现在多大"时不必再问一次系统。
    int m_frameW = 1280, m_frameH = 720;
    RECT m_fsClient{};          // 进全屏那一刻的客户区（全屏中关程序要存它，不是全屏矩形）

    HWND m_hwnd = nullptr;
    Settings m_cfg;            // 与 exe 同级的 VideoPlayer.ini
    Db m_db;                   // 与 exe 同级的 VideoPlayer.db（元数据/位置/轨道/最近）
    Gfx m_gfx;
    Render2D m_r2d;
    bool m_r2dReady = false;
    Hud m_hud;
    Player m_player;
    Sub m_sub;              // 字幕：libass 渲染，HUD 之前叠在画面上
    std::mutex m_subMtx;    // UI 线程换字幕 / 渲染线程取帧，同一把锁
    // 外挂字幕（同目录 sidecar + 手动加载）：统一字幕序号 = 内嵌 [0..N-1] 接外挂 [N..N+E-1]。
    std::vector<std::wstring> m_extSubs;   // 按 mpv external_files 优先级排序
    int m_extCur = -1;                     // 当前外挂项（-1 = 未选；统一序号 = 内嵌数 + m_extCur）
    mutable std::mutex m_extMtx;           // 护 m_extSubs / m_extCur（UI 写、渲染线程读）

    std::vector<std::wstring> m_files;
    int m_index = -1;

    std::atomic<bool>   m_loop{ true };
    std::atomic<bool>   m_muted{ false };
    std::atomic<int>    m_volume{ 100 };
    std::atomic<float>  m_k{ 1.0f };
    std::atomic<float>  m_ox{ 0.0f }, m_oy{ 0.0f };
    std::atomic<double> m_stretch{ 1.0 };     // 时间轴放大倍率
    std::atomic<double> m_viewStart{ 0.0 };   // 时间轴可视窗口左端（秒）
    std::atomic<unsigned long long> m_zoomT{ 0 };   // 上次进度条缩放的时刻（播放中停手 1 秒回全片）
    bool   m_mmbDown = false;        // 按住滚轮拖动 = 平移时间轴（Blender view_pan）
    int    m_mmbX = 0;               // 按下时的客户区 x
    double m_mmbStart0 = 0.0;        // 按下时的视窗左端
    std::atomic<int>    m_rot{ 0 };
    bool m_flipH = false;        // 水平翻转（按"看到的画面"定义，绘制时再换算到源空间）
    bool m_flipV = false;        // 垂直翻转
    bool m_help = false;         // F1 快捷信息覆盖层
    bool m_autoSubPending = false;   // 内嵌字幕轨还在后台探测：就绪后自动挂第一条
    bool m_autoAudioPending = false; // 音轨列表还没刷新：就绪后自动套上次选择
    // ── VideoPlayer.db 接进来的四件事 ────────────────────────────────────────
    MediaRec m_curRec{};                        // 当前片在库里的记录（换片那一刻读一次）
    std::atomic<double> m_openCacheDur{ 0.0 };  // 本次开片的缓存时长：真实 duration 到之前进度条先用它
    int  m_wantSub = -2;         // 本片想要的字幕轨（-2 = 没记录；-1 = 上次是关的；>=0 = 指定）
    int  m_wantAudio = -2;       // 本片想要的音轨（-2 = 没记录；-1 = 上次是关的；>=0 = 指定）
    bool m_metaSaved = false;    // 本片的时长/尺寸/帧率已写回库（每片只写一次）
    std::atomic<int>    m_vidW{ 0 }, m_vidH{ 0 };   // 最近一帧的视频尺寸（UI 线程做位移钳制用）
    double m_aspect = 0.0;      // 视频源宽高比（w/h，0 = 未知）；90/270 旋转时取倒数

    std::thread m_render;
    std::mutex m_mediaMtx;      // 保护 Player 的帧纹理不被换文件时释放
    std::atomic<bool> m_renderQuit{ false };
    std::atomic<bool> m_dirty{ true };
    std::atomic<bool> m_pendingResize{ false };
    std::atomic<int>  m_newW{ 0 }, m_newH{ 0 };
    int m_resizeFailStreak = 0;   // 渲染线程内用：ResizeBuffers 连续失败计数（节流重试）
    std::atomic<bool> m_shotRequest{ false };
    std::atomic<bool> m_advancePosted{ false };
    std::atomic<bool> m_presented{ false };   // 首帧已 Present（Run 等它再 ShowWindow，消白闪）
    bool m_spaceFromKey = false;      // 空格已在 WM_KEYDOWN 处理过，WM_CHAR 不再重复切换
    std::atomic<bool> m_finished{ false };   // 列表播完且不循环，停在最后一帧
    std::wstring m_shotPath;

    bool m_haveFrame = false;
    VidFrameInfo m_last{};
    bool m_inPlayIndex = false;   // 只在 UI 线程用：挡住 MessageBox 模态循环里的重入换片

    // 换片冻结帧：切片时把当前这帧纹理自己 AddRef 留一份，解码器 Close 了它也还在。
    // 新片首帧到位前一直画它，避免"旧片已关、新片首帧没解出来"这段黑屏（黑闪）。
    bool m_freezeOn = false;
    bool m_mpvFirst = false;                       // 新片第一格 mpv 画面已出（之前用冻帧顶，防黑闪）
    VidFrameInfo m_freeze{};
    // 冻帧只负责画面，不给进度条供数：进度条的"换片空窗"由 m_pendingViewReset 管，
    // 一律按新片画（pos=0）。旧版这里有一对 m_freezeDur/m_freezePos 供进度板沿用，
    // 结果是按 A/Z 时进度条先跳到旧片那一格（拖动后更是跳到光标位置），再被拉回 0。

    // mpv 那条路没有"仓里的帧"可冻，只能把它的目标纹理自己留一份（AddRef）。
    // 用途有两个：换片空窗、以及拖动/点击进度条时目标格还没解出来的那一小段 ——
    // 都不许让 backbuffer 空着（那一下黑就是黑闪）。
    // 换片/预览时的垫底：用的是 mpv 拷出来的静态快照（Mpv::m_snapTex），不是活纹理
    bool m_freezeMpvOn = false;
    bool m_pendingViewReset = false;               // 视图复位推迟到新片首帧，冻结帧才不会被重置成 100%
    // 进程启动零点（GetTickCount64）。渲染线程记 [diag] ms_video 时要它，所以留在成员上。
    unsigned long long m_t0 = 0;
        double m_openWatch = 0.0;                      // 本轮开片的时刻（异步失败检测用）
    bool m_openFailReported = false;
    void ClearFreeze();

    // 真全屏（双击）：进来时记住样式与摆放，退出时原样还回去
    bool m_fullscreen = false;
    WINDOWPLACEMENT m_fsPl{ sizeof(WINDOWPLACEMENT) };
    LONG_PTR m_fsStyle = 0, m_fsExStyle = 0;

    bool m_dragPan = false;
    bool m_dragWin = false;
    bool m_dragSeek = false;
    // 画面左键三件事：单击（松手没拖）= 播放/暂停；拖 = 未缩放移窗 / 已缩放平移画面；双击 = 全屏/最大化（[keys] dblclick）
    bool m_lbDown = false;        // 左键按在画面上（还没松）：未缩放/已缩放共用的单击候选状态
    bool m_lbZoomed = false;      // 按下时画面已缩放（m_k>1.001）：越阈值后是平移画面，不是移窗
    bool m_winDragMoved = false;  // 这次按下已经越过系统拖动阈值（算拖，不再算单击）
    bool m_clickPending = false;  // 松手后等双击窗口期（WM_TIMER 到点没双击 → 执行单击）
    uint64_t m_downTick = 0;      // 左键按在画面上的时刻：按住 ≥500ms 松手不算单击（作废）
    uint64_t m_clickRevertTick = 0;  // dblclick_ms=0 时：刚立即切换过播放/暂停的时刻；双击来了就撤销这一次
    std::atomic<int> m_sideHover{ 0 };
    int m_sideShown = 0;                 // 渲染线程私有：上一帧画出来的侧边箭头状态  // 侧边悬停：-1 左（◀）、+1 右（▶）、0 无
    POINT m_dragOrigin{};         // 未缩放移窗：按下的屏幕坐标（越阈值判断/窗口位移都用它）
    POINT m_panOrigin{};          // 已缩放平移：按下的客户端坐标
    float m_originOx = 0, m_originOy = 0;
    RECT m_winOrigin{};
    bool m_hoverBar = false;
    std::atomic<int> m_menuOpen{ kMenuNone };   // 居中列表弹层：0 无 / 1 字幕轨道 / 2 音频设备
    int m_menuFirst = 0;                        // 列表滚动：首个可见项（绝对序号）
    int m_menuHover = -1;                       // 列表高亮项（=-1 无；绝对序号）
    // F2 设置面板状态（全为 POD；渲染线程读，UI 线程写，与现有 m_menu 状态同风格）
    bool m_setOpen = false;
    int m_setHover = -1;        // 键盘焦点设置项 id（↑↓/←→/Enter 作用对象）
    int m_setHot = -1;          // 鼠标当前悬停的控件所在行（离开控件/画面即 -1，不复用为焦点）
    SetPart m_setHoverPart = SetPart::None;   // 鼠标悬停的控件分区（只亮命中的控件自身）
    bool m_setNavVisible = false;             // 键盘焦点条是否显示（键盘操作后显示，鼠标操作隐藏）
    int m_setFirst = 0;         // 可见首行（含分组标题的视觉行序号）
    int m_setDragId = -1;       // 正在拖的滑块设置 id
    int m_setEditId = -1;       // 正在编辑文本的设置 id
    int m_setDropId = -1;       // Select 行下拉列表打开中的设置 id（-1 未开）
    int m_setDropHover = -1;    // 下拉列表悬停/焦点选项序号
    bool m_setEditFresh = false; // 刚进入编辑：下一次输入/退格直接替换整段
    int m_setEditCaret = 0;     // 编辑光标位置（0..字符数）
    int m_setEditAnchor = 0;    // 选区锚点（与光标不同即有选区，蓝色高亮）
    bool m_setEditDrag = false; // 正在编辑框内按住拖选（鼠标捕获）
    wchar_t m_setEditText[32]{};
    // 强调色拾色器（叠在 F2 之上的一层；m_setOpen 仍为 true，事件优先走 HandlePicker*）
    bool m_pickOpen = false;
    float m_pickH = 0.0f, m_pickS = 0.0f, m_pickV = 1.0f;   // HSV：H 0..360，S/V 0..1
    uint32_t m_pickOrig = 0;           // 打开时的原色（取消时还原）
    int m_pickDrag = 0;                // 0 无 / kPickSV / kPickHue
    uint32_t m_pickCustom[16]{};       // 16 个自定义色槽（0xRRGGBB，本次运行内保留）
    uint32_t m_pickCustomMask = 0;     // bit i = m_pickCustom[i] 已占用
    int m_pickCustomNext = 0;          // 下一个写入槽（循环）
    std::atomic<float> m_hoverX{ 0.0f };   // 拖动预览时进度条跟手的横坐标（UI 写 / 渲染线程读）
    // 常显音量条：点击跳转、按住左右拖动连续调音量；静音由单击声音图标切换
    bool  m_volBarDrag = false;
    double m_scrubSec = -1.0;   // 拖动预览的当前目标（帧量化后的秒，-1 = 没在拖）
    std::atomic<bool> m_hudHidden{ false };   // 底栏隐藏：实体底栏占一行，隐藏 = 画布长回整窗；写 ini（下次启动保持）
    std::atomic<bool> m_hudAutoHidden{ false }; // 进度板闲置自动收起（仅在 hud_reserve=0 时发生；鼠标一动立即恢复）
    bool m_cursorHidden = false;  // 鼠标指针已因闲置隐藏（WM_SETCURSOR 配合 SetCursor(nullptr)）
    uint64_t m_lastActivity = 0;  // 最近一次鼠标活动时刻（自动隐藏共享计时起点）
    std::atomic<int> m_subPx{ 0 };   // 字幕字号增量（屏幕像素；UI 写 / 渲染线程读）
    std::atomic<int> m_subShift{ 0 };// 字幕垂直位移（屏幕像素，正 = 往上）
    uint64_t m_subSeekGen = 0;  // 上次已处理到的 seek 代数（变了就清 libass 事件）
    bool m_ctrlDown = false;    // 单独按 Ctrl 切进度板：按下标记（松手时才切）
    RECT m_restore{};
    float m_dpi = 96.0f;
};