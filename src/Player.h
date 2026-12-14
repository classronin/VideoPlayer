#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>

#include "Common.h"
#include "Gfx.h"
#include "Mpv.h"
#include "Store.h"

extern "C" {
#include "libavformat/avformat.h"
#include "libavcodec/avcodec.h"
#include "libavutil/imgutils.h"
#include "libavutil/opt.h"
#include "libavutil/hwcontext.h"
#include "libavutil/hwcontext_d3d11va.h"
}

class Audio;

struct VidFrameInfo {
    ID3D11Texture2D* tex = nullptr;
    UINT slice = 0;
    DXGI_FORMAT fmt = DXGI_FORMAT_NV12;
    int w = 0, h = 0;
    double pts = 0;
};

// 播放引擎换成了 libmpv（解封装/解码/时钟/跳转/格式），这里只留下三件属于我们的东西：
//   1) 帧仓 + 跳位读取器：点哪/悬停哪立刻出一格，mpv 没有等价物，它是手感唯一的来源；
//   2) 内嵌字幕：独立一套 demux 只读字幕包（不再和画面抢同一个上下文），喂给 libass；
//   3) 门面：App 还是照原样调这一组方法，内部怎么实现换了。
class Player {
public:
    ~Player();

    // 启动就把 mpv 建起来：一是让「引擎起不来」在开片之前就暴露，二是 ini 里的
    // 静音/循环这类状态从第一秒就能套到一个活着的 handle 上（懒加载时代这些调用都成了空转）。
    bool PreInit(Gfx* gfx);
    // start：续播位置（秒，0 = 从头）。交给 mpv 的 loadfile 作为 per-file 选项，
    // 不是"开完再 seek"——后者第一帧必然是 0 秒那一格，用户会看见一次跳。
    bool Open(const std::wstring& path, Gfx* gfx, Audio* audio, double start = 0.0);
    void Close();
    void SetCacheMB(int mb);
    void SetCachePx(int px);

    bool Opened() const { return m_open.load(); }
    bool HasVideo() const { return m_vW > 0; }
    bool HasAudio() const { return m_hasAudio.load(); }
    double Duration() const { return m_duration; }
    double Fps() const { return m_fps.load(); }
    int Width() const { return m_vW; }
    int Height() const { return m_vH; }

    // 播放头（playhead）：位置的**唯一权威**。它有双眼——只认"真上屏的那一帧"。
    //
    //   每上一帧 → OnFrameShown(pts)：基准挪到这一帧 + 刷新"刚看见画面"的时刻；
    //   播放中且上一帧就在眼前 → 按"基准 + 真实经过时间"补两帧之间的空隙；
    //   超过约三帧没有新画面 → 停在最后看见的那一格，谁逼都不走。
    //
    // 【为什么不是直接回读 mpv 的 time-pos】旧版每帧问 mpv：换片那一刻它报旧片的数，
    // 或者报 0 之前有一段空档，进度条就跟着说假话；拖动时又要靠 m_previewPts 截在前面。
    // 三个来源挤在一个返回值里，谁也没错，合起来一定错。
    // 现在只有一个来源：画面。播放/暂停只表达意图，真正走不走由画面决定 ——
    // 换片、起播、seek 落地、循环回绕都不需要任何标志去"归零"或"起步"。
    double Clock() const;
    void Scrub(double sec);                // 拖动预览：只动跳位器与仓，不碰 mpv
    void EndScrub(double sec);             // 松手：mpv 精确跳一次，落地后画面交回 mpv
    bool PreviewJump(double sec);
    void PreviewPrefetch(double sec);
    void PumpScrubSeek();                  // 拖动中把 mpv 的精确 seek「单飞」地推到光标处
    bool Scrubbing() const { return m_scrubbing.load(); }
    // 拖动中（最近 150ms 内有移动）：只有这种时候才允许拿 mpv 的近似画面顶替精确格
    bool ScrubMoving() const;
    double Speed() const { return m_speed.load(); }
    bool   Paused() const { return m_paused.load(); }
    bool   Eof() const { return m_mpv.Eof(); }
    bool   AtEnd() const;

    void SetPaused(bool v);
    void TogglePause();
    void Seek(double sec);
    void SeekRelative(double d);
    void SetSpeed(double s);
    void SetMuted(bool v);
    // 循环：交给 mpv 的 loop-file（无缝，不用我们每圈重新 seek）。开关状态存在 Player 里，
    // 换片时 Open 会重新套一遍——否则换第二个文件循环就丢了。
    void SetLoop(bool v);
    bool Loop() const { return m_loop.load(); }

    // 画面来源：预览帧（仓）还是 mpv 纹理。两者互斥，同一时刻只有一个说了算。
    bool MpvPicture() const { return m_vW > 0 && !m_preview.load(); }
    // 开片失败的原因（mpv 原话，UTF-8）。空串表示没记到错。
    // 弹窗里带上它，省得「打不开」三个字让人瞎猜。
    std::string LastError() const { return m_mpv.Error(); }
    // 有新帧就渲染进 mpv 目标纹理（原生视频尺寸）。返回是否真的画了新帧。
    bool RenderMpv();
    ID3D11ShaderResourceView* MpvSrv() { return m_mpv.Srv(); }
    // 截图用：mpv 目标纹理本体 + 它的原生尺寸（mpv 这条路上画面就搁在那儿）
    ID3D11Texture2D* MpvTex() { return m_mpv.Tex(); }
    void MpvTexSize(int& w, int& h) const { w = m_mpv.TargetW(); h = m_mpv.TargetH(); }
    bool InPreview() const { return m_preview.load(); }
    // 静态快照：换片/进预览时垫底用（mpv 目标纹理是活纹理，不能直接当冻帧）
    ID3D11ShaderResourceView* MpvSnapSrv() { return m_mpv.SnapSrv(); }
    void MpvSnapSize(int& w, int& h) { m_mpv.SnapSize(w, h); }
    void SnapshotMpv() { m_mpv.Snapshot(); }
    // 时长/帧率是异步到的（loadfile 现在不等它们）：渲染线程每帧问一次，到齐就停。
    void RefreshMeta();
    // 宽高晚到时补算帧仓预算（RefreshMeta 内部调）
    void SetupCache();
    // 这一格真进交换链之后再告诉 mpv「换过了」，它靠这个算下一帧什么时候该来。
    // 放在 render 之后立刻报也行，但那样它会提前算节奏；跟着 Present 走才准。
    void ReportSwap() { m_mpv.ReportSwap(); }

    // 渲染线程：取预览帧（只认目标那一格）。没有可显示的就返回 false，画面停在上一张。
    bool PollFrame(VidFrameInfo& out);
    bool CurrentTexture(VidFrameInfo& out) const;

    const std::wstring& Path() const { return m_path; }

    // ── 内嵌字幕轨 ─────────────────────────────────────────────────────────
    struct SubStreamInfo {
        int streamIndex = -1;
        std::string lang, title;
        bool assScript = false;
    };
    struct SubChunk {
        long long startMs = 0, durMs = 0;
        std::string line;
    };
    // 内嵌字幕轨在**后台**探测（见 SubProbeProc）：Open 不再等 avformat 探完才返回。
    // SubStreamsReady() 是给 App 的信号：false = 还在探，true = 探完了（不论有没有轨）。
    // SubStreams() 返回拷贝——后台线程随时可能写它。
    bool SubStreamsReady() const { return m_subReady.load(); }
    std::vector<SubStreamInfo> SubStreams() const;
    int  SubSel() const { return m_subSel.load(); }
    std::string SubHeader();
    void SetSubStream(int i);
    bool PollSubtitle(SubChunk& out);
    uint64_t SeekGen() const { return m_seekGen.load(); }
    void RefillSubtitles(double sec);
    bool SubRefilling() const { return m_subRefill.load() != 0 || m_subQn.load() > 0; }

private:
    void EnumSubStreams();
    // ── 字幕探测线程：把 Open 里的 avformat_open_input + find_stream_info 挪出 UI 线程 ──
    // 换片那一刻这两个函数在慢盘/大 mkv 上要吃一两秒，UI 线程被钉住 = 画面不刷新 + 系统沙漏。
    void StartSubProbe(const std::wstring& path);
    void StopSubProbe();                       // 只作废在跑的探测，不 join（UI 线程不等它）
    void SubProbeProc();                       // 常驻线程：等请求 → 探测
    void DoSubProbe(const std::wstring& path, uint64_t gen);
    static int ProbeInterrupt(void* o);
    // 带 Locked 的两个：调用方必须已经持有 m_subReadMtx（它是非递归锁，不能再自己拿一遍）
    bool OpenSubCodecLocked(int i);
    void CloseSubCodecLocked();
    bool OpenSubCodec(int i);
    void CloseSubCodec();
    void DecodeSubPacket(AVPacket* pkt);
    void PumpSubs(double sec, bool force = false);   // 顺序往前读，读到 sec+2.5s 收手（每帧一小段）
    void SubReseek(double sec);         // 摆到 sec-12s（字幕是事件，得补上跨关键帧的那句）
    bool MakeHwDevice();
    bool PutScaledFrame(AVFrame* f, double pts);

    // ── 播放头 ─────────────────────────────────────────────────────────────
    double ClockLocked() const;        // 调用方必须已持 m_clockMtx
    void   SetClock(double sec);       // 把基准挪到 sec（同时作废"看见画面"的时刻：等新帧）
    void   OnFrameShown(double pts);   // 一帧真上屏：播放头挪过去，并刷新"看见画面"的时刻
    void SetCurrent(const GpuFrame* f, double pts);
    void DropCurrent();
    void CacheSize(int sw, int sh, int& tw, int& th) const;
    double PtsToSec(AVStream* st, int64_t pts) const;

    // ── 跳位读取器（第二套 demux + 解码器，独立线程）──
    bool JumperOpen();
    void JumperClose();
    void JumperProc();

    static constexpr double kBehindSec = 1.0;
    static constexpr double kAheadFrames = 8.0;

    Mpv m_mpv;
    std::wstring m_path;
    Gfx* m_gfx = nullptr;
    Audio* m_audio = nullptr;
    std::atomic<bool> m_open{ false };
    std::atomic<bool> m_metaDirty{ false };   // 时长/帧率还没到齐（异步 loadfile 的尾巴）
    std::atomic<bool> m_hasAudio{ false };

    // 跳位器/解码共用的 D3D11 设备
    AVBufferRef* m_hwDev = nullptr;

    // 字幕专用解封装（自己一套，和画面/跳位器互不相干）
    AVFormatContext* m_sfmt = nullptr;
    std::vector<SubStreamInfo> m_subStreams;
    std::atomic<int> m_subSel{ -1 };
    AVCodecContext* m_sctx = nullptr;          // 只由 m_subReadMtx 持有者使用
    std::mutex m_subMtx;                       // 队列/头/计数
    mutable std::mutex m_subReadMtx;           // m_sfmt + m_sctx + m_subStreams 的读取权
    // 字幕探测：常驻线程 + 请求代号。换片只推进代号（在跑的任务立刻判废），
    // UI 线程绝不 join —— 上一版每次 Start 都 join 上一个，频繁开关就卡成沙漏。
    std::thread m_probeThread;
    std::mutex m_probeMtx;
    std::condition_variable m_probeCv;
    std::wstring m_probePath;
    uint64_t m_probeReqGen = 0;                 // 已发出的请求代号（m_probeMtx）
    uint64_t m_probeDoneGen = 0;                // 工作线程处理过的代号（m_probeMtx）
    std::atomic<uint64_t> m_probeGen{ 0 };      // 最新有效代号：中断回调据此作废旧任务
    std::atomic<uint64_t> m_probeCurGen{ 0 };   // 正在跑的代号
    bool m_probeQuit = false;                   // m_probeMtx
    std::atomic<bool> m_subReady{ true };       // 探测完成（含"探完发现没字幕轨"）
    std::deque<SubChunk> m_subQ;
    std::atomic<int> m_subQn{ 0 };
    std::atomic<int> m_subRefill{ 0 };
    std::atomic<uint64_t> m_seekGen{ 0 };
    double m_subCursor = -1e18;                // 顺序读取游标（秒）
    int m_subIdx = -1;                         // 当前字幕轨在 m_sfmt 里的流索引（seek 用）
    std::string m_subHeader;

    int m_vW = 0, m_vH = 0;
    double m_duration = 0.0;
    std::atomic<double> m_fps{ 0.0 };

    // 预览
    std::atomic<bool> m_preview{ false };
    std::atomic<double> m_previewPts{ 0.0 };
    std::atomic<double> m_scrubbing{ false };
    std::atomic<double> m_waitMpv{ -1.0 };     // 等 mpv 落到的位置（<0 表示没有待办的）
    double m_waitDeadline = 0.0;               // 落地超时：到点就直接把画面交回 mpv，别永远等
    double m_lastScrubSeek = 0.0;              // （关键帧占位 seek 的节流时刻，已弃用）
    double m_lastScrubMove = 0.0;              // 拖动中最后一次移动的时刻（判断"还在动"）
    // 拖动中的目标时刻 + 最近一次已经发给 mpv 的时刻。单飞：在途就不再发，
    // 回来之后再发最新的那个（合并中间所有中间态，只追光标现在的位置）。
    std::atomic<double> m_scrubWant{ -1.0 };
    double m_scrubSent = -1.0;
    bool m_scrubWasPaused = false;
    std::atomic<double> m_speed{ 1.0 };
    std::atomic<bool> m_paused{ false };
    std::atomic<bool> m_loop{ false };

    // 播放头的本体：基准位置 + 设基准的真实时刻 + **上一次真看见画面的时刻**。
    // 播放/暂停只表达意图；真正走不走由 m_lastFrameAt 决定（三帧没有新画面就停住）。
    mutable std::mutex m_clockMtx;
    double m_clockPts = 0.0;      // 基准位置（秒）
    double m_clockAt  = 0.0;      // 设基准那一刻的 NowSeconds()
    double m_lastFrameAt = 0.0;   // 上一帧真上屏的时刻（0 = 从没见过画面）

    // 帧仓
    FrameStore m_store;
    std::mutex m_mtx;
    int m_cacheMB = 256;
    int m_cachePx = 1280;
    int m_capFrames = 24;
    double m_behindSec = 1.0;
    GpuFrame m_current;
    std::mutex m_curMtx;
    std::atomic<double> m_currentPts{ 0.0 };
    std::atomic<bool> m_scaleBroken{ false };   // GPU 缩放进不了仓：退化成「只有 mpv 画面」

    // 跳位读取器
    AVFormatContext* m_jfmt = nullptr;
    AVCodecContext*  m_jctx = nullptr;
    int              m_jIdx = -1;
    std::thread      m_jthread;
    std::atomic<bool>     m_jquit{ false };
    std::atomic<bool>     m_jpending{ false };
    std::atomic<bool>     m_jbusy{ false };
    std::atomic<double>   m_jtarget{ 0.0 };
    std::atomic<double>   m_jlanded{ -1.0 };
    std::atomic<uint64_t> m_jgen{ 0 };
    std::atomic<double>   m_jsoft{ -1.0 };
    std::mutex            m_jmtx;
    std::condition_variable m_jcv;
};