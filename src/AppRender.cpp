#include "App.h"
#include "Util.h"
#include "Shot.h"


void App::StartRender() {
    m_renderQuit = false;
    m_render = std::thread([this] { RenderLoop(); });
}


void App::StopRender() {
    m_renderQuit = true;
    if (m_render.joinable()) m_render.join();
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
// 底栏占位（hud_reserve=1，默认）时画面在画布内适配/缩放/平移，永远不会钻到进度板底下；
// hud_reserve=0 时进度板悬浮在画面上，画布恒为整个客户区（进度板自动收起也不改变画面尺寸）。
// Ctrl 硬隐藏底栏时画布长回整个客户区（画面随之按全高重新适配）。
// 整个 App 里"画面多大"只有这一个入口，不许再直接拿 m_gfx 的宽高当画布。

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
            // 字幕轨总数/当前轨变化（后台探测完成、外挂列表变化、S 循环、菜单选择）时补一次重画
            static int lastSubCount = -1, lastSubSel = -2;
            const int sc = SubTotal(), ss = SubCur();
            if (sc != lastSubCount || ss != lastSubSel) {
                lastSubCount = sc; lastSubSel = ss; m_dirty = true;
            }
            static int lastAudCount = -1, lastAudSel = -2;
            const int ac = m_player.AudioTrackCount(), as = m_player.AudioTrackSel();
            if (ac != lastAudCount || as != lastAudSel) {
                lastAudCount = ac; lastAudSel = as; m_dirty = true;
            }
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
        if (m_dragSeek) pos = TimeAtX(m_hoverX.load());   // 拖动时进度条跟手，不等解码线程
        if (st.dur > 0) pos = std::clamp(pos, 0.0, st.dur);
        st.pos = pos;
        st.fps = OpenFps();
        st.speed = m_player.Speed();   // 第一行 » x1.0
        st.viewStart = m_viewStart;   // 缩放后视窗左端（1 倍时是 0 = 从片头铺起）
        st.viewSpan = ViewSpan();     // 视窗宽度：1 倍 = 全片，>1 倍 = 其中一段
        st.paused = m_pendingViewReset ? false : m_player.Paused();   // 换片空窗不算暂停（没在播也没停住）
        st.loop = m_loop;
        st.muted = m_muted;
        st.volume = m_volume.load();
        st.subTotal = SubTotal();
        st.subCur = SubCur();
        st.audioTotal = m_player.AudioTrackCount();
        st.audioCur = m_player.AudioTrackSel();
        st.hoverBar = m_hoverBar && m_dragSeek;
        st.hoverX = m_hoverX.load();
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
            // Player 每次重定位（SubReseek：seek / 回绕跳变 / RefillSubtitles）都会推进 m_seekGen
            // 并清掉旧 chunk；这里看到新代数先清 libass 事件+ReadOrder 位图，再把这一轮的
            // chunk 喂进去 —— 清和喂在同一把锁里，重读窗口不会叠成两三行。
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
            int mb = (int)std::lround(58.0f * (m_dpi / 96.0f));
            // hud_reserve=0 时画布是整窗；进度板悬浮在画面底部，显示时字幕仍让在它上方 58px，
            // 自动收起后回到窗口底 58px（与 Ctrl 隐藏底栏同一条语义，不在面板下面糊成一团）。
            if (!m_cfg.hudReserve && !m_hudHidden && !m_hudAutoHidden.load()) {
                mb += (int)std::lround(100.0f * (m_dpi / 96.0f));
            }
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

        // 字幕初始选择：内嵌轨探测完 + 同目录外挂列表已定（PlayIndex 里）之后，首次开片统一补选。
        // 上次在这部片上选过哪条就还选哪条：-2 = 没记录（外挂优先，其次内嵌第一条）、
        // -1 = 上次是关的（保持关）、>=0 = 指定那条（轨没了退回默认，总不能因为记录过期就没字幕）。
        // 统一序号：0..N-1 内嵌；N..N+E-1 外挂（第一条外挂最优先，照 mpv compare_track 外挂压内嵌）。
        if (m_autoSubPending && m_player.SubStreamsReady()) {
            m_autoSubPending = false;
            const int N = m_player.SubCount();
            const int E = ExtSubCount();
            const int total = N + E;
            const int fallback = E > 0 ? N : (N > 0 ? 0 : -1);
            int pick = fallback;
            if (m_wantSub == -1) pick = -1;
            else if (m_wantSub == -2) pick = fallback;
            else if (m_wantSub < total) pick = m_wantSub;
            else pick = fallback;
            if (pick >= 0 && m_r2dReady) {
                ApplySubtitlePick(pick);
                m_dirty = true;
            }
        }

        // 音轨列表在 mpv file-loaded 时已刷新（Opened 变 true 前 RefreshAudioTracks 已同步跑完）；
        // 上次在这部片上选过（含"关"）就套回去——-1 = 上次关、>=0 = 指定那条（轨没了保持 mpv 默认）。
        if (m_autoAudioPending && m_player.Opened()) {
            m_autoAudioPending = false;
            const std::vector<MpvAudioTrack> ts = m_player.AudioTracks();
            if (m_wantAudio == -1) {
                m_player.SetAudioTrack(-1);
                m_dirty = true;
            } else if (m_wantAudio >= 0 && m_wantAudio < (int)ts.size()) {
                m_player.SetAudioTrack(ts[(size_t)m_wantAudio].id);
                m_dirty = true;
            }
        }

        if (m_r2dReady && !m_hudHidden && !m_hudAutoHidden.load())
            m_hud.Draw((float)W, (float)H, st);
        if (m_r2dReady) { const int side = m_sideHover.load(); if (m_cfg.sideArrows && side != 0 && m_k.load() <= 1.001f) m_hud.DrawSideArrows((float)W, (float)H, st.dpi, side, m_player.Opened()); }
        // 居中列表弹层（右键字幕 = 字幕轨道；右键声音 = 音频设备）
        if (m_r2dReady && m_menuOpen.load() != kMenuNone) {
            const int kind = m_menuOpen.load();
            if (kind == kMenuSubtitle) {
                const std::vector<Player::SubStreamInfo> ts = m_player.SubStreams();
                const std::vector<std::wstring> exts = ExtSubs();
                std::vector<std::wstring> items;
                items.reserve(ts.size() + exts.size() + 2);
                items.push_back(L"关闭字幕");
                for (size_t i = 0; i < ts.size(); ++i) {
                    std::wstring extra;
                    if (!ts[i].title.empty()) extra += Utf8ToWide(ts[i].title);
                    if (!ts[i].lang.empty()) {
                        if (!extra.empty()) extra += L"  ";
                        extra += L"[" + Utf8ToWide(ts[i].lang) + L"]";
                    }
                    if (extra.empty()) extra = L"字幕 " + std::to_wstring(i + 1);
                    items.push_back(std::to_wstring(i + 1) + L"  " + extra);
                }
                for (size_t i = 0; i < exts.size(); ++i) {
                    const size_t k = exts[i].find_last_of(L"\\/");
                    const std::wstring name = k == std::wstring::npos ? exts[i] : exts[i].substr(k + 1);
                    items.push_back(std::to_wstring(ts.size() + i + 1) + L"  " + name + L"  [外挂]");
                }
                items.push_back(L"加载外部字幕…");
                m_hud.DrawMenu((float)W, (float)H, st.dpi, L"字幕轨道", items, SubCur() + 1,
                               m_menuFirst, m_menuHover);
            } else if (kind == kMenuAudioDevice) {
                const std::vector<MpvAudioDevice> devs = m_player.AudioDevices();
                std::vector<std::wstring> items;
                items.reserve(devs.size());
                for (const auto& d : devs) {
                    if (d.name == "auto") items.push_back(L"自动选择（默认设备）");
                    else if (!d.description.empty()) items.push_back(Utf8ToWide(d.description));
                    else items.push_back(Utf8ToWide(d.name));
                }
                int sel = -1;
                const std::string cur = m_player.AudioDevice();
                for (int i = 0; i < (int)devs.size(); ++i) {
                    if (devs[i].name == cur) { sel = i; break; }
                }
                m_hud.DrawMenu((float)W, (float)H, st.dpi, L"音频设备", items, sel,
                               m_menuFirst, m_menuHover);
            } else if (kind == kMenuAudioTrack) {
                const std::vector<MpvAudioTrack> ts = m_player.AudioTracks();
                std::vector<std::wstring> items;
                items.reserve(ts.size() + 1);
                items.push_back(L"关闭音轨");
                for (size_t i = 0; i < ts.size(); ++i) {
                    const MpvAudioTrack& t = ts[i];
                    std::wstring label = std::to_wstring(i + 1) + L"  ";
                    label += !t.title.empty() ? Utf8ToWide(t.title) : (L"音轨 " + std::to_wstring(i + 1));
                    std::wstring meta;
                    auto addMeta = [&](const std::wstring& s) {
                        if (s.empty()) return;
                        if (!meta.empty()) meta += L" ";
                        meta += s;
                    };
                    addMeta(Utf8ToWide(t.lang));
                    addMeta(Utf8ToWide(t.codec));
                    if (t.channels > 0) addMeta(std::to_wstring(t.channels) + L"ch");
                    if (t.samplerate > 0) {
                        wchar_t buf[32];
                        swprintf(buf, 32, L"%.1f kHz", t.samplerate / 1000.0);
                        addMeta(buf);
                    }
                    if (t.external) addMeta(L"external");
                    if (!meta.empty()) label += L"  [" + meta + L"]";
                    items.push_back(std::move(label));
                }
                const int sel = std::clamp(m_player.AudioTrackSel() + 1, 0, (int)items.size() - 1);
                m_hud.DrawMenu((float)W, (float)H, st.dpi, L"音轨", items, sel,
                               m_menuFirst, m_menuHover);
            }
        }
        // F1 快捷信息：独立覆盖层，底栏隐藏时也照样显示（是"帮助"，不是进度板的一部分）
        if (m_r2dReady && m_help) {
            // 装不下就自动关板：开着看不见、Esc 还要多按一次，是多余的。
            // 窗口放大后不会自己再弹回来，要重新按 F1——这是有意的，板子不该自己长出来。
            wchar_t seekLR[96], seekUD[96];
            if (m_cfg.seekUseSeconds) {
                swprintf(seekLR, 96, L"退 / 进 %g 秒", m_cfg.seekSecLeft);
                swprintf(seekUD, 96, L"退 / 进 %g 秒", m_cfg.seekSecUp);
            } else {
                swprintf(seekLR, 96, L"退 / 进 %g%% 片长", m_cfg.seekPctLeft);
                swprintf(seekUD, 96, L"退 / 进 %g%% 片长", m_cfg.seekPctUp);
            }
            if (!m_hud.DrawHelp((float)W, (float)H, st.dpi, m_cfg.escKey, m_cfg.enterFullscreen, m_cfg.dblclickFullscreen, seekLR, seekUD, m_cfg.subStep)) { m_help = false; m_dirty = true; }
        }
        // F2 设置面板（最上层模态；鼠标事件由 UI 线程全部拦截，不透传到底下画面/底栏）
        if (m_r2dReady && m_setOpen) {
            if (m_pickOpen) {
                // 强调色拾色器：叠在 F2 之上，同款黑半透明纯白面板
                HudPicker hp;
                hp.hue = m_pickH;
                hp.sat = m_pickS;
                hp.val = m_pickV;
                hp.rgb = m_cfg.accentRgb;
                hp.origRgb = m_pickOrig;
                for (int i = 0; i < 16; ++i) hp.custom[i] = m_pickCustom[i];
                hp.customMask = m_pickCustomMask;
                m_hud.DrawPicker((float)W, (float)H, st.dpi, hp);
            } else {
                std::vector<HudSetRow> srows;
                BuildSettingRows(srows);
                m_hud.DrawSettings((float)W, (float)H, st.dpi, srows, m_setFirst, m_setHot,
                                   m_setHoverPart, m_setDragId, m_setHover, m_setNavVisible);
                if (m_setDropId >= 0) {
                    std::vector<std::wstring> dopts;
                    int dcur = 0;
                    BuildSelectOptions(m_setDropId, dopts, dcur);
                    m_hud.DrawSelectDropdown((float)W, (float)H, st.dpi, m_setDropId, dopts, dcur,
                                             m_setDropHover);
                }
            }
        }

        media.unlock();   // 绘制指令已全部入队；Present 等垂直同步时不再占着媒体锁

        // 只有播放中才吃垂直同步；静置/悬停用 Present(0,0)，与 VideoEditor
        // draw.cpp 的 end_frame(a.playing) 同一策略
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


void App::RequestScreenshot() {
    if (!m_player.Opened()) return;
    std::wstring dir = DirOf(m_player.Path());
    std::wstring name = StemOf(m_player.Path()) + L"_" +
                        Utf8ToWide(FormatTimeFile(m_player.Clock())) + L".png";
    m_shotPath = UniquePath(dir + L"\\" + name);
    m_shotRequest = true;
}

