#pragma once
// libmpv 引擎：解封装、解码（d3d11va）、时钟、格式兼容全交给 mpv。
// 画面经 MPV_RENDER_API_TYPE_D3D11 渲染到我们自己的 D3D11 纹理（B8G8R8A8），
// 再由 Render2D 贴到 backbuffer —— HUD、时间轴、字幕仍是我们自绘，mpv 不画 OSD/字幕。
#include "Common.h"

struct mpv_handle;
struct mpv_render_context;

class Gfx;

// mpv audio-device-list 的一项：name 是写回 audio-device 的标识（如 auto / wasapi/{...}），
// description 给用户看的设备名（系统本地化名称）。
struct MpvAudioDevice {
    std::string name;
    std::string description;
};

// mpv track-list 里的音频轨一项（字段对应 mpv select.lua 的 format_track）。
struct MpvAudioTrack {
    int id = 0;
    std::string title, lang, codec, profile;
    int channels = 0;
    int samplerate = 0;
    bool selected = false;
    bool external = false;
};

class Mpv {
public:
    ~Mpv();

    // hwnd：mpv 有新帧时向它 PostMessage(msg, 0, 0)，UI 线程据此立刻重绘。
    bool Init(Gfx* gfx, HWND hwnd, UINT msg);
    bool Inited() const { return m_mpv != nullptr && m_ctx != nullptr; }
    void Shutdown();

    // 目标纹理尺寸（= 画面在窗口里占的矩形，已含缩放）。变化时才重建纹理。
    bool SetTarget(int w, int h);
    ID3D11ShaderResourceView* Srv() const { return m_srv.Get(); }
    // mpv 画进去的那张目标纹理本体（截图直接从它拷，不再问 mpv 要图）
    ID3D11Texture2D* Tex() const { return m_tex.Get(); }
    int TargetW() const { return m_tw; }
    int TargetH() const { return m_th; }
    // 把目标纹理拷成一张自己的静态快照。目标纹理是 mpv 每帧现写的活纹理，
    // 拿它当"冻帧"没有意义（内容会继续变），要垫底就必须拷一份。
    bool Snapshot();
    ID3D11ShaderResourceView* SnapSrv() const { return m_snapSrv.Get(); }
    void SnapSize(int& w, int& h) const { w = m_sw; h = m_sh; }

    // 有新帧就渲染进目标纹理并返回 true（调用方决定是否 present）。
    // advanced control：render 不阻塞、不画也不等；present 之后必须调 ReportSwap。
    bool Render();
    void ReportSwap();

    // start > 0：作为 loadfile 的 per-file 选项（`start=<秒>`）交给 mpv，它从那个位置开始解码/出帧。
    // 这样续播**第一帧就是续播画面**，不存在"先出 0 秒那一帧、再跳过去"。
    // 依据：mpv 源码 command.c:6584-6588 把 loadfile 第 4 个参数按 key/value 记进 playlist entry，
    // loadfile.c:1897 load_per_file_options 再当命令行选项套上；`start` 在 options.c:1176
    // 的 watch_later_options 名单里，属于 per-file 选项。设失败也只是被忽略（返回码不检查），不会打不开。
    bool Open(const std::wstring& path, double start = 0.0);
    void Close();
    bool Opened() const { return m_loaded.load(); }

    double Duration() const;          // 秒；未就绪 0
    double TimePos() const { return m_tp.load(); }   // 只读事件线程推上来的观察值：渲染线程绝不调同步 mpv API
    uint64_t TimePosSeq() const { return m_tpSeq.load(); }   // time-pos 通知序号：每来一次观察值 +1
    double Fps() const { return m_fps.load(); }
    int    Width() const { return m_vw.load(); }
    int    Height() const { return m_vh.load(); }
    bool   Paused() const;
    bool   Eof() const { return m_eof.load(); }

    void SetPaused(bool v);
    void TogglePause();
    // exact=true：hr-seek（从关键帧解到目标，精确到该格）；false：只到关键帧（快）
    void Seek(double sec, bool exact);
    // 拖动也用**精确** seek：异步发、由调用方做「单飞」（一次只让一记在途）。
    // 只落到关键帧的近似帧会让画面和光标指的那一格差几十帧 —— 那就是"被欺骗"。
    void SeekExact(double sec);
    // 还有 seek 在途吗（命令没回 + core 的 seeking 为真）。
    // 带防卡死：命令回复万一丢了（Close 途中、core 被打断），1.5 秒后强行放行，
    // 否则拖动会永久停发 seek —— 画面就彻底不动了。
    bool SeekBusy() const;
    void SetSpeed(double s);
    void SetLoop(bool v);
    void SetMuted(bool v);
    void SetVolume(double v);         // mpv volume，0~100
    void SetAudio(bool on);           // aid=auto / no
    // 音频轨：缓存 track-list 里的音频项，事件线程在 file-loaded 时刷新（UI 线程可显式再刷）。
    void RefreshAudioTracks();
    std::vector<MpvAudioTrack> AudioTracks() const;
    int AudioTrackCount() const { return m_audioTrackCount.load(); }
    int AudioTrackSel() const { return m_audioTrackSel.load(); }   // 音频轨列表内下标；-1 = 未选/关闭
    void SetAudioTrack(int id);       // id < 0 = aid=no；否则写 aid=<id>
    // 音频输出设备：UI 线程同步读属性（渲染线程不许调，缓存由 Player 管）。
    std::vector<MpvAudioDevice> AudioDevices() const;
    std::string AudioDevice() const;  // 当前 audio-device 值（默认 "auto"）
    void SetAudioDevice(const std::string& name);


    const std::string Error() const {
        std::lock_guard<std::mutex> lk(m_errMtx);
        return m_err;
    }
    bool HasError() const {
        std::lock_guard<std::mutex> lk(m_errMtx);
        return !m_err.empty();
    }
    void ClearError() {
        std::lock_guard<std::mutex> lk(m_errMtx);
        m_err.clear();
    }

private:
    void EventProc();
    bool Cmd(std::initializer_list<const char*> args);
    bool GetDouble(const char* name, double& v) const;
    bool CreateRenderContext();
    void DestroyTarget();
    void Err(const char* s) {
        std::lock_guard<std::mutex> lk(m_errMtx);
        m_err = s ? s : "";
    }

    mpv_handle* m_mpv = nullptr;
    mpv_render_context* m_ctx = nullptr;
    Gfx* m_gfx = nullptr;
    HWND m_hwnd = nullptr;
    UINT m_msg = 0;
    mutable std::mutex m_audioTrackMtx;
    std::vector<MpvAudioTrack> m_audioTracks;
    std::atomic<int> m_audioTrackCount{ 0 };
    std::atomic<int> m_audioTrackSel{ -1 };

    ComPtr<ID3D11Texture2D> m_tex;
    ComPtr<ID3D11ShaderResourceView> m_srv;
    int m_tw = 0, m_th = 0;
    // 静态快照（换片、进预览时拷一次）：只做垫底，不参与正常播放
    ComPtr<ID3D11Texture2D> m_snapTex;
    ComPtr<ID3D11ShaderResourceView> m_snapSrv;
    int m_sw = 0, m_sh = 0;

    std::thread m_ev;
    std::atomic<bool> m_quit{ false };
    std::atomic<bool> m_loaded{ false };
    std::atomic<bool> m_eof{ false };
    std::atomic<double> m_fps{ 0.0 };
    std::atomic<int> m_vw{ 0 }, m_vh{ 0 };
    std::atomic<double> m_dur{ 0.0 };
    // time-pos / pause 由事件线程观察着写，谁也不许在渲染线程里同步问 mpv：
    // render.h 的 Threading 一节写得死：开了 ADVANCED_CONTROL 后渲染线程只能调
    // mpv_render_* / 标明 render-safe 的函数；在里面调 mpv_get_property（同步、等 core 锁）
    // 会把 mpv core 线程永久冻死，连带持 media 锁的渲染线程一起卡住（UI 下一次换片/点箭头
    // 抢 media 锁 → "未响应"）。所以 TimePos() 只读原子 m_tp，由事件线程写。
    mutable std::atomic<double> m_tp{ 0.0 };
    std::atomic<uint64_t> m_tpSeq{ 0 };   // time-pos 每变一次 +1，渲染线程据此判断"新的一格到了"
    std::atomic<bool> m_pause{ false };
    // seek 门控：命令回复计数 + core 的 seeking 属性。两个都给，才是可靠的"在途"判据。
    std::atomic<int> m_pendingSeek{ 0 };
    std::atomic<bool> m_seeking{ false };
    std::atomic<double> m_seekSentAt{ 0.0 };   // 最近一次发 seek 的时刻（秒，单调）
    std::string m_err;            // 错误文本：事件线程写、UI 线程读，统一走 m_errMtx
    mutable std::mutex m_errMtx;
    bool m_pendingSwap = false;
};
