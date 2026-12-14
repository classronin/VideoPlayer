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
    bool Open(const std::wstring& path, Gfx* gfx, Audio* audio);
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

    double Clock() const;                  // 预览中给预览位置，否则给 mpv 的 time-pos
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
    const std::vector<SubStreamInfo>& SubStreams() const { return m_subStreams; }
    int  SubSel() const { return m_subSel.load(); }
    std::string SubHeader();
    void SetSubStream(int i);
    bool PollSubtitle(SubChunk& out);
    uint64_t SeekGen() const { return m_seekGen.load(); }
    void RefillSubtitles(double sec);
    bool SubRefilling() const { return m_subRefill.load() != 0 || m_subQn.load() > 0; }

private:
    void EnumSubStreams();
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
    std::mutex m_subReadMtx;                   // m_sfmt + m_sctx 的读取权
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