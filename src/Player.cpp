#include "Player.h"
#include "Audio.h"
#include "Util.h"

extern "C" {
#include "libavutil/pixdesc.h"
}

static enum AVPixelFormat GetFormatCb(AVCodecContext*, const enum AVPixelFormat* fmt) {
    for (const enum AVPixelFormat* p = fmt; *p != AV_PIX_FMT_NONE; ++p)
        if (*p == AV_PIX_FMT_D3D11) return *p;
    return fmt[0];
}

Player::~Player() { Close(); }

void Player::SetCacheMB(int mb) {
    m_cacheMB = mb < 32 ? 32 : (mb > 2048 ? 2048 : mb);
}

void Player::SetCachePx(int px) {
    m_cachePx = px <= 0 ? 0 : (px < 320 ? 320 : (px > 7680 ? 7680 : px));
}

double Player::PtsToSec(AVStream* st, int64_t pts) const {
    if (!st || pts == AV_NOPTS_VALUE) return 0.0;
    return (double)pts * av_q2d(st->time_base);
}

// 用渲染设备本身那张 D3D11 设备建 hwdevice：跳位器解出来的纹理和 mpv 的画面同属一个设备，
// VideoProcessor 直接能吃，不需要任何跨设备拷贝。
bool Player::MakeHwDevice() {
    if (m_hwDev) return true;
    if (!m_gfx || !m_gfx->Dev()) return false;
    AVBufferRef* ref = av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA);
    if (!ref) return false;
    AVHWDeviceContext* dc = (AVHWDeviceContext*)ref->data;
    AVD3D11VADeviceContext* dv = (AVD3D11VADeviceContext*)dc->hwctx;
    ID3D11Device* dev = m_gfx->Dev();
    dev->AddRef();
    dv->device = dev;
    if (av_hwdevice_ctx_init(ref) < 0) { av_buffer_unref(&ref); return false; }
    m_hwDev = ref;
    return true;
}

// ── 内嵌字幕轨 ───────────────────────────────────────────────────────────
void Player::EnumSubStreams() {
    m_subStreams.clear();
    if (!m_sfmt) return;
    for (unsigned i = 0; i < m_sfmt->nb_streams; ++i) {
        AVStream* st = m_sfmt->streams[i];
        if (st->codecpar->codec_type != AVMEDIA_TYPE_SUBTITLE) continue;
        const AVCodecDescriptor* d = avcodec_descriptor_get(st->codecpar->codec_id);
        if (!d || !(d->props & AV_CODEC_PROP_TEXT_SUB)) continue;   // 位图字幕（PGS）libass 吃不了
        SubStreamInfo info;
        info.streamIndex = (int)i;
        const AVDictionaryEntry* lang = av_dict_get(st->metadata, "language", nullptr, 0);
        const AVDictionaryEntry* title = av_dict_get(st->metadata, "title", nullptr, 0);
        if (lang) info.lang = lang->value;
        if (title) info.title = title->value;
        info.assScript = (st->codecpar->codec_id == AV_CODEC_ID_ASS ||
                          st->codecpar->codec_id == AV_CODEC_ID_SSA);
        m_subStreams.push_back(info);
    }
}

// m_subReadMtx 是「容器读取权」，非递归。所以凡是已经拿着它的人，只能调下面这对
// *Locked 版本；再调一遍带锁的包装函数＝同一线程二次加同一把非递归锁，
// 标准库当场抛 system_error("resource deadlock would occur")，进程被弹框后杀掉。
// （这个坑实打实踩过：SetSubStream → CloseSubCodec/OpenSubCodec 各锁一次。）
bool Player::OpenSubCodecLocked(int i) {
    if (!m_sfmt || i < 0 || i >= (int)m_subStreams.size()) return false;
    const int idx = m_subStreams[(size_t)i].streamIndex;
    if (idx < 0 || idx >= (int)m_sfmt->nb_streams) return false;
    AVStream* st = m_sfmt->streams[idx];
    const AVCodec* c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c) return false;
    AVCodecContext* cc = avcodec_alloc_context3(c);
    if (!cc) return false;
    if (avcodec_parameters_to_context(cc, st->codecpar) < 0) { avcodec_free_context(&cc); return false; }
    cc->pkt_timebase = st->time_base;
    if (avcodec_open2(cc, c, nullptr) < 0) { avcodec_free_context(&cc); return false; }
    {
        std::lock_guard<std::mutex> lk(m_subMtx);
        if (m_sctx) avcodec_free_context(&m_sctx);
        m_subQ.clear();
        m_subQn = 0;
        m_subHeader.clear();
        // 文本字幕解码器 init 时填 subtitle_header，正好是 ass_process_codec_private 要的
        if (cc->subtitle_header && cc->subtitle_header_size > 0)
            m_subHeader.assign((const char*)cc->subtitle_header, (size_t)cc->subtitle_header_size);
        m_sctx = cc;
    }
    m_subCursor = -1e18;
    m_subIdx = idx;
    return true;
}

bool Player::OpenSubCodec(int i) {
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    return OpenSubCodecLocked(i);
}

void Player::CloseSubCodecLocked() {
    std::lock_guard<std::mutex> lk(m_subMtx);
    if (m_sctx) avcodec_free_context(&m_sctx);
    m_subQ.clear();
    m_subQn = 0;
    m_subHeader.clear();
}

void Player::CloseSubCodec() {
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    CloseSubCodecLocked();
}

void Player::SetSubStream(int i) {
    // 换轨会换掉 m_sctx/m_sfmt 的读取状态，而渲染线程每帧都在 PumpSubs 里用它们：
    // 读取权这把锁必须拿住（锁序 readMtx → subMtx，和 PumpSubs 一致，不会反咬）。
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    CloseSubCodecLocked();
    m_subCursor = -1e18;
    if (!m_sfmt || i < 0 || i >= (int)m_subStreams.size()) { m_subSel = -1; return; }
    if (!OpenSubCodecLocked(i)) { m_subSel = -1; return; }
    m_subSel = i;
    m_seekGen.fetch_add(1);    // 渲染线程据此把 libass 里的事件清掉
}

std::string Player::SubHeader() {
    std::lock_guard<std::mutex> lk(m_subMtx);
    return m_subHeader;
}

bool Player::PollSubtitle(SubChunk& out) {
    std::lock_guard<std::mutex> lk(m_subMtx);
    if (m_subQ.empty()) return false;
    out = std::move(m_subQ.front());
    m_subQ.pop_front();
    m_subQn = (int)m_subQ.size();
    return true;
}

// 把字幕容器的读取位置摆到 sec-3s。
//
// 为什么是 3 秒而不是 12 秒：字幕是「事件」，往前留一点是为了让跨过目标时刻的那一句
// 从头读到；但 mkv 的包是视频/音频/字幕混在一个 cluster 里，往回 12 秒＝要把 12 秒的
// 视频包全读一遍，几十毫秒起步。3 秒够盖住一句台词的头，也不会让读取预算爆掉。
//
// 关键：seek 用**字幕流索引**。用 -1（默认流）会落到视频流的关键帧上，mkv 的字幕包
// 未必在同一个 cluster 起点，读出来的起点会漂。字幕流索引的 seek 让 demuxer 直接
// 定位到含该时刻的 cluster，之后顺序读几百个包就到目标了。
void Player::SubReseek(double sec) {
    if (!m_sfmt || !m_sctx) return;
    double from = sec - 3.0;
    if (from < 0.0) from = 0.0;
    int si = m_subIdx;
    int r = -1;
    if (si >= 0 && si < (int)m_sfmt->nb_streams) {
        AVStream* st = m_sfmt->streams[si];
        const int64_t ts = av_rescale_q((int64_t)llround(from * AV_TIME_BASE),
                                        AV_TIME_BASE_Q, st->time_base);
        r = avformat_seek_file(m_sfmt, si, INT64_MIN, ts, INT64_MAX, AVSEEK_FLAG_BACKWARD);
    }
    if (r < 0) {
        const int64_t ts = (int64_t)llround(from * AV_TIME_BASE);
        r = avformat_seek_file(m_sfmt, -1, INT64_MIN, ts, INT64_MAX, AVSEEK_FLAG_BACKWARD);
    }
    if (r < 0) {
        m_subCursor = -1e18;
        return;
    }
    {
        std::lock_guard<std::mutex> lk(m_subMtx);
        avcodec_flush_buffers(m_sctx);
        m_subQ.clear();
        m_subQn = 0;
    }
    m_subCursor = from - 0.001;
}

// 顺序往前读，只解选中的那条字幕轨，读到 sec+2.5s 收手。
//
// 【别再写成"每帧 reseek"】以前的写法是：cursor 落后 1 秒就 reseek 回 sec-12，
// 而单帧预算只有 64 个包（mkv 里 64 个包 ≈ 2.5 秒的视频）。于是每帧都把 cursor
// 拽回 sec-12 再读 2.5 秒，永远走不到 sec 附近 —— 字幕一条都喂不进来。
// 现在：落后 4 秒才 reseek（一次补 3 秒的窗口），单次读取按**时间**截断而不是包数，
// 一帧之内一定推到 sec+2.5，下一帧只做"补一点"，不会再来回跳。
void Player::PumpSubs(double sec, bool force) {
    const int sel = m_subSel.load();
    if (!m_open.load() || sel < 0 || sel >= (int)m_subStreams.size()) return;
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    if (!m_sfmt || !m_sctx) return;
    const int idx = m_subStreams[(size_t)sel].streamIndex;
    if (idx < 0 || idx >= (int)m_sfmt->nb_streams) return;

    if (force || m_subCursor < sec - 4.0 || m_subCursor > sec + 6.0) SubReseek(sec);
    if (m_subCursor > sec + 2.5) return;                  // 已经读到前面去了

    const double t0 = NowSeconds();
    AVPacket* pkt = av_packet_alloc();
    if (!pkt) return;
    for (;;) {
        // 两个刹车：读满 5.5 秒的字幕窗口就停（正常一帧内停），
        // 或者单帧最多花 12ms（极端情况下不把 UI 线程拖住）。
        if (av_read_frame(m_sfmt, pkt) < 0) break;
        if (pkt->stream_index == idx) {
            const double p = pkt->pts != AV_NOPTS_VALUE
                                 ? PtsToSec(m_sfmt->streams[idx], pkt->pts) : m_subCursor;
            if (p >= sec - 3.0) DecodeSubPacket(pkt);
            m_subCursor = p;
            av_packet_unref(pkt);
            if (p > sec + 2.5) break;
        } else {
            av_packet_unref(pkt);
        }
        if (NowSeconds() - t0 > 0.012) break;
    }
    av_packet_free(&pkt);
}

void Player::RefillSubtitles(double sec) {
    if (!m_open.load()) return;
    if (sec < 0.0) sec = 0.0;
    if (m_duration > 0.0 && sec > m_duration) sec = m_duration;
    if (m_subSel.load() < 0) return;
    m_subRefill = 1;
    m_seekGen.fetch_add(1);
    PumpSubs(sec, true);
    m_subRefill = 0;
}

void Player::DecodeSubPacket(AVPacket* pkt) {
    const int sel = m_subSel.load();
    if (sel < 0) return;
    std::lock_guard<std::mutex> lk(m_subMtx);
    AVCodecContext* cc = m_sctx;
    if (!cc || !m_sfmt) return;
    if (pkt->stream_index != m_subStreams[(size_t)sel].streamIndex) return;
    AVStream* st = m_sfmt->streams[pkt->stream_index];
    AVSubtitle sub{};
    int got = 0;
    const AVRational ms{ 1, 1000 };
    if (avcodec_decode_subtitle2(cc, &sub, &got, pkt) >= 0 && got) {
        const long long pktMs = pkt->pts == AV_NOPTS_VALUE ? 0 : av_rescale_q(pkt->pts, st->time_base, ms);
        const long long pktDur = pkt->duration > 0 ? av_rescale_q(pkt->duration, st->time_base, ms) : 0;
        for (unsigned r = 0; r < sub.num_rects; ++r) {
            const char* line = sub.rects[r]->ass;
            if (!line) continue;   // 位图字幕没有 ass 行
            SubChunk c;
            c.startMs = pktMs + (long long)sub.start_display_time;
            c.durMs = sub.end_display_time == UINT32_MAX
                          ? pktDur
                          : (long long)sub.end_display_time - (long long)sub.start_display_time;
            if (c.durMs <= 0) c.durMs = 2000;
            c.line = line;
            m_subQ.push_back(std::move(c));
        }
        m_subQn = (int)m_subQ.size();
    }
    avsubtitle_free(&sub);
}

// ── 打开 / 关闭 ──────────────────────────────────────────────────────────
bool Player::PreInit(Gfx* gfx) {
    m_gfx = gfx;
    if (!m_gfx || !m_gfx->Dev()) return false;
    if (m_mpv.Inited()) return true;
    return m_mpv.Init(m_gfx, m_gfx->Hwnd(), WM_APP_MPV_FRAME);
}

bool Player::Open(const std::wstring& path, Gfx* gfx, Audio* audio) {
    Close();
    m_path = path;
    m_gfx = gfx;
    m_audio = audio;
    if (!m_gfx || !m_gfx->Dev()) return false;
    if (!m_mpv.Inited()) {
        if (!m_mpv.Init(m_gfx, m_gfx->Hwnd(), WM_APP_MPV_FRAME)) return false;
    }

    // 字幕单独开一份解封装（只用来读字幕包），和画面/跳位器互不相干。
    // 分析上限压小：这里只要认出字幕轨，不需要为它读几 MB 码流（4K 片上那一步能吃掉半秒）。
    std::string u8 = WideToUtf8(path);
    if (avformat_open_input(&m_sfmt, u8.c_str(), nullptr, nullptr) >= 0) {
        m_sfmt->probesize = 256 * 1024;
        m_sfmt->max_analyze_duration = AV_TIME_BASE / 4;
        if (avformat_find_stream_info(m_sfmt, nullptr) < 0) { avformat_close_input(&m_sfmt); }
        else EnumSubStreams();
    } else {
        m_sfmt = nullptr;
    }

    MakeHwDevice();   // 失败只是跳位器不可用，mpv 那条路照走

    if (!m_mpv.Open(path)) { Close(); return false; }

    // 【不许把「宽高还没到」当成「打不开」】
    // loadfile 是异步的，而大 mkv 开容器 + 建解码器要一两秒。以前在这里 Sleep 轮询宽高、
    // 等不到就 Close 报失败 —— 1080p HEVC 的 mkv 正好卡在这条线上，于是"打不开"。
    // 现在：命令发出去就算开成功，宽高由事件线程补，RefreshMeta 负责收尾（算仓预算）。
    m_vW = m_mpv.Width();
    m_vH = m_mpv.Height();
    m_duration = m_mpv.Duration();
    m_fps = m_mpv.Fps();
    m_hasAudio = false;      // 按策略：音频不参与（mpv 那边 aid=no）
    m_metaDirty = true;
    if (m_vW > 0 && m_vH > 0) SetupCache();   // 尺寸已经在手上就先算，没到就等 RefreshMeta

    m_preview = false;
    m_previewPts = 0.0;
    m_scrubbing = false;
    m_waitMpv = -1.0;
    m_scrubWant = -1.0;
    m_scrubSent = -1.0;
    m_paused = false;
    m_speed = 1.0;
    m_seekGen.fetch_add(1);
    m_subRefill = 0;
    m_subCursor = -1e18;
    m_subSel = -1;
    m_scaleBroken = false;
    m_mpv.SetSpeed(1.0);
    m_mpv.SetPaused(false);
    m_mpv.SetLoop(m_loop.load());   // 换片后 loop-file 要重新套：否则第二部片开始就不再循环
    m_open = true;
    return true;
}

// 帧仓预算与「后撤多少秒」都依赖视频尺寸，所以只能在宽高等到手之后算一次。
void Player::SetupCache() {
    if (m_vW <= 0 || m_vH <= 0) return;
    int tw = 0, th = 0;
    CacheSize(m_vW, m_vH, tw, th);
    const long long fb = (long long)tw * th * 3 / 2;
    const long long bytes = (long long)m_cacheMB << 20;
    m_store.SetBudget(bytes);
    m_capFrames = fb > 0 ? (int)std::clamp<long long>(bytes / fb, 8, 4000) : 24;
    const double f = m_fps.load() > 1.0 ? m_fps.load() : 25.0;
    const double avail = (double)m_capFrames - kAheadFrames - 2.0;
    m_behindSec = std::min(kBehindSec, std::max(0.1, avail > 0 ? avail / f : 0.0));
}

void Player::RefreshMeta() {
    if (!m_open.load()) return;
    // 尺寸是异步到的：到了就把仓预算补上，并把「开片失败」误判撤掉
    if (m_vW <= 0 || m_vH <= 0) {
        const int w = m_mpv.Width(), h = m_mpv.Height();
        if (w > 0 && h > 0) {
            m_vW = w;
            m_vH = h;
            if (m_duration <= 0.0) m_duration = m_mpv.Duration();
            if (m_fps <= 1.0) m_fps = m_mpv.Fps();
            SetupCache();
            m_metaDirty = true;
        }
    }
    if (m_metaDirty.load()) {
        const double d = m_mpv.Duration();
        const double f = m_mpv.Fps();
        if (d > 0.0) m_duration = d;
        if (f > 1.0) m_fps = f;
        if (m_mpv.Eof()) m_metaDirty = false;   // 到头了还不给就算了，别每帧问
        if (d > 0.0 && f > 1.0) m_metaDirty = false;
    }
}

void Player::Close() {
    m_open = false;
    m_subSel = -1;
    m_scrubWant = -1.0;
    m_scrubSent = -1.0;
    JumperClose();

    CloseSubCodec();
    m_subStreams.clear();
    if (m_sfmt) avformat_close_input(&m_sfmt);
    if (m_hwDev) av_buffer_unref(&m_hwDev);
    m_mpv.Close();

    {
        std::lock_guard lk(m_mtx);
        m_store.Clear();
    }
    DropCurrent();

    m_vW = m_vH = 0;
    m_duration = 0.0;
    m_fps = 0.0;
    m_preview = false;
    m_waitMpv = -1.0;
    m_scrubbing = false;
    m_hasAudio = false;
    m_subCursor = -1e18;
}

// ── 时钟 / 跳转 ──────────────────────────────────────────────────────────
double Player::Clock() const {
    if (!m_open.load() && m_vW == 0) return 0.0;
    // 拖动中 / 松手后还没落地：位置就报光标（松手那一格）。落地后归 mpv 的 time-pos。
    if (m_preview.load()) return m_previewPts.load();
    const double w = m_waitMpv.load();
    if (w >= 0.0) return w;
    return m_mpv.TimePos();
}

void Player::SetPaused(bool v) {
    m_preview = false;      // 恢复播放：位置归 mpv
    m_waitMpv = -1.0;
    m_scrubWant = -1.0;
    m_paused = v;
    m_mpv.SetPaused(v);
}

void Player::TogglePause() { SetPaused(!m_paused.load()); }

void Player::Seek(double sec) {
    if (!m_open.load()) return;
    if (sec < 0.0) sec = 0.0;
    if (m_duration > 0.0 && sec > m_duration - 0.04) sec = std::max(0.0, m_duration - 0.04);
    // 只有 mpv 一个画面源：位置先报这一格（进度条立刻响应），精确 seek 异步发出去，
    // 落地（seeking 结束 + time-pos 到位）后位置归 mpv。UI 线程一秒都不等。
    m_scrubbing = false;
    m_previewPts = sec;
    m_preview = true;
    m_scrubWant = sec;
    m_scrubSent = -1.0;
    m_waitMpv = sec;
    m_waitDeadline = NowSeconds() + 3.0;
    PumpScrubSeek();
    RefillSubtitles(sec);
}

void Player::SeekRelative(double d) {
    double t = Clock() + d;
    if (t < 0) t = 0;
    if (m_duration > 0 && t > m_duration) t = m_duration;
    Seek(t);
}

void Player::SetSpeed(double s) {
    m_speed = s;
    m_mpv.SetSpeed(s);
}

void Player::SetMuted(bool v) { m_mpv.SetMuted(v); }

void Player::SetLoop(bool v) {
    m_loop = v;
    m_mpv.SetLoop(v);
}

bool Player::AtEnd() const { return !m_preview.load() && m_mpv.Eof(); }

bool Player::ScrubMoving() const {
    return m_scrubbing.load() && (NowSeconds() - m_lastScrubMove) < 0.15;
}

// 拖动预览：画面**只认 mpv**，而且每一记 seek 都是精确的（absolute+exact）。
//
// 为什么不再用跳位器/关键帧近似帧顶：
//   1) 关键帧 seek 只落到最近的关键帧，和光标指的那一格能差几十帧 —— "画面说谎"；
//   2) 仓帧和 mpv 是两个坐标系，松手后 mpv 落到真值那一帧，画面必然跳一下 —— "被欺骗"。
//   现在只有一个画面源，拖到哪儿那一帧就是 mpv 解到的那一帧，松手后还是它，不跳。
//
// 跟手靠「单飞 + 合并」：一次只让一记 seek 在途（mpv 的 seeking / 命令回复为准），
// 回来之后立刻补发光标的最新位置。中间那些中间态全部丢掉，所以不会积压、不会越拖越慢。
void Player::Scrub(double sec) {
    if (!m_open.load()) return;
    if (sec < 0.0) sec = 0.0;
    if (m_duration > 0.0 && sec > m_duration) sec = m_duration;
    if (!m_scrubbing.exchange(true)) {
        m_scrubWasPaused = m_paused.load();
        m_scrubSent = -1.0;
        if (!m_scrubWasPaused) m_mpv.SetPaused(true);   // 拖动这几十毫秒先暂停，别让播放时钟抢在 seek 前面
    }
    m_previewPts = sec;
    m_preview = true;
    m_scrubWant = sec;
    m_lastScrubMove = NowSeconds();
    PumpScrubSeek();
}

// 单飞：没在途就发「光标现在的位置」。半帧以内视为同一格，不重复发。
void Player::PumpScrubSeek() {
    const double want = m_scrubWant.load();
    if (want < 0.0) return;
    if (m_mpv.SeekBusy()) return;
    const double fps = m_fps.load() > 1.0 ? m_fps.load() : 25.0;
    if (m_scrubSent >= 0.0 && std::fabs(want - m_scrubSent) <= 0.35 / fps) return;
    m_scrubSent = want;
    m_mpv.SeekExact(want);
}

// 松手：画面仍然只认 mpv，位置就停在松手那一格（不再等"落地"再交还，也没有第二个源可交还）。
void Player::EndScrub(double sec) {
    if (!m_open.load()) return;
    if (sec < 0.0) sec = 0.0;
    if (m_duration > 0.0 && sec > m_duration - 0.04) sec = std::max(0.0, m_duration - 0.04);
    m_scrubbing = false;
    m_previewPts = sec;
    m_scrubWant = sec;
    // 松手这一记必须是精确的：它决定"播放从哪一帧开始"。在途的话就等它在途结束由
    // RenderMpv 里的 PumpScrubSeek 补发（m_scrubWant 还留着），绝不丢。
    PumpScrubSeek();
    m_waitMpv = sec;
    m_waitDeadline = NowSeconds() + 3.0;
    // 直接调 mpv，不走 SetPaused：SetPaused 会清掉 m_scrubWant/m_waitMpv，
    // 松手这一记 seek 就丢了（进度条跳回旧位置、画面也不去目标）。
    if (!m_scrubWasPaused) m_mpv.SetPaused(false);
    m_paused = m_scrubWasPaused;
    RefillSubtitles(sec);
}

// ── 画面 ─────────────────────────────────────────────────────────────────
bool Player::RenderMpv() {
    if (m_vW <= 0 || m_vH <= 0) return false;
    if (!m_mpv.SetTarget(m_vW, m_vH)) return false;

    // 拖动中：上一记精确 seek 回来了，就立刻补发光标的最新位置（合并所有中间态）。
    PumpScrubSeek();

    const bool drew = m_mpv.Render();

    const double want = m_waitMpv.load();
    if (want >= 0.0) {
        // 落地判据：没有 seek 在途、而且 mpv 真画了新帧。精确 seek 保证落点就是那一格，
        // 所以不必再拿 time-pos 去比——松手就恢复播放时 time-pos 会往前跑，比它永远比不中。
        const bool landed = drew && !m_mpv.SeekBusy();
        if (landed || NowSeconds() > m_waitDeadline) {
            m_preview = false;           // 位置显示交回 mpv 的 time-pos
            m_waitMpv = -1.0;
        }
    }
    return drew;
}

// 帧仓不再参与画面：拖动/跳位全部由 mpv 的精确 seek 出帧（见 Scrub/PumpScrubSeek）。
// 保留这个入口只为推进字幕（PumpSubs 要跟着 Clock 走）。
bool Player::PollFrame(VidFrameInfo& out) {
    (void)out;
    if (!m_open.load() || m_vW <= 0) return false;
    PumpSubs(Clock());
    return false;
}

bool Player::CurrentTexture(VidFrameInfo& out) const {
    std::lock_guard lk(const_cast<Player*>(this)->m_curMtx);
    if (!m_current.tex) return false;
    out.tex = m_current.tex;
    out.slice = m_current.slice;
    out.fmt = m_current.fmt;
    out.w = m_current.w;
    out.h = m_current.h;
    out.pts = (double)m_currentPts;
    return true;
}

// ── 帧仓 ────────────────────────────────────────────────────────────────
void Player::CacheSize(int sw, int sh, int& tw, int& th) const {
    tw = sw > 0 ? sw : 2;
    th = sh > 0 ? sh : 2;
    int want = m_cachePx;
    if (want <= 0 && m_gfx && m_gfx->Width() > 0) want = (int)m_gfx->Width();
    if (want > 0 && tw > want) {
        const double k = (double)want / (double)tw;
        tw = want & ~1;
        th = (int)std::lround((double)sh * k) & ~1;
    }
    if (tw < 2) tw = 2;
    if (th < 2) th = 2;
}

bool Player::PutScaledFrame(AVFrame* f, double pts) {
    if (!f) return false;
    if (f->format != AV_PIX_FMT_D3D11 || !f->data[0] || !m_gfx) { av_frame_free(&f); return true; }

    auto* src = reinterpret_cast<ID3D11Texture2D*>(f->data[0]);
    const UINT slice = (UINT)(uintptr_t)f->data[1];
    DXGI_FORMAT sfmt = DXGI_FORMAT_NV12;
    if (f->hw_frames_ctx) {
        auto* hf = (AVHWFramesContext*)f->hw_frames_ctx->data;
        if (hf && hf->sw_format == AV_PIX_FMT_P010) sfmt = DXGI_FORMAT_P010;
    }
    int tw = 0, th = 0;
    CacheSize(f->width, f->height, tw, th);

    int cw = tw, chh = th;
    ID3D11Texture2D* scaled = m_gfx->ScaleNV12(src, slice, sfmt, f->width, f->height, tw, th, &cw, &chh);
    av_frame_free(&f);
    if (!scaled) { m_scaleBroken = true; return true; }

    GpuFrame g;
    g.tex = scaled;
    g.slice = 0;
    g.fmt = (cw != tw) ? sfmt : DXGI_FORMAT_NV12;
    g.w = cw;
    g.h = chh;

    std::lock_guard lk(m_mtx);
    if (!m_open.load()) { g.Release(); return false; }
    m_store.Put(g, pts);
    return true;
}

void Player::SetCurrent(const GpuFrame* f, double pts) {
    if (!f || !f->tex) return;
    f->tex->AddRef();
    std::lock_guard lk(m_curMtx);
    m_current.Release();
    m_current = *f;
    m_currentPts = pts;
}

void Player::DropCurrent() {
    std::lock_guard lk(m_curMtx);
    m_current.Release();
}

// ── 跳位读取器 ───────────────────────────────────────────────────────────
// 交互路径上不再有 seek：点哪儿、悬停哪儿，都只把「位置」交给这一路，它自己定位、
// 从关键帧解到目标、帧直接进仓。mpv 那边一帧都不用等。
bool Player::JumperOpen() {
    if (m_jctx) return true;
    if (m_path.empty() || !m_hwDev || !m_gfx) return false;

    std::string u8 = WideToUtf8(m_path);
    if (avformat_open_input(&m_jfmt, u8.c_str(), nullptr, nullptr) < 0) { m_jfmt = nullptr; return false; }
    if (avformat_find_stream_info(m_jfmt, nullptr) < 0) { avformat_close_input(&m_jfmt); return false; }
    m_jIdx = av_find_best_stream(m_jfmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (m_jIdx < 0) { avformat_close_input(&m_jfmt); return false; }

    AVStream* st = m_jfmt->streams[m_jIdx];
    const AVCodec* c = avcodec_find_decoder(st->codecpar->codec_id);
    if (!c) { avformat_close_input(&m_jfmt); return false; }
    m_jctx = avcodec_alloc_context3(c);
    if (!m_jctx) { avformat_close_input(&m_jfmt); return false; }
    if (avcodec_parameters_to_context(m_jctx, st->codecpar) < 0) { JumperClose(); return false; }
    m_jctx->hw_device_ctx = av_buffer_ref(m_hwDev);
    m_jctx->get_format = GetFormatCb;
    m_jctx->pkt_timebase = st->time_base;
    m_jctx->extra_hw_frames = 4;
    if (avcodec_open2(m_jctx, c, nullptr) < 0) { JumperClose(); return false; }

    m_jlanded = -1.0;
    m_jquit = false;
    m_jsoft = -1.0;
    if (!m_jthread.joinable()) m_jthread = std::thread(&Player::JumperProc, this);
    return true;
}

void Player::JumperClose() {
    m_jquit = true;
    m_jcv.notify_all();
    if (m_jthread.joinable()) m_jthread.join();
    if (m_jctx) avcodec_free_context(&m_jctx);
    if (m_jfmt) avformat_close_input(&m_jfmt);
    m_jIdx = -1;
    m_jbusy = false;
    m_jpending = false;
}

bool Player::PreviewJump(double sec) {
    if (!JumperOpen()) return false;
    m_jtarget = sec;
    m_jgen.fetch_add(1);
    m_jpending = true;
    m_jcv.notify_all();
    return true;
}

void Player::PreviewPrefetch(double sec) {
    if (m_jbusy.load() || m_jpending.load()) { m_jsoft = sec; return; }
    if (m_jlanded.load() >= 0.0) {
        const double fps = m_fps.load() > 1.0 ? m_fps.load() : 25.0;
        if (std::fabs(sec - m_jlanded.load()) <= 2.0 / fps) return;   // 这一格已经在仓里
    }
    PreviewJump(sec);
}

void Player::JumperProc() {
    AVPacket* pkt = av_packet_alloc();
    double cur = -1e18;
    while (!m_jquit) {
        {
            std::unique_lock<std::mutex> lk(m_jmtx);
            m_jcv.wait_for(lk, std::chrono::milliseconds(50), [&] {
                return m_jquit.load() || m_jpending.load();
            });
            if (m_jquit) break;
            if (!m_jpending) continue;
            m_jpending = false;
        }

        const double tgt = m_jtarget.load();
        const uint64_t gen = m_jgen.load();
        const double fps = m_fps.load() > 1.0 ? m_fps.load() : 25.0;
        const double fdur = 1.0 / fps;
        m_jbusy = true;

        // 顺解走不走得到：走得到就接着往前走，别定位（拖动、逐格前后走都落在这条上）
        const bool canWalk = cur > -1e17 && tgt >= cur - fdur * 1.5 && tgt <= cur + 1.5;
        if (!canWalk) {
            const int64_t ts = (int64_t)(tgt * AV_TIME_BASE);
            const int r = avformat_seek_file(m_jfmt, m_jIdx, INT64_MIN, ts, INT64_MAX, AVSEEK_FLAG_BACKWARD);
            if (r < 0) { m_jbusy = false; continue; }
            avcodec_flush_buffers(m_jctx);
            m_jctx->skip_frame = AVDISCARD_DEFAULT;
            cur = -1e18;
        }

        // 窗口 1 钉在目标上：身后那一秒（后退弹药）+ 身前 0.8 秒
        {
            std::lock_guard lk(m_mtx);
            m_store.SetWindow(1, tgt, m_behindSec, 0.8);
        }

        bool landed = false;
        const double aheadUntil = tgt + 0.8;
        while (!m_jquit && gen == m_jgen.load()) {
            int r = av_read_frame(m_jfmt, pkt);
            if (r < 0) break;
            if (pkt->stream_index != m_jIdx) { av_packet_unref(pkt); continue; }

            const double pps = pkt->pts != AV_NOPTS_VALUE
                                   ? PtsToSec(m_jfmt->streams[m_jIdx], pkt->pts) : -1.0;
            m_jctx->skip_frame = (pps >= 0.0 && pps + 0.5 < tgt) ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;

            const int sr = avcodec_send_packet(m_jctx, pkt);
            av_packet_unref(pkt);
            if (sr < 0) continue;
            for (;;) {
                AVFrame* f = av_frame_alloc();
                const int rr = avcodec_receive_frame(m_jctx, f);
                if (rr < 0) { av_frame_free(&f); break; }
                const double pts = PtsToSec(m_jfmt->streams[m_jIdx], f->pts);
                cur = pts;
                if (pts + 0.02 < tgt) { av_frame_free(&f); continue; }   // 还没到目标
                PutScaledFrame(f, pts);
                if (!landed) { landed = true; m_jlanded = pts; }
            }
            if (landed && cur >= aheadUntil) break;
        }
        m_jbusy = false;
        const double soft = m_jsoft.exchange(-1.0);
        if (soft >= 0.0 && !m_jquit) {
            m_jtarget = soft;
            m_jpending = true;
        }
    }
    av_packet_free(&pkt);
}