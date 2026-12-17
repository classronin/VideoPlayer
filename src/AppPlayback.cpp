#include "App.h"
#include "Util.h"
#include <commdlg.h>
#include <algorithm>


// 同目录外挂字幕列表：语义照 mpv player/external_files.c:136-168——
// 只扫以片名打头的文件（FindFirstFile 前缀过滤，大目录不遍历）；
// 后缀在 sub_auto_exts 里（options.c:1124-1145，只取能渲染的文本字幕）；
// 文件名主干完全同名 prio 32，同名 + 分隔符后接语言/标签 prio 4，包含片名 prio 2；
// 按 prio 降序、同 prio 按文件名升序（稳定）。第一条 = 默认自动挂载。
static bool IsTextSubExt(const std::wstring& ext) {
    static const wchar_t* kExts[] = { L".ass", L".ssa", L".srt", L".vtt", L".sub", L".smi", L".sbv" };
    for (const wchar_t* e : kExts)
        if (_wcsicmp(ext.c_str(), e) == 0) return true;
    return false;
}


static std::vector<std::wstring> ListSidecarSubs(const std::wstring& media) {
    std::vector<std::wstring> out;
    const std::wstring dir  = DirOf(media);
    const std::wstring stem = StemOf(media);
    if (dir.empty() || stem.empty()) return out;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\" + stem + L"*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    struct Hit { std::wstring path, name; int prio; };
    std::vector<Hit> hits;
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
        if (prio > 0) hits.push_back({ dir + L"\\" + name, name, prio });
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(hits.begin(), hits.end(), [](const Hit& a, const Hit& b) {
        if (a.prio != b.prio) return a.prio > b.prio;
        return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
    });
    out.reserve(hits.size());
    for (auto& hit : hits) out.push_back(std::move(hit.path));
    return out;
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

// 把当前片的位置写进库。换片前、关窗前各调一次：不靠定时器，也不靠"退出时统一写"——
// 崩溃/强杀时最后那段位置丢了就丢了，但"正常换片/正常关窗"这两种一定会记住。
void App::SavePlayPos() {
    if (!m_cfg.savePosOnClose) return;   // ini 关掉自动保存：不写新进度，旧 .db 记录原样保留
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
    m_wantAudio = -2;
    CloseMenu();
    m_openCacheDur = 0.0;
    double startSec = 0.0;   // 续播点：直接当 mpv 的 loadfile start 选项传下去
    const bool haveRec = m_db.Get(m_files[idx], m_curRec);
    if (haveRec) {
        if (m_curRec.hasMeta && m_curRec.dur > 0.0) m_openCacheDur = m_curRec.dur;
        if (m_curRec.sub != -2) m_wantSub = m_curRec.sub;
        if (m_curRec.audio != -2) m_wantAudio = m_curRec.audio;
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

        if (m_player.Open(m_files[idx], &m_gfx, startSec)) {
            opened = true;
            m_openWatch = NowSeconds();      // 异步开片：从这里开始计时，10 秒还没尺寸才算失败
            m_openFailReported = false;
            m_player.SetMuted(m_muted);
            m_player.SetVolume((double)m_volume.load());
            if (m_cfg.audio) m_player.SetAudio(true);
            // 窗口比例锁（Shift+拖边）的基准：视频源宽高比（换片只换基准，不挪窗口）。
            // 真实宽高常常要一两秒才从 mpv 出来；库里记过的就用它先顶上，不用等旧片的值。
            // 文件换过（size/mtime 不一致）时 hasMeta 为假，不信缓存。
            const int vw = m_player.Width(), vh = m_player.Height();
            if (vw > 0 && vh > 0) m_aspect = (double)vw / (double)vh;
            else if (m_curRec.hasMeta && m_curRec.w > 0 && m_curRec.h > 0)
                m_aspect = (double)m_curRec.w / (double)m_curRec.h;
            else m_aspect = 0.0;
            // 换片先卸字幕，再列同目录外挂字幕；内嵌轨由 Player 后台线程探测，
            // 探完之后由渲染线程统一决定选哪条（统一序号：内嵌在前、外挂在后）。
            // 【锁序】SetSubStream 内部先拿 readMtx 再拿 subMtx；这里必须先放掉 subMtx 再调，
            // 否则遇到探测线程持 readMtx 时就是经典的 AB-BA。
            {
                std::lock_guard<std::mutex> lk(m_subMtx);
                m_sub.Unload();
            }
            {
                std::lock_guard<std::mutex> lk(m_extMtx);
                m_extSubs = ListSidecarSubs(m_files[idx]);
                m_extCur = -1;
            }
            m_player.SetSubStream(-1);            // 先都关：外挂/内嵌只留一个
            m_autoSubPending = true;              // 探测完成 + 外挂列表已定 → 渲染线程统一补选
            // 音轨列表在 mpv file-loaded 时刷新；上次选过（含"关"）就等它刷新后套回去
            m_autoAudioPending = (m_wantAudio != -2);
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
    m_lastActivity = GetTickCount64();
    if (m_hudAutoHidden.exchange(false)) m_dirty = true;
    EvaluateIdle();   // 换片后进度板先亮着，重新数自动隐藏时间
}

// S / 左键字幕图标：字幕轨循环 —— 关 → 内嵌 1..N → 外挂 1..E → 关。
// 统一序号：-1 = 关；0..N-1 = 内嵌文本轨（PGS 之类位图轨在 Player::EnumSubStreams 里就被排除）；
// N..N+E-1 = 同目录/手动加载的外挂字幕。
std::vector<std::wstring> App::ExtSubs() const {
    std::lock_guard<std::mutex> lk(m_extMtx);
    return m_extSubs;
}


int App::ExtSubCount() const {
    std::lock_guard<std::mutex> lk(m_extMtx);
    return (int)m_extSubs.size();
}


int App::SubTotal() const {
    return m_player.SubCount() + ExtSubCount();
}


int App::SubCur() const {
    const int emb = m_player.SubSel();
    if (emb >= 0) return emb;
    std::lock_guard<std::mutex> lk(m_extMtx);
    if (m_extCur >= 0 && m_extCur < (int)m_extSubs.size())
        return m_player.SubCount() + m_extCur;
    return -1;
}


void App::CycleSubtitle() {
    const int total = SubTotal();
    if (total <= 0) return;
    int next = SubCur() + 1;
    if (next >= total) next = -1;
    SetSubtitleTrack(next);
}


// 内/外挂互斥：内嵌走 Player 解码器 + m_sub.BeginEmbedded；外挂直接 m_sub.Load(文件)。
// 返回实际生效的统一序号（-1 = 关；外挂读失败也回落 -1）。
int App::ApplySubtitlePick(int next) {
    const std::vector<Player::SubStreamInfo> tracks = m_player.SubStreams();
    const int N = (int)tracks.size();
    const std::vector<std::wstring> exts = ExtSubs();
    const int E = (int)exts.size();
    if (next < -1 || next >= N + E) next = -1;

    if (next < 0) {
        { std::lock_guard<std::mutex> lk(m_extMtx); m_extCur = -1; }
        m_player.SetSubStream(-1);            // 锁外调（SetSubStream 自己拿 readMtx）
        std::lock_guard<std::mutex> lk(m_subMtx);
        m_sub.Unload();
        return -1;
    }
    if (next < N) {
        { std::lock_guard<std::mutex> lk(m_extMtx); m_extCur = -1; }
        m_player.SetSubStream(next);
        const std::string hdr = m_player.SubHeader();   // 锁 subMtx，必须在下面那把锁之外取
        {
            std::lock_guard<std::mutex> lk(m_subMtx);
            m_sub.BeginEmbedded(hdr, tracks[(size_t)next].assScript,
                                (int)CanvasRect().bottom);
        }
        // 换轨会 CloseSubCodec() 清掉解码器与已解包的字幕队列，而 libass 只认「喂进来的事件」：
        // 不补一次，得等到下一句台词才有字幕。RefillSubtitles 按当前播放头强制 SubReseek
        // （清队列 + flush 解码器 + m_seekGen++），渲染线程先 FlushEvents 再把 sec-3 起的
        // chunk 喂进来，等于原地回填，不是一次跳转。位置必须切换完成后现取：倍速越高，
        // 切换耗时折算的媒体时间越多，提前取的 Clock() 会落后。
        if (!m_player.Eof()) m_player.RefillSubtitles(m_player.Clock());
        return next;
    }
    // 外挂字幕：关掉内嵌解码器（否则 PollFrame 还会把内嵌轨 chunk 喂进同一套 libass 叠在一起）；
    // 位置仍走 m_player.Clock()（媒体时间，倍速自动同步）。
    m_player.SetSubStream(-1);
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(m_subMtx);
        ok = m_sub.Load(exts[(size_t)(next - N)]);
    }
    if (!ok) {
        { std::lock_guard<std::mutex> lk(m_extMtx); m_extCur = -1; }
        return -1;
    }
    { std::lock_guard<std::mutex> lk(m_extMtx); m_extCur = next - N; }
    return next;
}


void App::SetSubtitleTrack(int next) {
    const int applied = ApplySubtitlePick(next);
    // 把这个选择记住：下次打开同一部片直接套用（-1 = 关，也是选择，要记）
    if (m_db.Ready() && m_player.Opened()) m_db.PutSub(m_player.Path(), applied);
    m_dirty = true;
}


void App::CycleAudioTrack() {
    m_player.RefreshAudioTracks();
    const std::vector<MpvAudioTrack> tracks = m_player.AudioTracks();
    if (tracks.empty()) return;
    int next = m_player.AudioTrackSel() + 1;
    if (next >= (int)tracks.size()) next = -1;
    SetAudioTrack(next);
}

void App::SetAudioTrack(int next) {
    const std::vector<MpvAudioTrack> tracks = m_player.AudioTracks();
    if (next < -1 || next >= (int)tracks.size()) next = -1;
    m_player.SetAudioTrack(next < 0 ? -1 : tracks[(size_t)next].id);
    // 把这个选择记住：下次打开同一部片直接套用（-1 = 关，也是选择，要记）
    if (m_db.Ready() && m_player.Opened()) m_db.PutAudio(m_player.Path(), next);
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

void App::TogglePause() {
    if (!m_player.Opened()) return;
    if (m_player.Eof()) {
        // 停在结尾时按空格 = 从头再放一遍，而不是对着死画面空切暂停
        m_player.Seek(0);
        m_player.SetPaused(false);
        m_finished = false;
        m_advancePosted = false;
        m_lastActivity = GetTickCount64();
        EvaluateIdle();
        m_dirty = true;
        return;
    }
    m_player.TogglePause();
    m_lastActivity = GetTickCount64();   // 暂停 → 进度板立即恢复常显；继续播放 → 从此刻重新数 3 秒
    EvaluateIdle();
    m_dirty = true;
}

// 底栏显示/隐藏。底栏是实体的一行（不是浮层），所以隐藏 = 画布长回整个客户区，
// 画面按新画布重新适配（k=1 仍是"适配画布"）。进度照走、连下播照排、按键照收。
// 隐藏时命中区返回无效（LayoutForHit）→ 那块区域归画面，可拖窗/缩放/双击全屏。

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
    if (path.empty()) return;
    // 手动载入（F4 / 字幕列表的「加载外部字幕…」）：收进外挂列表并选中（已存在则直接选中）。
    int ei = -1;
    {
        std::lock_guard<std::mutex> lk(m_extMtx);
        for (int i = 0; i < (int)m_extSubs.size(); ++i) {
            if (_wcsicmp(m_extSubs[(size_t)i].c_str(), path.c_str()) == 0) { ei = i; break; }
        }
        if (ei < 0) {
            m_extSubs.push_back(path);
            ei = (int)m_extSubs.size() - 1;
        }
    }
    const int applied = ApplySubtitlePick(m_player.SubCount() + ei);
    if (applied < 0) {
        MessageBoxW(m_hwnd, L"无法载入该字幕文件", L"VideoPlayer", MB_ICONWARNING);
        return;
    }
    if (m_db.Ready() && m_player.Opened()) m_db.PutSub(m_player.Path(), applied);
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

