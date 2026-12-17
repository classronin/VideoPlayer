#include "App.h"


double App::ViewSpan() const {
    double dur = m_player.Duration();
    // 换片空窗/新片首帧未到：mpv 的 duration 还是 0，但 HUD 的 st.dur 已经回落到库里的缓存时长。
    // 这里若直接返回 1.0，时间轴会在换片中途短暂变成"1 秒钟的视窗"（一格一帧、只有 fps 格），
    // 等真实时长到了再跳回全片帧数——用户看到的"中间帧格数不一样"就是这条。视窗必须和 st.dur 同源。
    if (dur <= 0.0) dur = m_openCacheDur.load();
    if (dur <= 0.0) return 1.0;
    // 时间轴缩放倍率：1 = 全片铺满宽度；>1 = 只显示其中一段（滚轮在进度条上缩放）
    return dur / std::max(1.0, m_stretch.load());
}

// 侧边翻页箭头矩形：160×160·dpi，距左右边 50·dpi，画布（底栏以上）垂直居中。
// 与 Hud::DrawSideArrows 的几何必须一致（命中区和画出来的是同一块）。

double App::OpenFps() const {
    const double f = m_player.Fps();
    if (f > 1.0) return f;
    if (m_curRec.hasMeta && m_curRec.fps > 1.0) return m_curRec.fps;
    return 0.0;
}


double App::TimeAtX(float x) {
    HudLayout L = LayoutForHit();
    double dur = m_player.Duration();
    if (!L.valid || dur <= 0) return 0;
    float w = L.track.right - L.track.left;
    if (w <= 0) return 0;
    double f = std::clamp((double)(x - L.track.left) / w, 0.0, 1.0);
    return m_viewStart + f * ViewSpan();
}

// 时间轴缩放：以光标所在时刻为锚点，把可视窗口拉长/缩短（两端始终锁在片头/片尾内）。

// 时间轴缩放：以光标所在时刻为锚点，把可视窗口拉长/缩短（两端始终锁在片头/片尾内）。
void App::SetStretch(double s, float anchorX) {
    double dur = m_player.Duration();
    if (dur <= 0) return;
    if (s <= 0.0) return;
    StretchToSpan(dur / s, anchorX);
}

// 缩放核心：把可视跨度直接设成 span 秒，anchorX 那一格的时刻在屏幕上不动。
// 视窗两端 clamp 在 [0, dur] 内（同 Blender view2d 的 V2D_KEEPTOT_BOUNDS），所以片头/片尾
// 永远不会被拉出空白，也不会被截断。

// 缩放核心：把可视跨度直接设成 span 秒，anchorX 那一格的时刻在屏幕上不动。
// 视窗两端 clamp 在 [0, dur] 内（同 Blender view2d 的 V2D_KEEPTOT_BOUNDS），所以片头/片尾
// 永远不会被拉出空白，也不会被截断。
void App::StretchToSpan(double span, float anchorX) {
    double dur = m_player.Duration();
    if (dur <= 0) return;
    HudLayout L = LayoutForHit();
    if (!L.valid) return;
    float w = L.track.right - L.track.left;
    if (w <= 0) return;

    // 最深保留 [seek] max_frames 帧（默认 60）：任何长度的片子都能缩到「一格 = 一帧」
    const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
    const double mf = (double)std::clamp(m_cfg.seekMaxFrames, 2, 500);
    const double maxNs = std::clamp(dur * fps / mf, 1.0, 100000.0);
    const double minSpan = std::max(dur / maxNs, 1e-3);

    const double oldSpan = ViewSpan();
    double f = std::clamp((double)(anchorX - L.track.left) / w, 0.0, 1.0);
    double tAnchor = m_viewStart + f * oldSpan;

    span = std::clamp(span, minSpan, dur);
    m_viewStart = std::clamp(tAnchor - f * span, 0.0, std::max(0.0, dur - span));
    m_stretch = dur / span;
    m_zoomT = GetTickCount64();
    m_dirty = true;
}


void App::ResetTimeline() {
    if (m_stretch <= 1.0 && m_viewStart == 0.0) return;
    m_stretch = 1.0;
    m_viewStart = 0.0;
    m_dirty = true;
}


void App::ApplyZoom(float factor, float ax, float ay) {
    if (!m_player.Opened()) return;   // 没有视频源 = 没有画面可缩放，滚轮一律不接
    float k0 = m_k;
    // 下限不是 1.0：k=1 是「适配窗口」，而「实际尺寸」（1 视频像素 = 1 屏幕像素）在
    // 窗口比视频大时是 k = 1/s < 1。所以下限取 min(1, 1/s)——跟 Photoshop 那条一样，
    // 允许缩到 100% 为止，再小就只是把画面缩成邮票，没有意义。
    const double s = FitScale();
    const float kMin = (s > 0.0) ? (std::min)(1.0f, (float)(1.0 / s)) : 1.0f;
    const float kMax = (s > 0.0) ? (std::max)(8.0f, (float)(1.0 / s)) : 8.0f;
    float k1 = std::clamp(k0 * factor, kMin, kMax);
    if (k1 == k0) return;
    if (k1 <= kMin + 1e-6f) {
        m_k = kMin;
        m_ox = 0.0f;
        m_oy = 0.0f;
        m_dirty = true;
        return;
    }
    const RECT cv = CanvasRect();
    float W = (float)(cv.right - cv.left), H = (float)(cv.bottom - cv.top);
    float cx = W * 0.5f + m_ox;
    float cy = H * 0.5f + m_oy;
    float ncx = ax + (cx - ax) * (k1 / k0);
    float ncy = ay + (cy - ay) * (k1 / k0);
    m_ox = ncx - W * 0.5f;
    m_oy = ncy - H * 0.5f;
    m_k = k1;
    ClampPan();
    m_dirty = true;
}

// 「打开方式」注册：只写 HKCU，不接管系统默认关联、不需要管理员。
// 值没变就不写，避免每次启动都摸一遍注册表。

// 曾经的 FitWindowToVideo / ClampWindowIntoWork 已删除（2026-12-15）：
// 窗口尺寸不再跟随视频比例。

void App::ResetView() {
    // 把画框归零：缩放、位移、旋转、翻转全回到"原样"。
    // 窗口一概不动——窗口尺寸是用户的地盘（拖边/最大化/全屏），视频自己缩进画框里。
    m_k = 1.0f;
    m_ox = 0.0f;
    m_oy = 0.0f;
    m_rot = 0;
    m_flipH = false;
    m_flipV = false;
    m_pendingViewReset = false;
    m_dirty = true;
}

// 放掉冻结帧（自己 AddRef 的那一份引用）

// 画面画布 = 客户区减掉实体底栏那一整块（底栏高由 Hud::Compute 算，现为三行 100·dpi（40+40+20））。
// 底栏占位（hud_reserve=1，默认）时画面在画布内适配/缩放/平移，永远不会钻到进度板底下；
// hud_reserve=0 时进度板悬浮在画面上，画布恒为整个客户区（进度板自动收起也不改变画面尺寸）。
// Ctrl 硬隐藏底栏时画布长回整个客户区（画面随之按全高重新适配）。
// 整个 App 里"画面多大"只有这一个入口，不许再直接拿 m_gfx 的宽高当画布。
RECT App::CanvasRect() const {
    const int W = (int)m_gfx.Width(), H = (int)m_gfx.Height();
    int barH = 0;
    if (m_cfg.hudReserve && !m_hudHidden && W > 0 && H > 0) {
        // 底栏高度固定 100·dpi（40+40+20），不在 UI 线程碰 Render2D 测字
        barH = (int)std::lround(100.0f * (m_dpi / 96.0f));
    }
    return RECT{ 0, 0, W, std::max(0, H - barH) };
}

// 「适配窗口」时的缩放比（1 视频像素 → s 屏幕像素）；0 = 还算不出来。
// 「实际尺寸」= k 取 1/s：视频按原始像素铺开，画布不动，超出画框的部分被裁掉。

// 「适配窗口」时的缩放比（1 视频像素 → s 屏幕像素）；0 = 还算不出来。
// 「实际尺寸」= k 取 1/s：视频按原始像素铺开，画布不动，超出画框的部分被裁掉。
double App::FitScale() const {
    const RECT c = CanvasRect();
    const int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    const int vw = m_vidW.load(), vh = m_vidH.load();
    const bool rot90 = (m_rot == 90 || m_rot == 270);
    const int rw = rot90 ? vh : vw, rh = rot90 ? vw : vh;
    if (W <= 0 || H <= 0 || rw <= 0 || rh <= 0) return 0.0;
    return std::min((double)W / rw, (double)H / rh);
}

// 时间轴最深跨度：一格 = 一帧，画面上大约留 [seek] max_frames 帧。和 StretchToSpan 里的 clamp 同一套算法。

// 时间轴最深跨度：一格 = 一帧，画面上大约留 [seek] max_frames 帧。和 StretchToSpan 里的 clamp 同一套算法。
double App::MinSpanSeconds() const {
    const double dur = m_player.Duration();
    if (dur <= 0.0) return 0.0;
    const double f0 = OpenFps(); const double fps = f0 > 1.0 ? f0 : 25.0;
    const double mf = (double)std::clamp(m_cfg.seekMaxFrames, 2, 500);
    const double maxNs = std::clamp(dur * fps / mf, 1.0, 100000.0);
    return std::max(dur / maxNs, 1e-3);
}

// 位移边界，语义照 ImageBrowser\src\ImageBrowser.cpp:679-683
// 画面比窗口多出来的那一半就是允许的位移极限；某一轴不比窗口大时该轴位移强制为 0（居中）

// 位移边界，语义照 ImageBrowser\src\ImageBrowser.cpp:679-683
// 画面比窗口多出来的那一半就是允许的位移极限；某一轴不比窗口大时该轴位移强制为 0（居中）
void App::ClampPan() {
    const RECT c = CanvasRect();
    int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    int vw = m_vidW.load(), vh = m_vidH.load();
    if (W <= 0 || H <= 0 || vw <= 0 || vh <= 0) { m_ox = 0.0f; m_oy = 0.0f; return; }
    bool rot90 = (m_rot == 90 || m_rot == 270);
    int rw = rot90 ? vh : vw, rh = rot90 ? vw : vh;
    float s  = std::min((float)W / rw, (float)H / rh);
    float k  = rot90 ? 1.0f : (float)m_k;
    float dw = rw * s * k, dh = rh * s * k;
    float mx = std::max(0.0f, (dw - (float)W) * 0.5f);
    float my = std::max(0.0f, (dh - (float)H) * 0.5f);
    m_ox = std::clamp((float)m_ox, -mx, mx);
    m_oy = std::clamp((float)m_oy, -my, my);
}

// 计算本次呈现的源矩形与目标矩形。
// 目标矩形一律裁在窗口内，放大与平移全部用源矩形裁剪表达，
// 不依赖驱动是否接受"超出输出面"的目标矩形。

// 计算本次呈现的源矩形与目标矩形。
// 目标矩形一律裁在窗口内，放大与平移全部用源矩形裁剪表达，
// 不依赖驱动是否接受"超出输出面"的目标矩形。
bool App::VideoPlacement(int vw, int vh, RECT& dst, RECT& src, RECT* full) {
    // 画布 = 客户区减实体底栏那一行（CanvasRect）。dst 裁在画布内，
    // 所以画面永远不会画到进度板底下；居中、适配比例、位移边界也都是相对画布的。
    const RECT c = CanvasRect();
    int W = (int)(c.right - c.left), H = (int)(c.bottom - c.top);
    bool rot90 = (m_rot == 90 || m_rot == 270);
    int rw = rot90 ? vh : vw;
    int rh = rot90 ? vw : vh;
    if (rw <= 0 || rh <= 0 || W <= 0 || H <= 0) return false;

    float s  = std::min((float)W / rw, (float)H / rh);   // 适配比例
    float k  = rot90 ? 1.0f : (float)m_k;                // 旋转 90/270 时不做源裁剪
    float fw = rw * s, fh = rh * s;
    float dw = fw * k, dh = fh * k;
    float ox = rot90 ? 0.0f : (float)m_ox;
    float oy = rot90 ? 0.0f : (float)m_oy;
    // 同一套边界语义（ImageBrowser:679-683）：位移不超过画面比窗口多出的部分
    float mx = std::max(0.0f, (dw - (float)W) * 0.5f);
    float my = std::max(0.0f, (dh - (float)H) * 0.5f);
    ox = std::clamp(ox, -mx, mx);
    oy = std::clamp(oy, -my, my);
    float cx = W * 0.5f + ox, cy = H * 0.5f + oy;

    float L = cx - dw * 0.5f, T = cy - dh * 0.5f;
    float R = cx + dw * 0.5f, B = cy + dh * 0.5f;

    // 未裁剪的画面框：字幕按它排版（放大后字幕跟着放大，且不会被窗口边裁掉坐标）
    if (full) {
        full->left   = (LONG)lround(L);
        full->top    = (LONG)lround(T);
        full->right  = (LONG)lround(R);
        full->bottom = (LONG)lround(B);
    }

    float vl = std::max(L, 0.0f), vt = std::max(T, 0.0f);
    float vr = std::min(R, (float)W), vb = std::min(B, (float)H);
    if (vr - vl < 1.0f || vb - vt < 1.0f) return false;

    dst.left   = (LONG)lround(vl);
    dst.top    = (LONG)lround(vt);
    dst.right  = (LONG)lround(vr);
    dst.bottom = (LONG)lround(vb);

    if (k <= 1.0001f) {
        src = RECT{ 0, 0, vw, vh };
        return true;
    }
    // 可见窗口反算到帧像素坐标
    double u0 = (vl - L) / dw, u1 = (vr - L) / dw;
    double v0 = (vt - T) / dh, v1 = (vb - T) / dh;
    src.left   = (LONG)floor(u0 * vw);
    src.top    = (LONG)floor(v0 * vh);
    src.right  = (LONG)ceil (u1 * vw);
    src.bottom = (LONG)ceil (v1 * vh);
    src.left   = std::clamp<LONG>(src.left,   0, vw - 1);
    src.top    = std::clamp<LONG>(src.top,    0, vh - 1);
    src.right  = std::clamp<LONG>(src.right,  1, vw);
    src.bottom = std::clamp<LONG>(src.bottom, 1, vh);
    return src.right > src.left && src.bottom > src.top;
}


// 键盘快进退 = 时长的百分比（←/→ 1%，↑/↓ 10%，ini 里可改）。
// 不用固定秒数：5 秒的片按 5 秒一步等于"一步到头"，而 2 小时的片按 1% 是 72 秒——
// 精确定位交给进度条手动点，键盘只管快速预览，所以两头都不加夹取。
void App::SeekByPercent(double pct, int sign) {
    const double dur = m_player.Duration();
    if (!(dur > 0.0) || !(pct > 0.0)) return;   // 时长未知（刚打开/流）：没有百分比可算，不动
    m_player.SeekRelative(sign * dur * pct / 100.0);
    m_advancePosted = false;
    m_dirty = true;
}


void App::SeekStep(int sign, bool vertical) {
    if (m_cfg.seekUseSeconds) {
        const double sec = vertical ? m_cfg.seekSecUp : m_cfg.seekSecLeft;
        if (!(sec > 0.0) || !m_player.Opened()) return;
        m_player.SeekRelative(sign * sec);   // Player 内部夹到 0 ~ 时长
        m_advancePosted = false;
        m_dirty = true;
        return;
    }
    SeekByPercent(vertical ? m_cfg.seekPctUp : m_cfg.seekPctLeft, sign);
}

