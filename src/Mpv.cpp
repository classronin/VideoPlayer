#include "Mpv.h"
#include "Gfx.h"
#include "Util.h"

extern "C" {
#include "mpv/client.h"
#include "mpv/render.h"
#include "mpv/render_d3d11.h"
}

#include <string.h>

// 异步 seek 的回复标签：用来数"还有几记 seek 在途"（单飞门控）。
static const uint64_t kSeekTag = 0x5EE1ULL;

static std::string U8(const std::wstring& w) {
    if (w.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s((size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), s.data(), n, nullptr, nullptr);
    return s;
}

Mpv::~Mpv() { Shutdown(); }

bool Mpv::Cmd(std::initializer_list<const char*> args) {
    if (!m_mpv) return false;
    std::vector<const char*> v(args);
    v.push_back(nullptr);
    // 异步排队：同步 mpv_command 在 core 正忙（开新片/seek）时会等 core 回话，
    // UI/渲染线程一旦在 media 锁里等它，整个窗口就被拖死（"未响应"）。
    int r = mpv_command_async(m_mpv, 0, v.data());
    if (r < 0) { Err(mpv_error_string(r)); return false; }
    return true;
}

bool Mpv::GetDouble(const char* name, double& v) const {
    if (!m_mpv) return false;
    return mpv_get_property(m_mpv, name, MPV_FORMAT_DOUBLE, &v) >= 0;
}

bool Mpv::Init(Gfx* gfx, HWND hwnd, UINT msg) {
    m_gfx = gfx; m_hwnd = hwnd; m_msg = msg;
    if (!m_gfx || !m_gfx->Dev()) { Err("no d3d device"); return false; }

    m_mpv = mpv_create();
    if (!m_mpv) { Err("mpv_create failed"); return false; }

    // 这里全部按「我们自己的播放器」定：不读用户 mpv.conf、不出 OSD、字幕我们自绘、
    // 音频按策略关掉（进度条只由画面负责）、画面旋转我们自己转。
    mpv_set_option_string(m_mpv, "config", "no");
    mpv_set_option_string(m_mpv, "terminal", "no");
    mpv_set_option_string(m_mpv, "msg-level", "all=no");
    mpv_set_option_string(m_mpv, "input-default-bindings", "no");
    mpv_set_option_string(m_mpv, "input-vo-keyboard", "no");
    mpv_set_option_string(m_mpv, "vo", "libmpv");
    mpv_set_option_string(m_mpv, "hwdec", "auto-safe");
    mpv_set_option_string(m_mpv, "vd-lavc-dr", "yes");
    mpv_set_option_string(m_mpv, "aid", "no");          // SetAudio(true) 时改 auto
    mpv_set_option_string(m_mpv, "sid", "no");          // 字幕由 libass 自绘
    mpv_set_option_string(m_mpv, "osd-level", "0");
    mpv_set_option_string(m_mpv, "keep-open", "yes");   // 播完停住，不卸载（eof-reached 可查）
    mpv_set_option_string(m_mpv, "video-timing-offset", "0");   // 别把 UI 线程堵在 render 里
    // cache=auto（mpv 默认）：本地文件直读，不起缓存线程。之前写死 yes，本地片也要先过一遍
    // 流缓存，起播白白多等一截（用户看到的就是「打开后黑底不到一秒才出画面」）。
    // 网络/流式路径仍由 auto 自己判断，不用我们插手。
    mpv_set_option_string(m_mpv, "cache", "auto");
    mpv_set_option_string(m_mpv, "demuxer-max-bytes", "512MiB");
    mpv_set_option_string(m_mpv, "demuxer-max-back-bytes", "256MiB");
    mpv_set_option_string(m_mpv, "demuxer-readahead-secs", "60");
    mpv_set_option_string(m_mpv, "hr-seek", "yes");
    mpv_set_option_string(m_mpv, "autorotate", "no");   // 旋转是 Gfx::VideoDraw.rotation 的事
    mpv_set_option_string(m_mpv, "screenshot-sw", "no"); // 截图走 GPU，回原生分辨率

    // 着色器编译结果落盘（编译一次，往后直接读 DXBC）。
    // libmpv 的渲染后端默认就是 gpu-next（libplacebo）——vo_libmpv.c 的 render_backends
    // 数组是 gpu_next 在前。而它已经把 pl_cache 接好了：video/out/gpu_next/video.c 的
    // cache_init() + pl_gpu_set_cache()。缺的只是一个目录：默认走 mp_find_user_file，
    // 我们设了 config=no，那条 user path 拿不到，于是 dir 为空、cache_create 直接跳过，
    // pl_gpu_set_cache(gpu, NULL)——整条缓存链沉默地空转，每次启动都把
    // GLSL→SPIR-V→HLSL→DXBC 重走一遍（ms_mpv 那 200 多毫秒的大头）。
    // 这里钉死成 exe 同目录的 shadercache\，不依赖任何环境变量。
    {
        wchar_t exe[MAX_PATH] = {};
        if (GetModuleFileNameW(nullptr, exe, MAX_PATH) > 0) {
            std::wstring cache = DirOf(exe) + L"\\shadercache";
            CreateDirectoryW(cache.c_str(), nullptr);   // 已存在也无所谓
            std::string u8 = WideToUtf8(cache);
            mpv_set_option_string(m_mpv, "gpu-shader-cache-dir", u8.c_str());
        }
    }

    int r = mpv_initialize(m_mpv);
    if (r < 0) { Err(mpv_error_string(r)); return false; }

    if (!CreateRenderContext()) return false;

    // 事件线程负责把位置与暂停态推上来：渲染线程只读 atomic。
    // 之前每帧同步问 time-pos，换片时 core 正忙在 loadfile 上，这一问就把渲染线程（连带
    // 抢媒体锁的 UI 线程）一起挂住——表现就是「按 A/Z 换片卡住」。
    mpv_observe_property(m_mpv, 1, "time-pos", MPV_FORMAT_DOUBLE);
    mpv_observe_property(m_mpv, 2, "pause", MPV_FORMAT_FLAG);   // EOF 等核心侧改的暂停态也要跟上
    // keep-open=yes 时播到结尾**不会**卸文件，也就**不发** MPV_EVENT_END_FILE：
    // 只认 END_FILE 的话 m_eof 永远是 false，"连下播"和"空格重播"全都不会触发。
    mpv_observe_property(m_mpv, 3, "eof-reached", MPV_FORMAT_FLAG);
    // 宽高也观察着：FILE_LOADED 里那一次 get_property 万一拿不到，画面尺寸就永远为 0，
    // 上层会一直以为"还没打开"。属性一有值就能推上来。
    mpv_observe_property(m_mpv, 4, "width", MPV_FORMAT_INT64);
    mpv_observe_property(m_mpv, 5, "height", MPV_FORMAT_INT64);
    // seeking：核心真正在解到目标格的这段时间为真。拖动时靠它做"单飞"，
    // 不然鼠标一动就发一记 seek，命令在 core 里排队，画面永远落在光标后面。
    mpv_observe_property(m_mpv, 6, "seeking", MPV_FORMAT_FLAG);

    m_quit = false;
    m_ev = std::thread([this] { EventProc(); });
    return true;
}

bool Mpv::CreateRenderContext() {
    mpv_d3d11_init_params ip{ m_gfx->Dev() };
    int adv = 1;
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_API_TYPE, (void*)MPV_RENDER_API_TYPE_D3D11 },
        { MPV_RENDER_PARAM_D3D11_INIT_PARAMS, &ip },
        { MPV_RENDER_PARAM_ADVANCED_CONTROL, &adv },
        { MPV_RENDER_PARAM_INVALID, nullptr },
    };
    int r = mpv_render_context_create(&m_ctx, m_mpv, params);
    if (r < 0) { Err(mpv_error_string(r)); m_ctx = nullptr; return false; }

    // 回调在 mpv 的线程上跑：只许 PostMessage，不许碰任何 GPU/窗口状态
    mpv_render_context_set_update_callback(m_ctx,
        [](void* p) {
            auto* self = (Mpv*)p;
            if (self->m_hwnd && self->m_msg) PostMessageW(self->m_hwnd, self->m_msg, 0, 0);
        }, this);
    return true;
}

void Mpv::EventProc() {
    while (!m_quit.load()) {
        mpv_event* e = mpv_wait_event(m_mpv, 0.1);
        if (!e || e->event_id == MPV_EVENT_NONE) continue;
        switch (e->event_id) {
        case MPV_EVENT_FILE_LOADED: {
            double d = 0;
            if (GetDouble("duration", d) && d > 0) m_dur = d;
            double f = 0;
            if (GetDouble("container-fps", f) && f > 0) m_fps = f;
            int64_t w = 0, h = 0;
            if (mpv_get_property(m_mpv, "width", MPV_FORMAT_INT64, &w) >= 0) m_vw = (int)w;
            if (mpv_get_property(m_mpv, "height", MPV_FORMAT_INT64, &h) >= 0) m_vh = (int)h;
            m_eof = false;
            m_tp = 0.0;
            m_tpSeq.fetch_add(1);
            m_loaded = true;
            RefreshAudioTracks();
            break;
        }
        case MPV_EVENT_PROPERTY_CHANGE: {
            auto* pc = (mpv_event_property*)e->data;
            if (!pc || !pc->name) break;
            if (strcmp(pc->name, "time-pos") == 0) {
                // 只有「真的有值」才更新。mpv 在某些时刻会发"这一刻没有位置"，
                // 以前这里 else 就 m_tp = 0.0：**一次不可用就永久归零**，下一次有效通知
                // 如果因为"值没变化"没发，播放头就永远停在 0（画面在走、进度条不走）。
                // 位置这种东西，"不知道"必须保留上一次的已知值，而不是当成 0 秒。
                if (pc->format == MPV_FORMAT_DOUBLE && pc->data) {
                    m_tp = *(double*)pc->data;
                    m_tpSeq.fetch_add(1);
                }
            } else if (strcmp(pc->name, "pause") == 0) {
                if (pc->format == MPV_FORMAT_FLAG && pc->data) m_pause = (*(int*)pc->data) != 0;
            } else if (strcmp(pc->name, "eof-reached") == 0) {
                // 唯一可靠的「播完了」判据（keep-open 下就靠它）。seek 之后核心会推 false。
                if (pc->format == MPV_FORMAT_FLAG && pc->data) m_eof = (*(int*)pc->data) != 0;
            } else if (strcmp(pc->name, "width") == 0) {
                if (pc->format == MPV_FORMAT_INT64 && pc->data) m_vw = (int)(*(int64_t*)pc->data);
            } else if (strcmp(pc->name, "height") == 0) {
                if (pc->format == MPV_FORMAT_INT64 && pc->data) m_vh = (int)(*(int64_t*)pc->data);
            } else if (strcmp(pc->name, "seeking") == 0) {
                m_seeking = (pc->format == MPV_FORMAT_FLAG && pc->data) ? (*(int*)pc->data) != 0 : false;
            }
            break;
        }
        case MPV_EVENT_COMMAND_REPLY: {
            if (e->reply_userdata == kSeekTag) {
                int n = m_pendingSeek.load();
                m_pendingSeek = n > 0 ? n - 1 : 0;
            }
            break;
        }
        case MPV_EVENT_END_FILE: {
            auto* ef = (mpv_event_end_file*)e->data;
            m_eof = ef && ef->reason == MPV_END_FILE_REASON_EOF;
            // 开片失败也走 END_FILE，只是 reason 是 ERROR：记下来，免得 Open 白等满 4 秒
            if (ef && ef->reason == MPV_END_FILE_REASON_ERROR)
                Err(ef->error < 0 ? mpv_error_string(ef->error) : "end-file error");
            break;
        }
        case MPV_EVENT_SHUTDOWN:
            m_quit = true;
            break;
        default:
            break;
        }
    }
}

void Mpv::DestroyTarget() {
    m_srv.Reset();
    m_tex.Reset();
    m_tw = m_th = 0;
}

bool Mpv::SetTarget(int w, int h) {
    if (w < 2) w = 2;
    if (h < 2) h = 2;
    if (m_tw == w && m_th == h && m_srv) return true;
    if (!m_gfx || !m_gfx->Dev()) return false;

    DestroyTarget();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = (UINT)w;
    td.Height = (UINT)h;
    td.MipLevels = 1;
    td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;      // render_d3d11.h 支持且不支持 sRGB
    td.SampleDesc = { 1, 0 };
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(m_gfx->Dev()->CreateTexture2D(&td, nullptr, &m_tex))) {
        Err("CreateTexture2D(video target) failed");
        return false;
    }
    if (FAILED(m_gfx->Dev()->CreateShaderResourceView(m_tex.Get(), nullptr, &m_srv))) {
        Err("CreateShaderResourceView(video target) failed");
        DestroyTarget();
        return false;
    }
    m_tw = w; m_th = h;
    return true;
}

bool Mpv::Render() {
    if (!m_ctx || !m_tex) return false;
    uint64_t flags = mpv_render_context_update(m_ctx);
    if (!(flags & MPV_RENDER_UPDATE_FRAME)) return false;

    mpv_d3d11_fbo fbo{ m_tex.Get() };
    int block = 0;
    mpv_render_param params[] = {
        { MPV_RENDER_PARAM_D3D11_FBO, &fbo },
        { MPV_RENDER_PARAM_BLOCK_FOR_TARGET_TIME, &block },
        { MPV_RENDER_PARAM_INVALID, nullptr },
    };
    {
        // 立即上下文只有一份：解码线程的缩放、UI 线程的呈现都在抢它
        std::lock_guard<std::mutex> lk(m_gfx->GpuLock());
        mpv_render_context_render(m_ctx, params);
    }
    m_pendingSwap = true;
    return true;
}

void Mpv::ReportSwap() {
    if (m_ctx && m_pendingSwap) {
        mpv_render_context_report_swap(m_ctx);
        m_pendingSwap = false;
    }
}

bool Mpv::Snapshot() {
    if (!m_ctx || !m_tex || !m_gfx || !m_gfx->Dev() || m_tw <= 0 || m_th <= 0) return false;
    std::lock_guard<std::mutex> lk(m_gfx->GpuLock());
    if (!m_snapTex || m_sw != m_tw || m_sh != m_th) {
        m_snapSrv.Reset();
        m_snapTex.Reset();
        D3D11_TEXTURE2D_DESC td{};
        td.Width = (UINT)m_tw;
        td.Height = (UINT)m_th;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc = { 1, 0 };
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(m_gfx->Dev()->CreateTexture2D(&td, nullptr, &m_snapTex))) return false;
        if (FAILED(m_gfx->Dev()->CreateShaderResourceView(m_snapTex.Get(), nullptr, &m_snapSrv))) {
            m_snapTex.Reset();
            return false;
        }
        m_sw = m_tw;
        m_sh = m_th;
    }
    m_gfx->Ctx()->CopyResource(m_snapTex.Get(), m_tex.Get());
    return true;
}

bool Mpv::Open(const std::wstring& path, double start) {
    if (!m_mpv) return false;
    m_loaded = false;
    m_eof = false;
    ClearError();
    m_dur = 0.0;
    m_vw = 0; m_vh = 0;
    std::string u8 = U8(path);
    // 异步：同步 loadfile 会一直等到 file-loaded 才返回，等于把 UI 线程钉在开片上。
    // 元数据到达由事件线程记下来，调用方轮询 Width()/Duration() 就行。
    // start（续播）：走 loadfile 的 per-file 选项，见 Mpv.h 的说明。
    char startOpt[64] = "";
    if (start > 0.0) snprintf(startOpt, sizeof(startOpt), "start=%.3f", start);
    const char* cmd[] = { "loadfile", u8.c_str(), "replace", "-1",
                          startOpt[0] ? startOpt : nullptr, nullptr };
    int r = mpv_command_async(m_mpv, 0, cmd);
    if (r < 0) { Err(mpv_error_string(r)); return false; }
    return true;
}

void Mpv::Close() {
    if (!m_mpv) return;
    // 异步发 stop：同步版会等核心把 VO 也退干净，而 VO 的退出要等渲染上下文放手，
    // 我们这时还拿着它 —— 两边互等就卡住。异步只排队，顺序仍由核心保证。
    const char* cmd[] = { "stop", nullptr };
    mpv_command_async(m_mpv, 0, cmd);
    m_loaded = false;
    m_eof = false;
    m_tp = 0.0;
    m_tpSeq.fetch_add(1);
    m_dur = 0.0;
    m_pendingSeek = 0;
    m_seeking = false;
    {
        std::lock_guard<std::mutex> lk(m_audioTrackMtx);
        m_audioTracks.clear();
    }
    m_audioTrackCount = 0;
    m_audioTrackSel = -1;
    DestroyTarget();
}

double Mpv::Duration() const { return m_dur.load(); }

// 只读事件线程推上来的观察值（time-pos 属性观察）。
// 【绝不再同步 mpv_get_property】render.h 的 Threading：渲染线程调非 render-safe 的
// mpv API（mpv_get_property 会去抢 core 的 dispatch 锁）配 ADVANCED_CONTROL 时，
// 官方原话是 "a real deadlock will freeze the mpv core thread forever"。表现就是：
// 暂停后渲染线程画完一帧来问时间 → core 冻死 → 渲染线程持着 media 锁出不来 →
// UI 线程点画面 ▶ 要拿 media 锁做换片 → 直接"未响应"。
// 观察值由 mpv 在每个视频帧入队时发 TICK 推上来（video.c: mp_notify(MPV_EVENT_TICK)），
// 频率与帧同步；EventProc 写 m_tp + m_tpSeq，渲染线程读原子。

bool Mpv::Paused() const { return m_pause.load(); }

// 注意：mpv 的 API 对 NULL handle 是不查的（player/client.c: mpv_set_property 一进门就
// 读 ctx->mpctx->initialized），拿空指针进去就是 0xC0000005。
// 所以我的每个 setter 都必须自己挡：没 Init 之前调用 = 什么也不做。
void Mpv::SetPaused(bool v) {
    m_pause = v;                 // 缓存先落地：暂停态只有我们自己改，不必回头问 core
    if (!m_mpv) return;
    // 异步：绝不为了设一个属性把 UI 线程押在 core 上（换片时 core 正开着新文件）
    const char* val = v ? "yes" : "no";
    mpv_set_property_async(m_mpv, 0, "pause", MPV_FORMAT_STRING, &val);
}
void Mpv::TogglePause() { SetPaused(!Paused()); }

void Mpv::Seek(double sec, bool exact) {
    if (!m_mpv || sec < 0) return;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.3f", sec);
    Cmd({ "seek", buf, exact ? "absolute+exact" : "absolute+keyframes" });
    m_eof = false;
}

// 异步精确 seek：UI 线程一毫秒都不等 core。mpv_command 是同步的，hr-seek 在 4K 上
// 能让 UI 线程等几百毫秒 —— 那就是"点哪都卡"的真身。
void Mpv::SeekExact(double sec) {
    if (!m_mpv || sec < 0) return;
    char buf[64];
    snprintf(buf, sizeof(buf), "%.6f", sec);   // 6 位小数：高帧率下 0.25 帧偏移不会被 3 位小数吃掉
    const char* cmd[] = { "seek", buf, "absolute+exact", nullptr };
    if (mpv_command_async(m_mpv, kSeekTag, cmd) >= 0) m_pendingSeek.fetch_add(1);
    m_seekSentAt = NowSeconds();
    m_eof = false;
}

bool Mpv::SeekBusy() const {
    if (m_pendingSeek.load() > 0) {
        // 命令回复丢了也要能走：超过 1.5 秒就当作回来了
        if (NowSeconds() - m_seekSentAt.load() < 1.5) return true;
        const_cast<Mpv*>(this)->m_pendingSeek = 0;
    }
    return m_seeking.load();
}

void Mpv::SetSpeed(double s) {
    if (!m_mpv) return;
    mpv_set_property_async(m_mpv, 0, "speed", MPV_FORMAT_DOUBLE, &s);
}

void Mpv::SetLoop(bool v) {
    if (!m_mpv) return;
    const char* val = v ? "inf" : "no";
    mpv_set_property_async(m_mpv, 0, "loop-file", MPV_FORMAT_STRING, &val);
}

void Mpv::SetMuted(bool v) {
    if (!m_mpv) return;
    const char* val = v ? "yes" : "no";
    mpv_set_property_async(m_mpv, 0, "mute", MPV_FORMAT_STRING, &val);
}

void Mpv::SetVolume(double v) {
    if (!m_mpv) return;
    mpv_set_property_async(m_mpv, 0, "volume", MPV_FORMAT_DOUBLE, &v);
}

void Mpv::SetAudio(bool on) {
    if (!m_mpv) return;
    const char* val = on ? "auto" : "no";
    mpv_set_property_async(m_mpv, 0, "aid", MPV_FORMAT_STRING, &val);
}

// 照 mpv select.lua 的 track-list 字段读取音频轨；只在事件线程 / UI 线程调用。
void Mpv::RefreshAudioTracks() {
    std::vector<MpvAudioTrack> out;
    int sel = -1;
    if (m_mpv) {
        mpv_node node{};
        if (mpv_get_property(m_mpv, "track-list", MPV_FORMAT_NODE, &node) >= 0) {
            if (node.format == MPV_FORMAT_NODE_ARRAY && node.u.list) {
                mpv_node_list* arr = node.u.list;
                for (int i = 0; i < arr->num; ++i) {
                    mpv_node& it = arr->values[i];
                    if (it.format != MPV_FORMAT_NODE_MAP || !it.u.list) continue;
                    MpvAudioTrack t;
                    std::string type;
                    for (int j = 0; j < it.u.list->num; ++j) {
                        const char* key = it.u.list->keys[j];
                        mpv_node& v = it.u.list->values[j];
                        if (!key) continue;
                        if (v.format == MPV_FORMAT_STRING && v.u.string) {
                            if (strcmp(key, "type") == 0) type = v.u.string;
                            else if (strcmp(key, "title") == 0) t.title = v.u.string;
                            else if (strcmp(key, "lang") == 0) t.lang = v.u.string;
                            else if (strcmp(key, "codec") == 0) t.codec = v.u.string;
                            else if (strcmp(key, "codec-profile") == 0) t.profile = v.u.string;
                        } else if (v.format == MPV_FORMAT_INT64 && v.u.int64) {
                            if (strcmp(key, "id") == 0) t.id = (int)v.u.int64;
                            else if (strcmp(key, "demux-channel-count") == 0) t.channels = (int)v.u.int64;
                            else if (strcmp(key, "demux-samplerate") == 0) t.samplerate = (int)v.u.int64;
                        } else if (v.format == MPV_FORMAT_FLAG) {
                            if (strcmp(key, "selected") == 0) t.selected = v.u.flag != 0;
                            else if (strcmp(key, "external") == 0) t.external = v.u.flag != 0;
                        }
                    }
                    if (type != "audio") continue;
                    if (t.selected && sel < 0) sel = (int)out.size();
                    out.push_back(std::move(t));
                }
            }
            mpv_free_node_contents(&node);
        }
    }
    std::lock_guard<std::mutex> lk(m_audioTrackMtx);
    m_audioTracks = std::move(out);
    m_audioTrackCount = (int)m_audioTracks.size();
    m_audioTrackSel = (sel >= 0 && sel < (int)m_audioTracks.size()) ? sel : -1;
}

std::vector<MpvAudioTrack> Mpv::AudioTracks() const {
    std::lock_guard<std::mutex> lk(m_audioTrackMtx);
    return m_audioTracks;
}

void Mpv::SetAudioTrack(int id) {
    if (!m_mpv) return;
    const std::string valStr = id < 0 ? "no" : std::to_string(id);
    const char* val = valStr.c_str();
    mpv_set_property_async(m_mpv, 0, "aid", MPV_FORMAT_STRING, &val);
    std::lock_guard<std::mutex> lk(m_audioTrackMtx);
    int sel = -1;
    for (int i = 0; i < (int)m_audioTracks.size(); ++i) {
        m_audioTracks[(size_t)i].selected = (id >= 0 && m_audioTracks[(size_t)i].id == id);
        if (m_audioTracks[(size_t)i].selected) sel = i;
    }
    m_audioTrackSel = sel;
}

std::vector<MpvAudioDevice> Mpv::AudioDevices() const {
    std::vector<MpvAudioDevice> out;
    if (!m_mpv) return out;
    mpv_node node{};
    if (mpv_get_property(m_mpv, "audio-device-list", MPV_FORMAT_NODE, &node) < 0) return out;
    if (node.format == MPV_FORMAT_NODE_ARRAY && node.u.list) {
        mpv_node_list* arr = node.u.list;
        for (int i = 0; i < arr->num; ++i) {
            mpv_node& it = arr->values[i];
            if (it.format != MPV_FORMAT_NODE_MAP || !it.u.list) continue;
            MpvAudioDevice d;
            for (int j = 0; j < it.u.list->num; ++j) {
                const char* key = it.u.list->keys[j];
                mpv_node& v = it.u.list->values[j];
                if (!key || v.format != MPV_FORMAT_STRING || !v.u.string) continue;
                if (strcmp(key, "name") == 0) d.name = v.u.string;
                else if (strcmp(key, "description") == 0) d.description = v.u.string;
            }
            if (!d.name.empty()) out.push_back(std::move(d));
        }
    }
    mpv_free_node_contents(&node);
    return out;
}

std::string Mpv::AudioDevice() const {
    if (!m_mpv) return "auto";
    char* s = nullptr;
    if (mpv_get_property(m_mpv, "audio-device", MPV_FORMAT_STRING, &s) < 0) return "auto";
    std::string r = s ? s : "auto";
    if (s) mpv_free(s);
    return r;
}

void Mpv::SetAudioDevice(const std::string& name) {
    if (!m_mpv) return;
    const char* val = name.empty() ? "auto" : name.c_str();
    mpv_set_property_async(m_mpv, 0, "audio-device", MPV_FORMAT_STRING, &val);
}

void Mpv::Shutdown() {
    // 顺序是硬要求：**先断渲染上下文，再让核心退**。
    // 反过来（先 quit 再 free）时，mpv 的 libmpv VO 在 uninit 里等渲染上下文释放，
    // 而我们又在同一个线程上等 quit 返回 —— 两边互等，关窗口就"未响应"（实测踩过）。
    if (m_ctx) {
        mpv_render_context_free(m_ctx);  // 必须在 core 销毁之前，也不能有 render 在飞
        m_ctx = nullptr;
    }

    if (m_mpv) {
        if (m_ev.joinable()) {
            m_quit.store(true);
            const char* cmd[] = { "quit", nullptr };
            mpv_command_async(m_mpv, 0, cmd);   // 异步：别在 UI 线程上等核心退
            m_ev.join();                        // 事件线程拿到 SHUTDOWN 就自己走
        }
        mpv_terminate_destroy(m_mpv);
        m_mpv = nullptr;
    }
    DestroyTarget();
}
