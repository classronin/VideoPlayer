#include "Player.h"
#include "Util.h"

Player::~Player() {
    Close();
    // 常驻探测线程在这里收（程序退出/对象销毁才 join，运行中一个 join 都没有）
    {
        std::lock_guard<std::mutex> lk(m_probeMtx);
        m_probeQuit = true;
    }
    m_probeCv.notify_all();
    if (m_probeThread.joinable()) m_probeThread.join();
}

double Player::PtsToSec(AVStream* st, int64_t pts) const {
    if (!st || pts == AV_NOPTS_VALUE) return 0.0;
    return (double)pts * av_q2d(st->time_base);
}

// ── 内嵌字幕轨 ───────────────────────────────────────────────────────────
void Player::EnumSubStreams() {
    m_subStreams.clear();
    m_subCount = 0;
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
    m_subCount = (int)m_subStreams.size();
}

// m_subStreams 的对外出口：返回拷贝。探测线程在写它（EnumSubStreams），
// UI 线程要读就得拿同一把读取权，返回引用等于把数据交给锁外的人。
std::vector<Player::SubStreamInfo> Player::SubStreams() const {
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    return m_subStreams;
}

// ── 字幕探测线程（常驻）─────────────────────────────────────────────────
// 为什么不让 UI 线程自己探：Open 里原来直接 avformat_open_input + find_stream_info，
// 4K HEVC 的 mkv 在机械盘上这一对要一到两秒，期间消息循环不转 —— 画面停在旧帧、
// 系统光标变沙漏，用户看到的就是「换个片子像卡死」。这两步只为了知道「有没有文本字幕轨」，
// 完全可以晚半秒到：mpv 自己本来就是异步 loadfile，画面先出来。
//
// 为什么是常驻线程而不是每次 new 一个：上一版用一次性线程 + join 收尾，频繁开关片时
// UI 线程要等上一个探测真的退出（avformat 卡在解码探测里时回调不一定生效），
// 表现就是「连续按 A/Z 转沙漏、像死循环」。现在换片只是把代号往前推，
// 在跑的任务自己发现代号变了就扔结果，UI 线程一个 join 都不做。
int Player::ProbeInterrupt(void* o) {
    Player* p = static_cast<Player*>(o);
    return p->m_probeGen.load() != p->m_probeCurGen.load() ? 1 : 0;
}

void Player::StartSubProbe(const std::wstring& path) {
    {
        std::lock_guard<std::mutex> rl(m_subReadMtx);
        CloseSubCodecLocked();
        if (m_sfmt) avformat_close_input(&m_sfmt);
        m_subStreams.clear();
        m_subCount = 0;
    }
    m_subSel = -1;
    m_subReady = false;
    {
        std::lock_guard<std::mutex> lk(m_probeMtx);
        m_probePath = path;
        ++m_probeReqGen;
        m_probeGen = m_probeReqGen;      // 旧任务立刻失效（它的 IO 会在中断回调里退出）
        if (!m_probeThread.joinable())
            m_probeThread = std::thread(&Player::SubProbeProc, this);
    }
    m_probeCv.notify_all();
}

void Player::StopSubProbe() {
    // 只作废，不 join：join 等于把 UI 线程押在 avformat 里，正是「换片沙漏」的来源。
    std::lock_guard<std::mutex> lk(m_probeMtx);
    m_probePath.clear();
    ++m_probeReqGen;
    m_probeGen = m_probeReqGen;
    m_subReady = true;                   // 没有待探测的东西了
}

void Player::SubProbeProc() {
    for (;;) {
        std::wstring path;
        uint64_t gen = 0;
        {
            std::unique_lock<std::mutex> lk(m_probeMtx);
            m_probeCv.wait(lk, [&] { return m_probeQuit || m_probeReqGen != m_probeDoneGen; });
            if (m_probeQuit) return;
            gen = m_probeReqGen;
            m_probeDoneGen = gen;
            path = m_probePath;
        }
        if (path.empty()) continue;
        DoSubProbe(path, gen);
    }
}

void Player::DoSubProbe(const std::wstring& path, uint64_t gen) {
    m_probeCurGen = gen;
    if (m_probeGen.load() != gen) return;      // 还没开始就被顶掉
    const std::string u8 = WideToUtf8(path);
    // 中断回调必须在 open 之前就挂在 context 上（open 自己会读 IO，正是最慢的那段），
    // 所以先 alloc_context 再交给 open_input —— 它接受"带参数的 context"。
    AVFormatContext* fmt = avformat_alloc_context();
    if (!fmt) { if (m_probeGen.load() == gen) m_subReady = true; return; }
    fmt->interrupt_callback.callback = &Player::ProbeInterrupt;
    fmt->interrupt_callback.opaque = this;
    if (avformat_open_input(&fmt, u8.c_str(), nullptr, nullptr) < 0) {
        avformat_close_input(&fmt);
        if (m_probeGen.load() == gen) m_subReady = true;   // 探不动也算"探完"
        return;
    }
    // 分析上限压小：这里只要认出字幕轨，不需要为它读几 MB 码流（4K 片上那一步能吃掉半秒）。
    fmt->probesize = 256 * 1024;
    fmt->max_analyze_duration = AV_TIME_BASE / 4;
    const int r = avformat_find_stream_info(fmt, nullptr);
    if (r < 0 || m_probeGen.load() != gen) {
        avformat_close_input(&fmt);
        if (m_probeGen.load() == gen) m_subReady = true;
        return;
    }
    {
        std::lock_guard<std::mutex> rl(m_subReadMtx);
        if (m_probeGen.load() != gen) {    // 拿锁之前刚被换片作废：这份上下文直接扔掉
            avformat_close_input(&fmt);
            m_subReady = true;
            return;
        }
        if (m_sfmt) avformat_close_input(&m_sfmt);
        m_sfmt = fmt;
        EnumSubStreams();
    }
    if (m_probeGen.load() == gen) m_subReady = true;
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
    // 照抄 mpv sub/lavc_conv.c:93 的 flags2=+ass_ro_flush_noop：
    // avcodec_flush_buffers()（SubReseek 每次重定位都调）不许把文本字幕解码器的
    // readorder 归零（libavcodec/ass.c:166-171 ff_ass_decoder_flush 默认会归零）。
    // 重定位时 libass 侧由 FlushEvents 清干净，但同一轮重读里 readorder 仍须单调，
    // 否则同一个解码器读出的不同 cue 会拿同一个 ReadOrder 互相撞死（libass ass.c:1344）。
    AVDictionary* opts = nullptr;
    av_dict_set(&opts, "flags2", "+ass_ro_flush_noop", 0);
    const int opened = avcodec_open2(cc, c, &opts);
    av_dict_free(&opts);
    if (opened < 0) { avcodec_free_context(&cc); return false; }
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
    m_subPos = -1e18;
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
    m_subPos = -1e18;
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

// 把字幕容器摆到 sec-3s，并作废上一段读取留下的一切：
//   - 清解码队列、flush 解码器；
//   - m_seekGen++：渲染线程在喂新 chunk 之前必做 `Sub::FlushEvents()`（清 libass 事件
//     + ReadOrder 判重位图）。重定位是唯一的"旧事件作废"时刻，清完再从 sec-3 顺序重读，
//     同一条 cue 只可能进 libass 一次，不需要再自己维护第三套判重表。
//
// 为什么是 3 秒：字幕是「事件」，往前留一点是为了让跨过目标时刻的那一句从头读到；
// mkv 的包是视频/音频/字幕混在一个 cluster 里，往回太多＝要把整段视频包重读一遍。
//
// 关键：seek 用**字幕流索引**。用 -1（默认流）会落到视频流的关键帧上，mkv 的字幕包
// 未必在同一个 cluster 起点。字幕流索引的 seek 让 demuxer 直接定位到含该时刻的 cluster。
void Player::SubReseek(double sec) {
    double from = sec - 3.0;
    if (from < 0.0) from = 0.0;
    int si = m_subIdx;
    int r = -1;
    if (m_sfmt && m_sctx) {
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
    }
    {
        // 清队列、flush 解码器、推进代号在同一把锁里完成：渲染线程读 m_seekGen 也持这把锁，
        // 不会出现"看到新代号但队列里还是旧位置的 chunk"或反过来。
        std::lock_guard<std::mutex> lk(m_subMtx);
        if (m_sctx) avcodec_flush_buffers(m_sctx);
        m_subQ.clear();
        m_subQn = 0;
        m_seekGen.fetch_add(1);
    }
    m_subCursor = (r >= 0) ? from - 0.001 : -1e18;
}

// 顺序往前读，只解选中的那条字幕轨，读到 sec+ahead 收手。
//
// 两个位置各管一事，不要混：
//   - m_subPos    上次 PumpSubs 看到的播放头位置：只用来判断"播放头真的跳了吗"
//                 （seek / 循环回绕）。跳了就 SubReseek(sec)，否则绝不重定位。
//   - m_subCursor 解封装已经读到哪一句（最后读到的字幕包 PTS）。空档里它会自然跑得
//                 比播放头远很多（哪怕几分钟），那是字幕流自己的时间分布，不是漂移：
//                 cursor > sec+ahead 就停手等播放头追上来，禁止因为"读远了"往回 reseek。
//                 （旧写法用 cursor > sec+farAhead 触发重定位：空档里每帧都会把 demuxer
//                  拽回 sec-3 重读同一段，既烧 I/O 又把队列/解码器反复清空。）
void Player::PumpSubs(double sec, bool force) {
    const int sel = m_subSel.load();
    if (!m_open.load() || sel < 0 || sel >= (int)m_subStreams.size()) return;
    std::lock_guard<std::mutex> rl(m_subReadMtx);
    if (!m_sfmt || !m_sctx) return;
    const int idx = m_subStreams[(size_t)sel].streamIndex;
    if (idx < 0 || idx >= (int)m_sfmt->nb_streams) return;

    // 字幕时间全部是媒体时间，不随倍速缩放；速度只决定播放头走多快。
    // 倍速越高，一帧跨过的媒体时间越长，预读窗口 / 跳变判定窗口同步放大（封顶 8 秒）。
    const double sp = m_speed.load() > 0.1 ? m_speed.load() : 1.0;
    const double ahead = std::min(8.0, std::max(2.5, 0.25 * sp));
    const double span = std::min(8.0, std::max(4.0, 0.25 * sp));

    const bool jumped = (m_subPos > -1e17) &&
                        (sec < m_subPos - 0.5 || sec > m_subPos + span);
    if (force || jumped) SubReseek(sec);
    m_subPos = sec;

    if (m_subCursor > sec + ahead) return;                // 已经读到前头（可能是空档后的下一句），等播放头追上来

    const double t0 = NowSeconds();
    AVPacket* pkt = av_packet_alloc();
    if (!pkt) return;
    for (;;) {
        // 两个刹车：拿到 sec+ahead 之外的字幕包就停（正常一帧内停），
        // 或者单帧最多花 12ms（极端情况下不把 UI 线程拖住）。
        if (av_read_frame(m_sfmt, pkt) < 0) break;
        if (pkt->stream_index == idx) {
            const double p = pkt->pts != AV_NOPTS_VALUE
                                 ? PtsToSec(m_sfmt->streams[idx], pkt->pts) : m_subCursor;
            if (p >= sec - 3.0) DecodeSubPacket(pkt);
            m_subCursor = p;
            av_packet_unref(pkt);
            if (p > sec + ahead) break;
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
    PumpSubs(sec, true);   // force → SubReseek：清队列 + flush 解码器 + m_seekGen++（渲染线程 FlushEvents）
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

bool Player::Open(const std::wstring& path, Gfx* gfx, double start) {
    Close();
    m_path = path;
    m_gfx = gfx;
    if (!m_gfx || !m_gfx->Dev()) return false;
    if (!m_mpv.Inited()) {
        if (!m_mpv.Init(m_gfx, m_gfx->Hwnd(), WM_APP_MPV_FRAME)) return false;
    }

    // 字幕探测挪到后台（原来在本线程跑 avformat_open_input + find_stream_info，
    // 大 mkv / 慢盘能钉住 UI 一到两秒：不重绘 + 系统沙漏）。开片当场只清空轨道列表，
    // 探完由 SubStreamsReady() 通知 App，自动补挂第一条内嵌轨。
    StartSubProbe(path);

    if (!m_mpv.Open(path, start)) { Close(); return false; }

    // 【不许把「宽高还没到」当成「打不开」】
    // loadfile 是异步的，而大 mkv 开容器 + 建解码器要一两秒。以前在这里 Sleep 轮询宽高、
    // 等不到就 Close 报失败 —— 1080p HEVC 的 mkv 正好卡在这条线上，于是"打不开"。
    // 现在：命令发出去就算开成功，宽高由事件线程补，RefreshMeta 负责收尾（算仓预算）。
    m_vW = m_mpv.Width();
    m_vH = m_mpv.Height();
    m_duration = m_mpv.Duration();
    m_fps = m_mpv.Fps();
    m_metaDirty = true;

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
    m_subPos = -1e18;
    m_subSel = -1;
    m_mpv.SetSpeed(1.0);
    m_mpv.SetPaused(false);
    m_mpv.SetLoop(m_loop.load());   // 换片后 loop-file 要重新套：否则第二部片开始就不再循环
    // 播放头：新片一进来就停在它的起点（续播点或 0），而且**走不了**——因为还没看见画面。
    // 这不是谁去清零：m_lastFrameAt 还是上一片的（甚至 0），"距上一帧"远超三帧，
    // Clock() 自然返回基准不动。第一帧真上屏时 OnFrameShown 才把它带起来。
    SetClock(start);
    m_open = true;
    return true;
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
    StopSubProbe();      // 探测线程先收：它随时可能在写 m_subStreams

    {
        std::lock_guard<std::mutex> rl(m_subReadMtx);
        CloseSubCodecLocked();
        m_subStreams.clear();
        if (m_sfmt) avformat_close_input(&m_sfmt);
    }
    m_subReady = true;
    m_mpv.Close();

    m_vW = m_vH = 0;
    m_duration = 0.0;
    m_fps = 0.0;
    m_preview = false;
    m_waitMpv = -1.0;
    m_scrubbing = false;
    m_subCursor = -1e18;
    m_subPos = -1e18;
    // 播放头归零：没有片就没有位置。m_lastFrameAt 也一起作废（"从没见过画面"），
    // 所以之后的 Clock() 一律返回 0，直到下一部片真的画出第一帧。
    SetClock(0.0);
    m_lastFrameAt = 0.0;
}

// ── 播放头 / 时钟 ────────────────────────────────────────────────────────
// 【播放头有双眼】它只认一样东西：**真上屏的那一帧**。
//
//   - 每上一帧 → OnFrameShown(pts)：基准挪到这一帧、记下"刚刚看见画面"的时刻；
//   - 播放中、且上一帧就在眼前 → 按"基准 + 真实经过时间"往前外推两帧之间的空隙；
//   - 只要超过约三帧没有新画面 → **停在最后看见的那一格**。谁逼都不走。
//     画面卡住（缓冲/解码慢/拖动没落地/换片没到）时，进度条跟着停，不再自己往前跑。
//
// 于是"播放/暂停"只剩意图，真正走不走由画面决定；换片、起播、seek 落地、
// 循环回绕全都不需要任何标志位去"归零"或"起步"——没有画面，它本来就走不了。
double Player::ClockLocked() const {
    if (m_paused.load() || m_scrubbing.load()) return m_clockPts;   // 意图就是停
    const double now = NowSeconds();
    const double fps = m_fps.load() > 1.0 ? m_fps.load() : 25.0;
    const double frameDur = 1.0 / fps;
    const double idle = now - m_lastFrameAt;      // 距上一次真看见画面多久
    // 三帧的空隙就是正常播放的间隔；超过它 = 画面没在动，播放头不许自己走。
    // 下限 1 秒：低帧率的片（幻灯片、1fps 监控）不能被误判成"卡住"。
    if (idle > (std::max)(1.0, frameDur * 3.0)) return m_clockPts;
    const double r = m_speed.load() > 0.01 ? m_speed.load() : 1.0;
    return m_clockPts + (now - m_clockAt) * r;
}

double Player::Clock() const {
    if (!m_open.load() && m_vW == 0) return 0.0;
    std::lock_guard<std::mutex> lk(m_clockMtx);
    return ClockLocked();
}

// 一帧真上屏了。pts 是这一帧的时间（mpv 的 time-pos 就是"当前显示帧"的时间）。
// pts <= 0 说明 mpv 还没报位置（刚 loadfile / 刚 Close 过）：只把"看见画面"的时刻刷新，
// 基准不动——续播 300 秒时不能因为一个 0 就把播放头拽回片头。
void Player::OnFrameShown(double pts) {
    const double now = NowSeconds();
    std::lock_guard<std::mutex> lk(m_clockMtx);
    if (pts > 0.0) m_clockPts = pts;
    m_clockAt = now;
    m_lastFrameAt = now;
}

void Player::SetClock(double sec) {
    std::lock_guard<std::mutex> lk(m_clockMtx);
    m_clockPts = sec < 0.0 ? 0.0 : sec;
    m_clockAt = NowSeconds();
    // m_lastFrameAt 故意不动：新位置那一帧还没上屏，播放头就该停在这里等着
}

void Player::SetPaused(bool v) {
    // 先固化当前播放头位置：暂停时停在当前帧；恢复播放时从这一格起步。
    const double cur = Clock();
    m_preview = false;      // 恢复播放：位置归 mpv
    m_waitMpv = -1.0;
    m_scrubWant = -1.0;
    SetClock(cur);
    if (!v) {
        // 恢复播放后，在 mpv 真画出新帧之前禁止外推：否则会拿暂停/拖动那段时间
        // 把播放头先甩到前面，等第一帧到达再跳回起点（帧级缩放下尤其刺眼）。
        std::lock_guard<std::mutex> lk(m_clockMtx);
        m_lastFrameAt = -1e9;   // 等 OnFrameShown 重新点亮"看见画面"
    }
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
    SetClock(sec);          // 播放头当场落到目标：进度条立刻响应，不等 mpv 落地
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
    if (s < 0.1) s = 0.1;
    if (s > 100.0) s = 100.0;   // mpv speed 属性上限 100.0，UI 层同步夹紧避免显示假值
    SetClock(Clock());   // 换速率前先把当前位置固化：否则基准还是旧的，位置会跳一下
    m_speed = s;
    m_mpv.SetSpeed(s);
}

void Player::SetMuted(bool v) { m_mpv.SetMuted(v); }
void Player::SetVolume(double v) {
    if (v < 0.0) v = 0.0;
    if (v > 100.0) v = 100.0;
    m_mpv.SetVolume(v);
}

void Player::SetAudio(bool on) {
    m_mpv.SetAudio(on);
}

void Player::RefreshAudioTracks() {
    m_mpv.RefreshAudioTracks();
}

std::vector<MpvAudioTrack> Player::AudioTracks() const {
    return m_mpv.AudioTracks();
}

void Player::RefreshAudioDevices() {
    std::vector<MpvAudioDevice> devs = m_mpv.AudioDevices();
    std::string cur = m_mpv.AudioDevice();
    std::lock_guard<std::mutex> lk(m_audioDevMtx);
    m_audioDevices = std::move(devs);
    m_audioDevice = std::move(cur);
}

std::vector<MpvAudioDevice> Player::AudioDevices() const {
    std::lock_guard<std::mutex> lk(m_audioDevMtx);
    return m_audioDevices;
}

std::string Player::AudioDevice() const {
    std::lock_guard<std::mutex> lk(m_audioDevMtx);
    return m_audioDevice;
}

void Player::SetAudioDevice(const std::string& name) {
    m_mpv.SetAudioDevice(name);
    std::lock_guard<std::mutex> lk(m_audioDevMtx);
    m_audioDevice = name.empty() ? "auto" : name;
}

void Player::SetLoop(bool v) {
    m_loop = v;
    m_mpv.SetLoop(v);
}

bool Player::AtEnd() const { return !m_preview.load() && m_mpv.Eof(); }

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
    SetClock(sec);       // 拖到哪儿播放头就在哪儿；拖动中 m_scrubbing 让它一律不外推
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
    // 播放头按 round(pos*fps)/fps 钉帧格；mpv 的 exact seek 判据是
    // `img->pts >= hrseek_pts - 0.005`（video.c::video_output_image），即选「pts >= 目标-5ms」的第一帧。
    // 直接把帧边界 want 发过去，目标早于边界 5ms 以内的帧会被跳过 → 落到下一帧（鼠标一动播放头多进一帧）。
    // 因此把目标定在「本帧格下边界 + 5ms」：减去 mpv 的 5ms 容差后，门槛正好是 round 的帧格下边界
    // (N-0.5)/fps —— 第一帧落在该格里的画面被选中，上一格最后一帧不会越过门槛。
    double target = want - 0.5 / fps + 0.005;
    if (target < 0.0) target = 0.0;
    m_mpv.SeekExact(target);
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
    SetClock(sec);                     // 松手：播放头停在松手那一格
    // 直接调 mpv，不走 SetPaused：SetPaused 会清掉 m_scrubWant/m_waitMpv，
    // 松手这一记 seek 就丢了（进度条跳回旧位置、画面也不去目标）。
    if (!m_scrubWasPaused) m_mpv.SetPaused(false);
    m_paused = m_scrubWasPaused;
    // 松手后不"起步"：播放头等在松手那一格，等 mpv 把那一帧真画出来，它才继续走。
    RefillSubtitles(sec);
}

// ── 画面 ─────────────────────────────────────────────────────────────────
bool Player::RenderMpv() {
    if (m_vW <= 0 || m_vH <= 0) return false;
    if (!m_mpv.SetTarget(m_vW, m_vH)) return false;

    // 拖动中：上一记精确 seek 回来了，就立刻补发光标的最新位置（合并所有中间态）。
    PumpScrubSeek();

    const bool drew = m_mpv.Render();
    // 这一帧真上屏了 → 播放头挪到它的时间上（这就是它唯一的信息来源）。
    // 没有 drew 的那一轮，播放头什么都不会发生：它看不见画面，就走不了。
    //
    // 【时间只读事件线程推上来的观察值（Mpv::TimePos），渲染线程一次同步 mpv API 都不调：
    //  render.h 写明开了 ADVANCED_CONTROL 后渲染线程调 mpv_get_property 会把 core 永久死锁。
    //  mpv 在每个视频帧入队时发 TICK 推 time-pos（video.c），EventProc 写 m_tp + m_tpSeq。】
    //  - drew：画面真上屏 → 记"看见画面"；
    //  - seq 变了（通知可能比画面晚一两毫秒到）：不靠下一帧，这一轮就补上准确的那一格。
    // 拖动/精确 seek 在途（Scrubbing / m_preview）时不吃 mpv 的中间值：播放头锁在目标格。
    if (!Scrubbing() && !m_preview.load()) {
        const uint64_t seq = m_mpv.TimePosSeq();
        if (seq != m_tpSeen) {
            m_tpSeen = seq;
            const double t = m_mpv.TimePos();
            if (t > 0.0) OnFrameShown(t);
            else if (drew) OnFrameShown(0.0);   // 新片第一格 time-pos 还是 0：只刷新"看见画面"的时刻
        } else if (drew) {
            OnFrameShown(m_mpv.TimePos());      // 时间没变（同一格/暂停重画）：只续 m_lastFrameAt
        }
    }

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

// 画面全归 mpv。这个入口只剩一件事：每帧让字幕跟播放头走。
// （旧版帧仓/跳位器已拆：SetCurrent 从未被调用，留下它只会让悬停进度条在 UI 线程重开
//  第二套 FFmpeg 容器+解码器并在换片时 join，制造 0.4~2.5s 的卡顿。）
bool Player::PollFrame(VidFrameInfo& out) {
    (void)out;
    if (!m_open.load() || m_vW <= 0) return false;
    PumpSubs(Clock());
    return false;
}
