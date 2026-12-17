#include "Hud.h"
#include "Render2D.h"
#include "Util.h"
#include "ClassRonin_QRData.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

static const wchar_t* kIconFace = L"Segoe MDL2 Assets";

static Color Fg()     { return Color{ 255, 255, 255, 235 }; }
static Color Dim()    { return Color{ 255, 255, 255, 77 }; }
// 强调色：默认 #6E7B6C（灰绿）。
// 进度填充、循环激活、播放键、倍速、播放头都吃同一个值，App 从 ini [theme] accent 注入。
// 冷速色：青蓝（x0.9 以下减速）
static Color Cold()   { return Color{ 79, 195, 247, 255 }; }
// 关闭态（没有视频源）：整块只留 35%/15% 的残影，说明"在这儿，但现在不接收你"
static Color Off()    { return Color{ 255, 255, 255, 60 }; }
static Color OffSoft(){ return Color{ 255, 255, 255, 36 }; }

bool Hud::Init(Render2D* r2d) {
    m_r2d = r2d;
    if (!m_r2d) return false;
    m_ruler.Init(m_r2d, 1.0f);
    m_rulerDpi = 1.0f;
    m_dpi = 1.0f;
    SyncDpi(1.0f);
    return true;
}

void Hud::SetAccent(Color c) {
    m_accent = c;
    m_accent.a = 255;
    m_ruler.SetPlayheadColor(RColor{ m_accent.r, m_accent.g, m_accent.b, 255 });
}

void Hud::Shutdown() {
    m_ruler.Release();
    m_r2d = nullptr;
    m_dpi = 0;
    m_rulerDpi = -1;
}

// DPI 变了要把刻度尺的字号/线宽一起换掉（btheme::scale、font_px 由它决定）
void Hud::SyncDpi(float dpi) {
    if (m_rulerDpi == dpi) return;
    m_rulerDpi = dpi;
    m_dpi = dpi;
    m_ruler.Init(m_r2d, dpi);
}

// 按行高拟合字号：取 text_height <= band 的最大字号（无 Render2D 时按 0.78 估算）。
static int FitRowSize(Render2D* r2d, float band, const wchar_t* face) {
    if (!r2d) return std::max(1, int(std::lround(band * 0.78f)));
    int best = 1;
    const int limit = int(band * 2.0f) + 4;
    for (int s = 1; s <= limit; ++s) {
        if (float(r2d->text_height(s, face)) <= band) best = s;
    }
    return best;
}

HudLayout Hud::ComputeWith(Render2D* r2d, float w, float h, float dpi) const {
    HudLayout L;
    L.dpi = dpi;
    if (w < 120 || h < 60) return L;

    // 三行底栏，总高 100·dpi：第一行 40、第二行 40、第三行 20。
    //   第一行：当前时间（贴左）｜« x1.0 »（倍速按钮+数值）｜播放/暂停（水平居中橙色）｜循环 声音（靠右）｜时间上限（贴右）
    //   第二行：[进度条]（贯穿 pad..w-pad）
    //   第三行：时间轴（网格 + 刻度标签 + 播放头，与进度条同左右边界）
    const float barH = 100.0f * dpi;
    L.barH = barH;
    L.bar = HudRect(0, h - barH, w, h);

    const float pad = 10.0f * dpi;
    const float y1 = h - 80.0f * dpi;     // 第一行中心（40px 行：时间/倍速/播放暂停/循环/声音）
    const float y2 = h - 40.0f * dpi;     // 第二行中心（40px 行：进度条）
    const float y3 = h - 10.0f * dpi;     // 第三行中心（20px 行：时间轴）
    const float row1 = 40.0f * dpi, row1Top = y1 - 20.0f * dpi, row1Bot = y1 + 20.0f * dpi;
    const float row3 = 20.0f * dpi;

    // 字号全部按「满行高」拟合：第一行 40px、第三行 20px。
    L.timeSize = FitRowSize(r2d, row1, nullptr);
    // 当前时间 / 时间上限：按比例把高度减少 10px（仍随 DPI 缩放），不压缩字形
    L.clockSize = FitRowSize(r2d, std::max(1.0f, row1 - 10.0f * dpi), nullptr);
    L.symSize = FitRowSize(r2d, row1, nullptr);
    L.iconSize = FitRowSize(r2d, row1, kIconFace);
    // 第三行刻度数字：固定 16px（用户指定），不再按墨迹满行高放大。
    L.rulerSize = std::max(1, int(std::lround(16.0f * dpi)));

    auto tw = [&](const std::wstring& s, int size, const wchar_t* face) -> float {
        return r2d ? r2d->text_width(s, size, face) : float(size) * 0.6f * float(s.size());
    };
    const float spaceW = tw(L" ", L.timeSize, nullptr);
    const float groupGap = 3.0f * spaceW;   // 当前时间 ↔ « x1.0 » 三格空；循环 ↔ 声音 同为三格空
    const float timeW = std::ceil(std::max(tw(L"00:00:00", L.clockSize, nullptr),
                                           tw(L"--:--:--", L.clockSize, nullptr))) + 2.0f * dpi;
    const float symW = std::max(24.0f * dpi, tw(L"\u00AB", L.symSize, nullptr) + 6.0f * dpi);
    const float speedW = tw(L"x1.0", L.timeSize, nullptr) + 4.0f * dpi;
    const float iconW = std::max(40.0f * dpi, float(L.iconSize) + 8.0f * dpi);

    // 第一行：当前时间贴左 → 3格空 → 循环 → 3格空 → 减速「«」→ 倍速数值「x1.0」→ 加速「»」
    L.timeCur = HudRect(pad, row1Top, pad + timeW, row1Bot);
    const float loopL = L.timeCur.right + 2.0f * spaceW;   // 当前时间 ↔ 循环：两格空
    L.btnLoop = HudRect(loopL, row1Top, loopL + iconW, row1Bot);
    const float spL = L.btnLoop.right + spaceW;   // 循环 ↔ «：一格空
    L.btnSlow = HudRect(spL, row1Top, spL + symW, row1Bot);
    const float valL = L.btnSlow.right + 2.0f * dpi + spaceW;
    L.speed = HudRect(valL, row1Top, valL + speedW, row1Bot);
    const float fastL = L.speed.right + 2.0f * dpi + spaceW;
    L.btnFast = HudRect(fastL, row1Top, fastL + symW, row1Bot);

    // 第一行中间：播放/暂停按窗口中线居中；左 ◀、右 ▶（与 A/Z 同功能）；
    // 播放/暂停左右各一根竖线，彼此空一格；◀ / ▶ 与竖线也各空一格。
    const float pcx = std::round(w * 0.5f);
    L.btnPlay = HudRect(pcx - iconW * 0.5f, row1Top, pcx + iconW * 0.5f, row1Bot);
    const float sepW = std::max(1.0f, std::round(2.0f * dpi));
    const float sepPrevR = L.btnPlay.left - spaceW;
    L.sepPrev = HudRect(sepPrevR - sepW, row1Top, sepPrevR, row1Bot);
    const float navW = 40.0f * dpi;
    L.btnPrev = HudRect(L.sepPrev.left - spaceW - navW, row1Top, L.sepPrev.left - spaceW, row1Bot);
    const float sepNextL = L.btnPlay.right + spaceW;
    L.sepNext = HudRect(sepNextL, row1Top, sepNextL + sepW, row1Bot);
    L.btnNext = HudRect(L.sepNext.right + spaceW, row1Top, L.sepNext.right + spaceW + navW, row1Bot);

    // 第一行右组：声音图标 → 常显音量条 → 3格空 → 时间上限（贴最右）
    const float rightEdge = std::round(w - pad);
    L.timeTotal = HudRect(rightEdge - timeW, row1Top, rightEdge, row1Bot);
    const float barW = 100.0f * dpi;
    const float barR = L.timeTotal.left - groupGap;   // 音量条 ↔ 时间上限：三格空
    const float barL = barR - barW;
    const float vbarH = 8.0f * dpi;
    const float vbarTop = std::round(y1 - vbarH * 0.5f);
    L.volBar = HudRect(barL, vbarTop, barR, vbarTop + vbarH);
    // 音量条有效点击/拖动区：上下扩到整行第一行高度（条本身只有 8px，太难点）
    L.volHit = HudRect(barL, row1Top, barR, row1Bot);
    // 声音图标紧贴音量条左侧；字幕轨道按钮在声音图标左侧
    const float muteR = barL - 8.0f * dpi;
    L.btnMute = HudRect(muteR - iconW, row1Top, muteR, row1Bot);

    // 字幕、音轨按钮共用图标/数字字号；宽度各按最大 "99/99" 预留，数量变化不挤图标也不改宽度。
    L.subIconSize = std::max(1, int(std::lround(30.0f * dpi)));
    L.subTextSize = std::max(1, int(std::lround(22.0f * dpi)));
    const float trackTextW = std::ceil(std::max(tw(L"99/99", L.subTextSize, nullptr),
                                                tw(L"-/0", L.subTextSize, nullptr)));
    L.subIconW = std::ceil(std::max(1.0f, tw(L"\xE8D2", L.subIconSize, kIconFace)));
    const float subW = L.subIconW + trackTextW;
    L.audioIconW = std::ceil(std::max(1.0f, tw(L"\xE8D6", L.subIconSize, kIconFace)));
    const float audioW = L.audioIconW + trackTextW;
    // 从左到右：字幕按钮 → 音轨按钮 → 声音图标；相邻按钮间 2px。
    const float audioR = L.btnMute.left - 2.0f * dpi;
    L.btnAudio = HudRect(audioR - audioW, row1Top, audioR, row1Bot);
    const float subR = L.btnAudio.left - 2.0f * dpi;
    L.btnSub = HudRect(subR - subW, row1Top, subR, row1Bot);

    // 第二行进度条 / 第三行时间轴：同一条左右边界，落在整数设备像素上
    const float trackLeft = std::round(pad);
    float trackRight = std::round(w - pad);
    if (trackRight < trackLeft + 60.0f * dpi) trackRight = trackLeft + 60.0f * dpi;
    L.track = HudRect(trackLeft, y2 - 20.0f * dpi, trackRight, y2 + 20.0f * dpi);   // 40px 行整行为命中区
    L.frame = HudRect(trackLeft, y2 - 9.0f * dpi, trackRight, y2 + 9.0f * dpi);
    L.ruler = HudRect(trackLeft, y3 - 10.0f * dpi, trackRight, y3 + 10.0f * dpi);
    L.valid = true;
    return L;
}

// 渲染线程专用：用 Render2D 真实字体度量，并把结果存成 UI 线程可读的布局快照。
HudLayout Hud::Compute(float w, float h, float dpi) const {
    HudLayout L = ComputeWith(m_r2d, w, h, dpi);
    if (L.valid) {
        std::lock_guard<std::mutex> lk(m_layoutMx);
        m_layoutSnap = L;
        m_snapW = w;
        m_snapH = h;
        m_snapDpi = dpi;
    }
    return L;
}

// UI 线程专用：绝不访问 Render2D（mem_dc_ / 字体缓存归渲染线程独占）。
// 如果窗口刚缩放、渲染线程还没画下一帧，就用无 Render2D 的估算版顶一下，下一帧快照会接上。
HudLayout Hud::HitLayout(float w, float h, float dpi) const {
    {
        std::lock_guard<std::mutex> lk(m_layoutMx);
        if (m_layoutSnap.valid && m_snapW == w && m_snapH == h && m_snapDpi == dpi)
            return m_layoutSnap;
    }
    return ComputeWith(nullptr, w, h, dpi);
}

void Hud::TextAt(float x, float y, const std::wstring& s, int size, Color c,
                 const wchar_t* face) {
    if (!m_r2d || s.empty()) return;
    m_r2d->text(x, y, s, size, c, face);
}

// 1px 黑描边：字模是 GDI 烘的 alpha 贴图，Render2D 没有「轮廓」这套参数，
// 所以按 8 个方向各压一遍黑再盖本色——时间码每帧最多两串，这点代价可以忽略。
void Hud::TextOutlined(float x, float y, const std::wstring& s, int size, Color c) {
    if (!m_r2d || s.empty()) return;
    const Color ink{ 0, 0, 0, 210 };
    const float bx = std::floor(x), by = std::floor(y);
    for (int dy = -1; dy <= 1; ++dy) {
        for (int dx = -1; dx <= 1; ++dx) {
            if (!dx && !dy) continue;
            m_r2d->text(bx + float(dx), by + float(dy), s, size, ink, nullptr);
        }
    }
    m_r2d->text(bx, by, s, size, c, nullptr);
}

void Hud::TextCenter(const HudRect& rc, const std::wstring& s, int size, Color c,
                     const wchar_t* face) {
    if (!m_r2d || s.empty()) return;
    const float tw = m_r2d->text_width(s, size, face);
    const int th = m_r2d->text_height(size, face);
    float x = std::round(rc.left + (rc.right - rc.left - tw) * 0.5f);
    float y = std::round(rc.top + (rc.bottom - rc.top - float(th)) * 0.5f);
    m_r2d->text(x, y, s, size, c, face);
}

void Hud::Icon(const HudRect& rc, const wchar_t* glyph, int size, Color c) {
    TextCenter(rc, glyph, size, c, kIconFace);
}

void Hud::DrawPlayPause(const HudRect& rc, bool paused, Color c) {
    if (!m_r2d) return;
    const float rowH = rc.bottom - rc.top;
    const float cx = std::round((rc.left + rc.right) * 0.5f);
    const float cy = std::round((rc.top + rc.bottom) * 0.5f);
    // 基准按 40px 行高，再做「矮一下」：上收 4px、下收 4px（只压高度，宽度/线宽不按比例缩）
    const float base = 40.0f * m_dpi;
    const float ih = base - 8.0f * m_dpi;
    if (paused) {
        // 播放：实心圆形（用户要求把 ▶ 改为圆形且实心）
        const float r = ih * 0.5f;
        m_r2d->rrect(Rect{ cx - r, cy - r, 2.0f * r, 2.0f * r }, r, c);
    } else {
        // 暂停：加粗双竖线
        const float bh = ih;
        const float bw = base * 0.17f;   // 竖线宽
        const float gap = base * 0.18f;  // 两线间距
        const float x0 = cx - gap * 0.5f - bw;
        const float y0 = cy - bh * 0.5f;
        m_r2d->rect(Rect{ std::round(x0), std::round(y0), std::round(bw), std::round(bh) }, c);
        m_r2d->rect(Rect{ std::round(cx + gap * 0.5f), std::round(y0), std::round(bw), std::round(bh) }, c);
    }
}

void Hud::StrokeSegment(float x0, float y0, float x1, float y1, float th, Color c) {
    if (!m_r2d) return;
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.001f) return;
    const float h = th * 0.5f;
    const float nx = -dy / len * h, ny = dx / len * h;
    m_r2d->tri(x0 + nx, y0 + ny, x1 + nx, y1 + ny, x0 - nx, y0 - ny, c);
    m_r2d->tri(x1 + nx, y1 + ny, x1 - nx, y1 - ny, x0 - nx, y0 - ny, c);
}

void Hud::DoubleChevron(const HudRect& rc, int dir, Color c, float vInset, float thInset) {
    if (!m_r2d) return;
    const float rowH = rc.bottom - rc.top;
    const float cx = std::round((rc.left + rc.right) * 0.5f);
    const float cy = std::round((rc.top + rc.bottom) * 0.5f);
    const float hh = std::max(1.0f, rowH * 0.32f - vInset);   // 只收高度：宽度/粗细/间距仍按原行高比例
    const float hw = rowH * 0.135f;
    const float th = std::max(2.0f, rowH * 0.10f - thInset);
    const float sep = rowH * 0.25f;
    for (int k = -1; k <= 1; k += 2) {
        const float sx = cx + k * sep * 0.5f;
        const float apexX = sx + dir * hw;
        const float tailX = sx - dir * hw;
        StrokeSegment(apexX, cy, tailX, cy - hh, th, c);
        StrokeSegment(apexX, cy, tailX, cy + hh, th, c);
    }
}


// 实心三角箭头：不用字体图标（MDL2 那几个带竖线/空心），直接用三角形填充。
void Hud::Tri(const HudRect& rc, int dir, float halfW, float halfH, Color c, bool outline, Color outCol) {
    if (!m_r2d) return;
    const float cx = std::round((rc.left + rc.right) * 0.5f);
    const float cy = std::round((rc.top + rc.bottom) * 0.5f);
    auto draw = [&](float hw, float hh, Color col) {
        if (dir < 0) m_r2d->tri(cx - hw, cy, cx + hw, cy - hh, cx + hw, cy + hh, col);
        else         m_r2d->tri(cx + hw, cy, cx - hw, cy - hh, cx - hw, cy + hh, col);
    };
    if (outline) draw(halfW + 1.0f, halfH + 1.0f, outCol);
    draw(halfW, halfH, c);
}

// 倍速文字：x1.0 / x0.75 / x1.25（最多两位小数，去掉多余 0，至少保留一位小数）
static std::wstring speed_label(double s) {
    if (!(s > 0.01)) s = 1.0;
    wchar_t buf[32];
    swprintf(buf, 32, L"%.2f", s);
    std::wstring t = buf;
    while (t.size() > 1 && t.back() == L'0' && t[t.size() - 2] != L'.') t.pop_back();
    return std::wstring(L"x") + t;
}

void Hud::Draw(float w, float h, const HudState& st) {
    if (!m_r2d) return;
    SyncDpi(st.dpi);

    HudLayout L = Compute(w, h, st.dpi);
    if (!L.valid) return;

    const float dpi = st.dpi;
    // 三行 100px（40+40+20）：第一行字体/图标/符号/数字与第三行刻度数字都按行高满格拟合。
    const int uiSize = L.timeSize;
    const int iconSize = L.iconSize;

    // 没有视频源 = 整个进度板关闭：只画灰的，不接收任何操作（App 层同步拒绝命中）
    const bool on = st.enabled;
    const Color cFg = on ? Fg() : Off();
    const Color cAccent = on ? Accent() : OffSoft();
    const Color cDim = on ? Dim() : OffSoft();
    // 第一行文字/符号/图标统一 85% 不透明度
    auto alpha85 = [](Color c) {
        c.a = (uint8_t)std::lround((int)c.a * 85 / 100);
        return c;
    };

    // 底栏
    m_r2d->rect(Rect{ L.bar.left, L.bar.top, L.bar.right - L.bar.left, L.bar.bottom - L.bar.top },
                Color{ 0, 0, 0, 140 });
    m_r2d->rect(Rect{ 0, h - L.barH, w, 1.0f }, Color{ 255, 255, 255, 15 });

    // ---- 第三行：时间轴（刻度带、网格、播放头都收在这一行；进度条已独占第二行）
    const double span = st.viewSpan > 0 ? st.viewSpan : (st.dur > 0 ? st.dur : 1.0);
    const double v0 = st.viewStart;
    const double fps = st.fps > 1.0 ? st.fps : 25.0;
    const float trackW = L.track.right - L.track.left;

    RulerGeom rg{};
    rg.scrub = RRect(L.ruler.left, L.ruler.top, trackW, L.ruler.bottom - L.ruler.top);
    rg.lanes = rg.scrub;   // 网格区与刻度带同为第三行：竖线/播放头不再穿进进度条那一行
    rg.pps = (float)((double)trackW / span);
    rg.scroll_t = v0;
    rg.font_px = L.rulerSize;   // 第三行刻度数字按 20px 行高满格

    // 播放头钉在帧格上：VideoEditor 的播放头取的是「当前帧的时间」，一帧一跳、绝不连续滑。
    const double phFrame = std::round(st.pos * fps) / fps;

    // 没开文件：没有时间轴，只留空轨道，不画刻度、不画播放头
    const bool hasMedia = st.dur > 0.0;

    if (hasMedia) m_ruler.DrawScrub(rg, phFrame, fps);

    // ---- 第二行：整行背景借用第三行时间轴同款深灰（scrub_back: 0x1d1d1d/110），
    //      进度条本体 20·dpi 高垂直居中；空槽不再单独铺底，直接露出这层背景。
    auto mapX = [&](double t) -> float {
        return L.track.left + (float)((t - v0) / span) * trackW;
    };
    auto snapFill = [](float x) { return std::truncf(x); };

    const float cy = (L.track.top + L.track.bottom) * 0.5f;
    const float xL = snapFill(L.track.left);
    const float xR = snapFill(L.track.right);
    const float barH = 14.0f * dpi;   // 用户指定 14px，在 40px 行内垂直居中
    const float barTop = std::round(cy - barH * 0.5f);
    // 整行背景直接复用第三行时间轴同款（scrub_back + 竖网格线，位置/颜色/步长全同）
    if (hasMedia) {
        RulerGeom bg = rg;
        bg.scrub = RRect(L.track.left, L.track.top, trackW, L.track.bottom - L.track.top);
        bg.lanes = bg.scrub;
        m_ruler.DrawTrack(bg, fps);
    } else {
        m_r2d->rect(Rect{ xL, L.track.top, xR - xL, L.track.bottom - L.track.top },
                    Color{ 0x1d, 0x1d, 0x1d, 110 });
    }

    const float px = snapFill(std::clamp(mapX(phFrame), L.track.left, L.track.right));
    if (hasMedia && px > xL) m_r2d->rect(Rect{ xL, barTop, px - xL, barH }, cAccent);

    // 第二行进度头部：播放中为橙色竖线（1px 橙 + 1px 黑边，与第三行播放头同款），贯通第二行整行高度；
    // 暂停时播放头改成一条白色竖线（贯穿第二、三行），不再画橙色线和两侧双白线。
    if (hasMedia && !st.paused) {
        const float ol = std::max(1.0f, std::round(dpi));
        const float fx = std::floor(px);
        m_r2d->rect(Rect{ fx - ol, L.track.top, 1.0f + 2.0f * ol, L.track.bottom - L.track.top },
                    Color{ 0, 0, 0, 255 });
        m_r2d->rect(Rect{ fx, L.track.top, 1.0f, L.track.bottom - L.track.top }, cAccent);
    }

    // 播放头：1px 竖线，落在第三行时间轴里（时间框按用户要求去掉）
    if (hasMedia && !st.paused) m_ruler.DrawPlayhead(rg, phFrame, fps, false);

    // 暂停时：只留一条白色竖线当播放头，一条贯穿第二行 + 第三行
    if (hasMedia && st.paused) {
        const float lw = std::max(1.0f, std::round(2.0f * dpi));
        const float lx = std::round(std::floor(px) - lw * 0.5f);
        m_r2d->rect(Rect{ lx, L.track.top, lw, L.ruler.bottom - L.track.top }, cFg);
    }

    // ---- 第一行：当前时间（贴左）｜« x1.0 »（加速减速按钮+数值）｜◀ | 播放/暂停 | ▶（居中）｜循环 声音｜时间上限（贴右）
    // 播放/暂停：按中线居中，橙色实心三角/加粗双竖线（无视频源时随底栏置灰）
    const float base = 40.0f * dpi;
    const float row1Mid = (L.btnPlay.top + L.btnPlay.bottom) * 0.5f;
    const float iconH = base - 8.0f * dpi;          // 播放/暂停高度 32·dpi
    DrawPlayPause(L.btnPlay, st.paused, alpha85(on ? Accent() : OffSoft()));

    // 播放/暂停左右竖线：高度同播放/暂停，白色 85%
    const Color navCol = alpha85(on ? Fg() : OffSoft());
    const float sepTop = std::round(row1Mid - iconH * 0.5f);
    m_r2d->rect(Rect{ L.sepPrev.left, sepTop, L.sepPrev.right - L.sepPrev.left, iconH }, navCol);
    m_r2d->rect(Rect{ L.sepNext.left, sepTop, L.sepNext.right - L.sepNext.left, iconH }, navCol);

    // 左右 ◀ / ▶：高度按播放/暂停再上下各收 2px（共 4px），白色 85%，实心三角
    const float navHalfH = iconH * 0.5f - 2.0f * dpi;
    const float navHalfW = base * 0.28f;
    Tri(L.btnPrev, -1, navHalfW, navHalfH, navCol);
    Tri(L.btnNext, +1, navHalfW, navHalfH, navCol);

    const std::string cur = FormatTime(st.pos);
    const std::string tot = st.dur > 0 ? FormatTime(st.dur) : "--:--:--";
    const std::wstring wcur = Utf8ToWide(cur), wtot = Utf8ToWide(tot);
    // 字号与字高不一定严格单调（字体回退会让某几档跳一下）；Compute 已拟合为满行高。
    // 当前时间 / 时间上限：字号按比例收 10px
    const int clockSize = L.clockSize;
    const int textH = m_r2d->text_height(clockSize);
    const float tyTime = std::round((L.timeCur.top + L.timeCur.bottom) * 0.5f - float(textH) * 0.5f);

    TextOutlined(L.timeCur.left, tyTime, wcur, clockSize, alpha85(cFg));
    {
        const float tw = m_r2d->text_width(wtot, clockSize);
        TextOutlined(L.timeTotal.right - tw, tyTime, wtot, clockSize,
                     alpha85(on ? Fg() : OffSoft()));
    }

    // 加速/减速按钮：« 减/加 speed_step（默认 1.0）；符号上下各收 3px（只压高度，不缩比例）；中间倍速数值居中
    {
        // 自制矢量双尖角：字体引号符号天生很小，按行高自绘；上下各收 3px，宽度/粗细不变
        DoubleChevron(L.btnSlow, -1, alpha85(cFg), 3.0f * dpi, 1.0f * dpi);
        DoubleChevron(L.btnFast, +1, alpha85(cFg), 3.0f * dpi, 1.0f * dpi);

        const std::wstring wsol = speed_label(st.speed);
        // 三档：≤0.9 青蓝（慢/冰），0.9~1.1 白（常速），≥1.1 橙（快/火）
        const Color sc = (st.speed >= 1.1 - 1e-6) ? Accent()
                        : (st.speed <= 0.9 + 1e-6) ? Cold() : Fg();
        const Color scol = alpha85(!on ? OffSoft() : sc);
        TextCenter(L.speed, wsol, uiSize, scol);
    }

    // 循环 / 声音（关闭态一律灰，不因状态变色误导）
    // 循环图标按 MDL2 E8EE 的墨迹缩放：字号 30 时墨迹 30×30，与声音 E74F（35×30）同高
    const int loopSize = std::max(1, int(std::lround(iconSize * 0.75f)));
    Icon(L.btnLoop, L"\xE8EE", loopSize,
         alpha85(!on ? OffSoft() : (st.loop ? Fg() : Dim())));
    // 字幕轨道按钮（声音图标左边）：图标 + 当前/总数；无内置字幕时整体灰度
    {
        const Color scol = alpha85(!on ? OffSoft()
                                       : (st.subTotal > 0 ? Fg() : Color{ 150, 150, 150, 200 }));
        const HudRect ir(L.btnSub.left, L.btnSub.top, L.btnSub.left + L.subIconW, L.btnSub.bottom);
        Icon(ir, L"\xE8D2", L.subIconSize, scol);
        std::wstring lab;
        if (st.subTotal <= 0) {
            lab = L"-/0";
        } else {
            lab = st.subCur >= 0 ? std::to_wstring(st.subCur + 1) : std::wstring(L"-");
            lab += L"/" + std::to_wstring(st.subTotal);
        }
        // 图标后紧跟数字（没有空格）；垂直居中
        const int th = m_r2d->text_height(L.subTextSize);
        const float ty = std::round((L.btnSub.top + L.btnSub.bottom - float(th)) * 0.5f);
        TextAt(std::round(ir.right), ty, lab, L.subTextSize, scol);
    }
    // 音轨按钮（字幕按钮右边、声音图标左边）：图标 + 当前/总数；无音频轨时整体灰度
    {
        const Color acol = alpha85(!on ? OffSoft()
                                       : (st.audioTotal > 0 ? Fg() : Color{ 150, 150, 150, 200 }));
        const HudRect ir(L.btnAudio.left, L.btnAudio.top, L.btnAudio.left + L.audioIconW, L.btnAudio.bottom);
        Icon(ir, L"\xE8D6", L.subIconSize, acol);
        std::wstring lab;
        if (st.audioTotal <= 0) {
            lab = L"-/0";
        } else {
            lab = st.audioCur >= 0 ? std::to_wstring(st.audioCur + 1) : std::wstring(L"-");
            lab += L"/" + std::to_wstring(st.audioTotal);
        }
        const int th = m_r2d->text_height(L.subTextSize);
        const float ty = std::round((L.btnAudio.top + L.btnAudio.bottom - float(th)) * 0.5f);
        TextAt(std::round(ir.right), ty, lab, L.subTextSize, acol);
    }
    // 声音图标：不压高，按比例整体缩小 2px
    {
        const std::wstring g = st.muted ? L"\xE74F" : L"\xE767";
        const Color col = alpha85(!on ? OffSoft() : (st.muted ? Dim() : Fg()));
        const int muteSize = std::max(1, iconSize - int(std::lround(2.0f * dpi)));
        const float tw = m_r2d->text_width(g, muteSize, kIconFace);
        const int th = m_r2d->text_height(muteSize, kIconFace);
        const float tx = std::round(L.btnMute.left + (L.btnMute.right - L.btnMute.left - tw) * 0.5f);
        const float ty = std::round(L.btnMute.top + (L.btnMute.bottom - L.btnMute.top - float(th)) * 0.5f);
        TextAt(tx, ty, g, muteSize, col, kIconFace);
    }

    // 声音图标右侧常显音量条：宽 100·dpi；开声白色 85%，静音灰色；底槽淡白
    {
        const HudRect& vb = L.volBar;
        const float bw = std::max(1.0f, vb.right - vb.left);
        const float bh = std::max(1.0f, vb.bottom - vb.top);
        m_r2d->rect(Rect{ vb.left, vb.top, bw, bh },
                    Color{ uint8_t(255), uint8_t(255), uint8_t(255), uint8_t(on ? 45 : 25) });
        const float frac = std::clamp(st.volume / 100.0f, 0.0f, 1.0f);
        const float fw = std::round(bw * frac);
        if (fw > 0.0f) {
            const Color fill = !on ? OffSoft()
                              : st.muted ? Color{ 150, 150, 150, 217 }
                                         : Color{ 255, 255, 255, 217 };
            m_r2d->rect(Rect{ vb.left, vb.top, fw, bh }, fill);
        }
    }
}

    // 居中列表菜单（右键字幕 / 声音按钮共用）：照 mpv console.lua 的 selectable 面板：
//   font_size = 24，line_height = 24 * (1 + gap 0.2) = 28.8，padding = 10，corner_radius = 8，
//   background_alpha = 80（十进制，ASS 透明度 → 不透明度 255-80=175）。
//   高度只由统一行高推导：提示行 1 行 + 空条 0.5 行 + 可见项数 N 行；面板高 = (1.5 + N) * line_height + 上下 padding。
//   可见行数由窗口可用高度推导，超出滚动，不设固定行数/标题高度。
namespace {
constexpr float kMenuFont = 24.0f;
constexpr float kMenuGap = 0.2f;
constexpr float kMenuPad = 10.0f;
constexpr float kMenuCorner = 8.0f;
constexpr int   kMenuBgAlpha = 175;   // mpv background_alpha = 0x50（80）→ 255 - 80
constexpr float kMenuPromptLines = 1.5f;   // 提示行 1 行 + 提示行下 0.5 行空条
constexpr float kOsdRefH = 720.0f;        // mpv scale_factor = osd_height / 720
}

int Hud::MenuRowCapacity(float h, float dpi) {
    const float d = std::max(1.0f, dpi);
    const float u = std::clamp(h / (kOsdRefH * d), 0.6f, 3.5f) * d;
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;
    const float lineH = kMenuFont * (1.0f + kMenuGap) * u;
    const float pad = kMenuPad * u;
    const int cap = (int)std::floor((canvasH - 2.0f * pad) / lineH - kMenuPromptLines);
    return std::max(1, cap);
}

void Hud::DrawMenu(float w, float h, float dpi, const std::wstring& title,
                   const std::vector<std::wstring>& items, int selected, int first, int hover) {
    m_menuPanel = HudRect{};
    m_menuItems.clear();
    m_menuFirstShown = 0;
    if (!m_r2d || items.empty()) return;
    SyncDpi(dpi);
    const float d = std::max(1.0f, dpi);
    float u = std::clamp(h / (kOsdRefH * d), 0.6f, 3.5f) * d;
    float lineH = kMenuFont * (1.0f + kMenuGap) * u;
    float pad = kMenuPad * u;
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;

    const int n = (int)items.size();
    int vis = std::min(n, MenuRowCapacity(h, dpi));
    float ph = (kMenuPromptLines + float(vis)) * lineH + 2.0f * pad;
    if (ph > canvasH) {
        const float fit = canvasH / ph;
        u *= fit; lineH *= fit; pad *= fit;
        ph = canvasH;
    }
    first = std::clamp(first, 0, std::max(0, n - vis));
    m_menuFirstShown = first;

    const int fontSize = std::max(1, int(std::lround(kMenuFont * u)));
    float maxW = m_r2d->text_width(title, fontSize);
    for (const auto& text : items) maxW = std::max(maxW, m_r2d->text_width(text, fontSize));
    const float pw = std::min(w, maxW + 2.0f * pad);

    const float px = std::round((w - pw) * 0.5f);
    const float py = std::round(canvasH * 0.5f - ph * 0.5f);
    m_menuPanel = HudRect(px, py, px + pw, py + ph);
    m_r2d->rrect(Rect{ px, py, pw, ph }, kMenuCorner * u, Color{ 0, 0, 0, kMenuBgAlpha });

    // 提示行占 1 行，下面再留 0.5 行空条；项行统一 lineH。
    TextAt(px + pad, py + pad, title, fontSize, Color{ 255, 255, 255, 255 });
    const float y0 = py + pad + kMenuPromptLines * lineH;
    const int textH = m_r2d->text_height(fontSize);
    const bool hasScroll = n > vis;
    const float rowW = pw - (hasScroll ? pad : 0.0f);   // 有滚动条时行底不盖右侧滚动条区
    for (int vi = 0; vi < vis; ++vi) {
        const int idx = first + vi;
        const float rowTop = y0 + float(vi) * lineH;
        m_menuItems.push_back(HudRect(px, rowTop, px + pw, rowTop + lineH));   // 整行满面板宽度
        const bool isSel = idx == selected;
        const bool isFocus = idx == hover;
        // mpv console selectable：当前选中项 = 白色 20%（&HCC）轻灰底；焦点项 = 白底深字
        if (isSel) {
            m_r2d->rect(Rect{ px, rowTop, rowW, lineH }, Color{ 255, 255, 255, 51 });
        }
        if (isFocus) {
            m_r2d->rect(Rect{ px, rowTop, rowW, lineH }, Color{ 255, 255, 255, 255 });
        }
        const float ty = std::round(rowTop + (lineH - float(textH)) * 0.5f);
        const Color tc = isFocus ? Color{ 34, 34, 34, 255 } : Color{ 255, 255, 255, 255 };
        m_r2d->push_clip(Rect{ px + pad, rowTop, std::max(1.0f, pw - 2.0f * pad), lineH });
        TextAt(px + pad, ty, items[(size_t)idx], fontSize, tc);
        m_r2d->pop_clip();
    }
    // 超出时画右侧滚动条（mpv console：白色实心滑块，无灰色轨道）
    if (hasScroll) {
        const float listH = float(vis) * lineH;
        const float sw = std::max(2.0f * u, pad * 0.5f);
        const float sx = px + pw - pad;
        const float thumbH = std::max(lineH, listH * float(vis) / float(n));
        const float ty = y0 + (listH - thumbH) * (float(first) / float(std::max(1, n - vis)));
        m_r2d->rect(Rect{ sx, std::round(ty), sw, std::round(thumbH) }, Color{ 255, 255, 255, 255 });
    }
}

int Hud::MenuHit(float x, float y) const {
    if (m_menuPanel.right <= m_menuPanel.left) return -1;
    if (x < m_menuPanel.left || x > m_menuPanel.right || y < m_menuPanel.top || y > m_menuPanel.bottom)
        return -1;
    for (int i = 0; i < (int)m_menuItems.size(); ++i) {
        const HudRect& r = m_menuItems[(size_t)i];
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom)
            return m_menuFirstShown + i;
    }
    return -2;
}

// ================================================================ F2 设置面板
// 面板居中、可滚动；行分 Header / Toggle / Slider / Number / Color / Select。
// 鼠标命中区在这里记录，App 负责事件与值应用；面板开着时 App 注入所有鼠标事件，不向画面/底栏透传。
// 行高/标题/提示/画布留白的唯一来源：容量计算与绘制共用，避免两处漂移。
namespace {
constexpr float kSetLineH = 36.0f;
constexpr float kSetTitleH = 52.0f;
constexpr float kSetFooterH = 30.0f;
constexpr float kSetCanvasPad = 24.0f;
constexpr float kSetPad = 18.0f;
constexpr float kSetCtrlW = 320.0f;
// 同 DrawMenu 的 mpv scale_factor：u = clamp(h/(720*dpi), 0.6, 3.5) * dpi，720p 基准随窗口等比缩放
float SetScale(float h, float dpi) {
    const float d = std::max(1.0f, dpi);
    return std::clamp(h / (720.0f * d), 0.6f, 3.5f) * d;
}
}
int Hud::SettingsRowCapacity(float h, float dpi) {
    const float d = std::max(1.0f, dpi);
    const float u = SetScale(h, d);
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;   // 同 DrawMenu：只在底栏上方区域里排
    const float lineH = kSetLineH * u;
    const float chrome = (kSetTitleH + kSetFooterH) * u;   // 标题栏 + 底部提示
    return std::max(1, (int)std::floor((canvasH - kSetCanvasPad * u - chrome) / lineH));
}

void Hud::DrawSettings(float w, float h, float dpi, const std::vector<HudSetRow>& rows,
                       int first, int hotId, SetPart hotPart, int dragId, int focusId, bool showFocus) {
    std::vector<SetWidget> widgets;
    int editPubId = -1;
    float editPubX = 0;
    std::vector<float> cumPub;
    if (!m_r2d || rows.empty()) {
        std::lock_guard<std::mutex> lk(m_hitMx);
        m_setPanel = HudRect{};
        m_setWidgets.clear();
        m_editPubId = -1;
        m_editCum.clear();
        return;
    }
    SyncDpi(dpi);
    const float d = std::max(1.0f, dpi);
    const float u = SetScale(h, d);   // 同 DrawMenu：随窗口高度等比缩放（720p 基准）
    const float pad = kSetPad * u;
    const float titleH = kSetTitleH * u;
    const float footerH = kSetFooterH * u;
    const float lineH = kSetLineH * u;
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;
    const int vis = std::min((int)rows.size(), SettingsRowCapacity(h, dpi));

    const int titleFs = std::max(1, (int)std::lround(27.0f * u));
    const int hintFs = std::max(1, (int)std::lround(13.0f * u));
    const int rowFs = std::max(1, (int)std::lround(22.0f * u));
    const int noteFs = std::max(1, (int)std::lround(15.0f * u));
    const int headerFs = std::max(1, (int)std::lround(16.0f * u));
    const int valFs = std::max(1, (int)std::lround(17.0f * u));
    const int footFs = std::max(1, (int)std::lround(12.0f * u));

    // 内容自适应宽度（同列表面板按内容定宽）：左列=标签+备注，右列=控件列，夹在窗口宽度内
    float labelW = 0.0f;
    for (const HudSetRow& row : rows) {
        if (row.kind == HudSetKind::Header) continue;
        float rw = m_r2d->text_width(row.text, rowFs);
        if (!row.note.empty()) rw += 10.0f * u + m_r2d->text_width(row.note, noteFs);
        labelW = std::max(labelW, rw);
    }
    const float ctrlW = kSetCtrlW * u;
    const float minW = 460.0f * u;
    const float maxW = std::max(240.0f * u, w - 16.0f * u);
    const float pw = std::clamp(pad * 2.0f + labelW + 28.0f * u + ctrlW, std::min(minW, maxW), maxW);
    const float ph = titleH + float(vis) * lineH + footerH;
    const float px = std::round((w - pw) * 0.5f);
    const float py = std::round((canvasH - ph) * 0.5f);
    const HudRect panelRect(px, py, px + pw, py + ph);
    m_r2d->rrect(Rect{ px, py, pw, ph }, 10.0f * u, Color{ 0, 0, 0, 205 });
    m_r2d->rring(Rect{ px, py, pw, ph }, 10.0f * u, std::max(1.0f, d), Color{ 255, 255, 255, 34 });

    TextAt(px + pad, py + std::round((titleH - float(m_r2d->text_height(titleFs))) * 0.5f),
           L"设置", titleFs, Color{ 255, 255, 255, 255 });
    // 标题栏最右：关闭 X（与 F1 完全同款：Segoe MDL2 \xE8BB 白字；命中 id 0，App 点击即 CloseSettings）
    const float closeSz = titleFs * 1.2f;
    const HudRect closeR(px + pw - pad - closeSz, std::round(py + (titleH - closeSz) * 0.5f),
                         px + pw - pad, std::round(py + (titleH + closeSz) * 0.5f));
    Icon(closeR, L"\xE8BB", titleFs, Color{ 255, 255, 255, 255 });
    // 关闭 X 左侧：重置按钮（点击把所有 F2 设置恢复默认）
    const std::wstring resetLbl = L"重置";
    const int resetFs = std::max(1, (int)std::lround(19.0f * u));
    const float resetTW = m_r2d->text_width(resetLbl, resetFs);
    const HudRect resetR(closeR.left - 12.0f * u - resetTW - 20.0f * u, closeR.top,
                         closeR.left - 12.0f * u, closeR.bottom);
    const bool resetHot = hotId == kSetResetId;
    if (resetHot) {
        m_r2d->rrect(Rect{ resetR.left, resetR.top, resetR.right - resetR.left,
                           resetR.bottom - resetR.top }, 5.0f * u, Color{ 255, 255, 255, 36 });
    }
    TextCenter(resetR, resetLbl, resetFs,
               resetHot ? Color{ 255, 255, 255, 255 } : Color{ 255, 255, 255, 215 });
    {
        const float rth = float(m_r2d->text_height(hintFs));
        const std::wstring hint = L"F2 / Esc 关闭    ↑↓ 选择  ←→ 调整";
        const float hintW = m_r2d->text_width(hint, hintFs);
        TextAt(resetR.left - 12.0f * u - hintW,
               py + std::round((titleH - rth) * 0.5f),
               hint, hintFs, Color{ 255, 255, 255, 130 });
    }
    const float lineTh = std::max(1.0f, d);
    m_r2d->rect(Rect{ px + pad, std::round(py + titleH - lineTh), pw - 2.0f * pad, lineTh },
                Color{ 255, 255, 255, 24 });

    first = std::clamp(first, 0, std::max(0, (int)rows.size() - vis));
    const float listTop = py + titleH;
    const bool hasScroll = (int)rows.size() > vis;
    const float rowRight = px + pw - (hasScroll ? pad + 8.0f * u : pad);
    const float cxLabel = px + pad;
    const float cxCtrl = px + pw - pad - ctrlW;
    const float fieldH = 24.0f * u;

    auto fieldText = [&](const HudRect& f, const HudSetRow& row, const std::wstring& s) {
        const bool editing = row.editing;
        const bool invalid = row.invalid;
        const float tx = f.left + 8.0f * u;
        m_r2d->push_clip(Rect{ f.left + 4.0f * u, f.top, std::max(1.0f, f.right - f.left - 8.0f * u),
                               f.bottom - f.top });
        const Color tc = invalid ? Color{ 255, 110, 110, 255 } : Color{ 255, 255, 255, 235 };
        const float th = float(m_r2d->text_height(valFs));
        const float ty = std::round(f.top + (f.bottom - f.top - th) * 0.5f);
        int caret = (int)s.size();
        int selLo = 0, selHi = 0;
        if (editing) {
            const int n = (int)s.size();
            caret = std::clamp(row.editCaret, 0, n);
            selLo = std::clamp(std::min(row.editSelA, row.editSelB), 0, n);
            selHi = std::clamp(std::max(row.editSelA, row.editSelB), 0, n);
            std::vector<float> cum((size_t)n + 1, 0.0f);
            for (int i = 1; i <= n; ++i)
                cum[(size_t)i] = m_r2d->text_width(s.substr(0, (size_t)i), valFs);
            // 选区：Windows 标准选中蓝 (#0078D7)
            if (selHi > selLo) {
                const float x0 = tx + cum[(size_t)selLo];
                const float x1 = tx + cum[(size_t)selHi];
                m_r2d->rect(Rect{ std::round(x0), ty, std::max(1.0f, std::round(x1 - x0)), th },
                            Color{ 0, 120, 215, 255 });
            }
            editPubId = row.id;
            editPubX = tx;
            cumPub = std::move(cum);
            TextAt(tx, ty, s, valFs, tc);
            // 插入光标（按实际字符位置绘制，不再把 "|" 拼到文本尾部）
            if (selHi <= selLo) {
                const float cx = std::round(tx + cumPub[(size_t)caret]);
                const float cw = std::max(1.0f, 1.5f * d);
                m_r2d->rect(Rect{ cx, ty, cw, th }, Color{ 255, 255, 255, 235 });
            }
        } else {
            TextAt(tx, ty, s, valFs, tc);
        }
        m_r2d->pop_clip();
    };
    // 输入框通用外观（ImGui FrameBg/FramedBorder）：静置 白16 + 白42 边；悬停 白32 + 白110 边；编辑 白46 + 白235 边
    auto fieldBg = [&](const HudRect& f, bool hot, bool editing, bool invalid) {
        Color bg = Color{ 255, 255, 255, 16 };
        if (editing) bg = Color{ 255, 255, 255, 46 };
        else if (hot) bg = Color{ 255, 255, 255, 32 };
        Color bd = Color{ 255, 255, 255, 42 };
        if (editing) bd = Color{ 255, 255, 255, 235 };
        else if (invalid) bd = Color{ 255, 110, 110, 220 };
        else if (hot) bd = Color{ 255, 255, 255, 110 };
        const float rad = 5.0f * u;
        m_r2d->rrect(Rect{ f.left, f.top, f.right - f.left, f.bottom - f.top }, rad, bg);
        m_r2d->rring(Rect{ f.left, f.top, f.right - f.left, f.bottom - f.top }, rad, lineTh, bd);
    };
    auto addHit = [&](int id, SetPart part, const HudRect& r) {
        if (r.right > r.left && r.bottom > r.top) widgets.push_back(SetWidget{ id, part, r });
    };
    addHit(0, SetPart::Control, closeR);   // 关闭按钮（id 0 保留给标题栏 X）
    addHit(kSetResetId, SetPart::Control, resetR);   // 恢复默认

    for (int vi = 0; vi < vis; ++vi) {
        const int idx = first + vi;
        if (idx < 0 || idx >= (int)rows.size()) break;
        const HudSetRow& row = rows[(size_t)idx];
        const float top = listTop + float(vi) * lineH;
        const float cy = top + lineH * 0.5f;
        if (row.kind == HudSetKind::Header) {
            const float th = float(m_r2d->text_height(headerFs));
            const float hy = std::round(cy - th * 0.5f);
            TextAt(cxLabel, hy, row.text, headerFs, Color{ 255, 255, 255, 185 });
            const float lw = m_r2d->text_width(row.text, headerFs);
            const float lx = cxLabel + lw + 12.0f * u;
            if (lx < rowRight)
                m_r2d->rect(Rect{ lx, std::round(cy - lineTh * 0.5f), rowRight - lx, lineTh },
                            Color{ 255, 255, 255, 22 });
            continue;
        }
        const float th = float(m_r2d->text_height(rowFs));
        const float ty = std::round(cy - th * 0.5f);
        // 键盘焦点条（只有键盘操作过才显示；鼠标悬停时只亮控件本身，不出现整行静选）
        if (showFocus && row.id == focusId) {
            const float bw = rowRight - (px + 6.0f * u);
            if (bw > 0.0f)
                m_r2d->rrect(Rect{ px + 6.0f * u, top + 3.0f * u, bw, lineH - 6.0f * u }, 6.0f * u,
                             Color{ 255, 255, 255, 26 });
        }
        TextAt(cxLabel, ty, row.text, rowFs, Color{ 255, 255, 255, 232 });
        if (!row.note.empty()) {
            const float lw = m_r2d->text_width(row.text, rowFs);
            const float nh = float(m_r2d->text_height(noteFs));
            TextAt(cxLabel + lw + 10.0f * u, std::round(cy - nh * 0.5f), row.note, noteFs,
                   Color{ 255, 255, 255, 115 });
        }
        const bool hotC = row.id == hotId && hotPart == SetPart::Control;
        const bool hotS = row.id == hotId && hotPart == SetPart::Slider;
        const bool hotF = row.id == hotId && hotPart == SetPart::Field;

        switch (row.kind) {
        case HudSetKind::Toggle: {
            const float sw = 46.0f * u, sh = 24.0f * u;
            const HudRect sr(cxCtrl, std::round(cy - sh * 0.5f), cxCtrl + sw, std::round(cy + sh * 0.5f));
            m_r2d->rrect(Rect{ sr.left, sr.top, sw, sh }, sh * 0.5f,
                         row.on ? Color{ 255, 255, 255, 228 } : Color{ 255, 255, 255, 42 });
            if (hotC) {
                m_r2d->rring(Rect{ sr.left - 3.0f * u, sr.top - 3.0f * u, sw + 6.0f * u, sh + 6.0f * u },
                             (sh + 6.0f * u) * 0.5f, lineTh, Color{ 255, 255, 255, 130 });
            }
            const float ks = 18.0f * u;
            const float kx = row.on ? sr.right - ks - 3.0f * u : sr.left + 3.0f * u;
            Color kc = Color{ 255, 255, 255, 240 };
            if (row.on) kc = Color{ 24, 24, 24, 255 };   // 开：白轨 + 深色钮，对比清楚
            m_r2d->rrect(Rect{ std::round(kx), std::round(cy - ks * 0.5f), ks, ks }, ks * 0.5f, kc);
            const wchar_t* st = row.on ? L"开" : L"关";
            TextAt(sr.right + 10.0f * u, ty, st, rowFs,
                   row.on ? Color{ 255, 255, 255, 235 } : Color{ 255, 255, 255, 140 });
            const float stateW = m_r2d->text_width(st, rowFs);
            addHit(row.id, SetPart::Control,
                   HudRect(sr.left - 4.0f * u, std::round(cy - 15.0f * u),
                           sr.right + 10.0f * u + stateW + 4.0f * u, std::round(cy + 15.0f * u)));
            break;
        }
        case HudSetKind::Slider: {
            const float sliderW = 190.0f * u;
            const HudRect box(cxCtrl, std::round(cy - fieldH * 0.5f), cxCtrl + sliderW,
                              std::round(cy + fieldH * 0.5f));
            const bool act = dragId == row.id;
            m_r2d->rrect(Rect{ box.left, box.top, box.right - box.left, box.bottom - box.top }, 5.0f * u,
                         act ? Color{ 255, 255, 255, 46 }
                             : hotS ? Color{ 255, 255, 255, 30 } : Color{ 255, 255, 255, 16 });
            Color bd = Color{ 255, 255, 255, 42 };
            if (act) bd = Color{ 255, 255, 255, 160 };
            else if (hotS) bd = Color{ 255, 255, 255, 110 };
            m_r2d->rring(Rect{ box.left, box.top, box.right - box.left, box.bottom - box.top }, 5.0f * u,
                         lineTh, bd);
            const float bw = box.right - box.left;
            m_r2d->rrect(Rect{ box.left, std::round(cy - 3.0f * u), bw, 6.0f * u }, 3.0f * u,
                         Color{ 255, 255, 255, 46 });
            const float fx = box.left + std::clamp(row.norm, 0.0f, 1.0f) * bw;
            if (fx > box.left) {
                m_r2d->rrect(Rect{ box.left, std::round(cy - 3.0f * u), fx - box.left, 6.0f * u }, 3.0f * u,
                             Color{ 255, 255, 255, 228 });
            }
            const float kw = 10.0f * u, kh = 18.0f * u;
            const float kx = std::clamp(fx - kw * 0.5f, box.left, box.right - kw);
            m_r2d->rrect(Rect{ std::round(kx), std::round(cy - kh * 0.5f), kw, kh }, 3.0f * u,
                         Color{ 255, 255, 255, 255 });
            m_r2d->rring(Rect{ std::round(kx), std::round(cy - kh * 0.5f), kw, kh }, 3.0f * u, lineTh,
                         Color{ 0, 0, 0, 150 });
            const HudRect f(cxCtrl + sliderW + 10.0f * u, std::round(cy - fieldH * 0.5f),
                            cxCtrl + sliderW + 10.0f * u + 80.0f * u, std::round(cy + fieldH * 0.5f));
            fieldBg(f, hotF, row.editing, row.invalid);
            fieldText(f, row, row.editing ? row.edit : row.value);
            addHit(row.id, SetPart::Slider, box);
            addHit(row.id, SetPart::Field, f);
            break;
        }
        case HudSetKind::Number: {
            const float fw = 140.0f * u;
            const HudRect f(cxCtrl, std::round(cy - fieldH * 0.5f), cxCtrl + fw,
                            std::round(cy + fieldH * 0.5f));
            fieldBg(f, hotF, row.editing, row.invalid);
            fieldText(f, row, row.editing ? row.edit : row.value);
            addHit(row.id, SetPart::Field, f);
            break;
        }
        case HudSetKind::Color: {
            const float sw2 = 44.0f * u;
            const HudRect swR(cxCtrl, std::round(cy - fieldH * 0.5f), cxCtrl + sw2,
                              std::round(cy + fieldH * 0.5f));
            m_r2d->rrect(Rect{ swR.left, swR.top, sw2, fieldH }, 5.0f * u, row.swatch);
            m_r2d->rring(Rect{ swR.left, swR.top, sw2, fieldH }, 5.0f * u, lineTh,
                         hotC ? Color{ 255, 255, 255, 210 } : Color{ 255, 255, 255, 70 });
            const HudRect f(swR.right + 10.0f * u, std::round(cy - fieldH * 0.5f),
                            swR.right + 10.0f * u + 160.0f * u, std::round(cy + fieldH * 0.5f));
            fieldBg(f, hotF, row.editing, row.invalid);
            fieldText(f, row, row.editing ? row.edit : row.value);
            addHit(row.id, SetPart::Field, f);
            addHit(row.id, SetPart::Control, swR);   // 点色块 → Control → 自绘拾色器
            break;
        }
        case HudSetKind::Select: {
            const float fw = 250.0f * u;
            const HudRect f(cxCtrl, std::round(cy - fieldH * 0.5f), cxCtrl + fw,
                            std::round(cy + fieldH * 0.5f));
            fieldBg(f, hotC, false, false);
            m_r2d->push_clip(Rect{ f.left + 6.0f * u, f.top, std::max(1.0f, f.right - f.left - 30.0f * u),
                                   f.bottom - f.top });
            const float fth = float(m_r2d->text_height(valFs));
            TextAt(f.left + 9.0f * u, std::round(cy - fth * 0.5f), row.value, valFs,
                   Color{ 255, 255, 255, 235 });
            m_r2d->pop_clip();
            const std::wstring arrow = L"›";
            const float aw = m_r2d->text_width(arrow, valFs);
            TextAt(f.right - 9.0f * u - aw, std::round(cy - fth * 0.5f), arrow, valFs,
                   Color{ 255, 255, 255, 150 });
            addHit(row.id, SetPart::Control, f);
            break;
        }
        default: break;
        }
    }

    if (hasScroll) {
        const float listH = float(vis) * lineH;
        const float sw = std::max(3.0f * u, 2.0f * d);
        const float sx = px + pw - pad * 0.45f;
        const float thumbH = std::max(lineH, listH * float(vis) / float(rows.size()));
        const int maxFirst = std::max(1, (int)rows.size() - vis);
        const float sy = listTop + (listH - thumbH) * (float(first) / float(maxFirst));
        m_r2d->rrect(Rect{ sx, std::round(sy), sw, std::round(thumbH) }, sw * 0.5f,
                     Color{ 255, 255, 255, 235 });
    }
    const float footY = py + ph - footerH;
    m_r2d->rect(Rect{ px + pad, std::round(footY), pw - 2.0f * pad, lineTh },
                Color{ 255, 255, 255, 18 });
    const std::wstring foot = L"点控件调整；颜色填 #RRGGBB；点框输入；←→ 微调；改动即时生效，关程序写回 ini";
    const float fth2 = float(m_r2d->text_height(footFs));
    TextAt(px + pad, std::round(footY + (footerH - fth2) * 0.5f), foot, footFs,
           Color{ 255, 255, 255, 105 });
    // 绘制完成后一次性加锁发布命中表（UI 线程只读快照，不会撞上 vector 重建）
    std::lock_guard<std::mutex> lk(m_hitMx);
    m_setPanel = panelRect;
    m_setWidgets = std::move(widgets);
    m_editPubId = editPubId;
    m_editPubLen = (int)(cumPub.empty() ? 0 : cumPub.size() - 1);
    m_editPubX = editPubX;
    m_editCum = std::move(cumPub);
}

bool Hud::SettingsHit(float x, float y, int& id, SetPart& part) const {
    std::lock_guard<std::mutex> lk(m_hitMx);
    for (const SetWidget& w : m_setWidgets) {
        const HudRect& r = w.r;
        if (r.right > r.left && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) {
            id = w.id;
            part = w.part;
            return true;
        }
    }
    return false;
}

bool Hud::SettingsSliderRect(int id, HudRect& out) const {
    std::lock_guard<std::mutex> lk(m_hitMx);
    for (const SetWidget& w : m_setWidgets) {
        if (w.id == id && w.part == SetPart::Slider) { out = w.r; return true; }
    }
    return false;
}

bool Hud::SettingsEditCaretAt(float x, int expectLen, int& idx) const {
    std::lock_guard<std::mutex> lk(m_hitMx);
    if (m_editPubId < 0 || m_editCum.size() < 2 || m_editPubLen != expectLen) return false;
    const int n = (int)m_editCum.size() - 1;
    const float rel = x - m_editPubX;
    if (rel <= 0.0f) { idx = 0; return true; }
    if (rel >= m_editCum.back()) { idx = n; return true; }
    for (int i = 0; i < n; ++i) {
        if (rel < (m_editCum[(size_t)i] + m_editCum[(size_t)i + 1]) * 0.5f) { idx = i; return true; }
    }
    idx = n;
    return true;
}

// ================================================================ F2 Select 下拉列表
// 锚在对应 Select 控件框下方（放不下自动翻到上方），黑 205 + 白 34 环 + 圆角 6u，
// 选中项轻灰白 51（mpv console selectable），悬停项白底深字；超出最大可见行时以悬停项为中心开窗。
void Hud::DrawSelectDropdown(float w, float h, float dpi, int id,
                             const std::vector<std::wstring>& items, int selected, int hover) {
    std::vector<HudRect> itemRects;
    HudRect panel{};
    HudRect anchor{};
    int first = 0;
    {
        std::lock_guard<std::mutex> lk(m_hitMx);
        for (const SetWidget& sw : m_setWidgets) {
            if (sw.id == id && sw.part == SetPart::Control) { anchor = sw.r; break; }
        }
    }
    auto publish = [&]() {
        std::lock_guard<std::mutex> lk(m_hitMx);
        m_dropPanel = panel;
        m_dropItems = std::move(itemRects);
        m_dropFirst = first;
    };
    if (!m_r2d || items.empty() || anchor.right <= anchor.left) {
        publish();
        return;
    }
    const float d = std::max(1.0f, dpi);
    const float u = SetScale(h, d);
    const int fontFs = std::max(1, (int)std::lround(19.0f * u));
    const float rowH = 32.0f * u;
    const float pad = 8.0f * u;
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;
    const int n = (int)items.size();
    int maxRows = std::max(1, (int)std::floor((canvasH - 16.0f * u) / rowH));
    maxRows = std::min(maxRows, 12);
    if (n > maxRows) {
        const int focus = hover >= 0 ? hover : (selected >= 0 ? selected : 0);
        first = std::clamp(focus - maxRows / 2, 0, n - maxRows);
    }
    const int nshow = std::min(n - first, maxRows);
    float maxTW = 0.0f;
    for (int i = first; i < first + nshow; ++i)
        maxTW = std::max(maxTW, m_r2d->text_width(items[(size_t)i], fontFs));
    const float minW = anchor.right - anchor.left;
    float pw = std::min(std::max(minW, maxTW + 32.0f * u), std::max(80.0f * u, w - 16.0f * u));
    pw = std::max(pw, 120.0f * u);
    const float ph = float(nshow) * rowH + 2.0f * pad;
    const float px = std::clamp(anchor.left, 8.0f * u, std::max(8.0f * u, w - 8.0f * u - pw));
    float py = anchor.bottom + 4.0f * u;
    if (py + ph > canvasH) {
        const float above = anchor.top - 4.0f * u - ph;
        py = above >= 0.0f ? above : std::clamp(canvasH - ph, 0.0f, std::max(0.0f, canvasH - ph));
    }
    panel = HudRect(px, py, px + pw, py + ph);
    m_r2d->rrect(Rect{ px, py, pw, ph }, 6.0f * u, Color{ 0, 0, 0, 205 });
    m_r2d->rring(Rect{ px, py, pw, ph }, 6.0f * u, std::max(1.0f, d), Color{ 255, 255, 255, 34 });
    const float th = float(m_r2d->text_height(fontFs));
    const float y0 = py + pad;
    for (int vi = 0; vi < nshow; ++vi) {
        const int idx = first + vi;
        const float top = y0 + float(vi) * rowH;
        itemRects.push_back(HudRect(px, top, px + pw, top + rowH));
        if (idx == selected)
            m_r2d->rect(Rect{ px, top, pw, rowH }, Color{ 255, 255, 255, 51 });
        const bool isH = idx == hover;
        if (isH)
            m_r2d->rrect(Rect{ px + 2.0f * u, top + 1.0f * u, pw - 4.0f * u, rowH - 2.0f * u }, 4.0f * u,
                         Color{ 255, 255, 255, 235 });
        const Color tc = isH ? Color{ 24, 24, 24, 255 } : Color{ 255, 255, 255, 235 };
        m_r2d->push_clip(Rect{ px + 8.0f * u, top, std::max(1.0f, pw - 16.0f * u), rowH });
        TextAt(px + 12.0f * u, std::round(top + (rowH - th) * 0.5f), items[(size_t)idx], fontFs, tc);
        m_r2d->pop_clip();
    }
    publish();
}

int Hud::SelectDropHit(float x, float y) const {
    std::lock_guard<std::mutex> lk(m_hitMx);
    if (m_dropPanel.right <= m_dropPanel.left) return -1;
    if (x < m_dropPanel.left || x > m_dropPanel.right || y < m_dropPanel.top || y > m_dropPanel.bottom)
        return -1;
    for (int i = 0; i < (int)m_dropItems.size(); ++i) {
        const HudRect& r = m_dropItems[(size_t)i];
        if (x >= r.left && x <= r.right && y >= r.top && y <= r.bottom) return m_dropFirst + i;
    }
    return -2;
}

// ================================================================ 强调色拾色器（F2 色块弹出）
// 视觉同 DrawSettings：黑底 alpha 205 + 白 34 描边 + 圆角 8·s + 纯白文字（不吃主题色）；
// 几何结构参考 ReactOS/Wine comdlg32 colordlg.c：左侧 SV 方块（逐格实色填充，48 格里取 40×30）、
// 右侧垂直色相条、48 色预设表（predefcolors）、16 自定义槽、“加入自定义”。
// 整体按可用空间等比缩（同 F1 的 k 思路），保证小窗口也能完整落在底栏上方中央。
namespace {
// ReactOS predefcolors[6][8] 转成 0xRRGGBB（COLORREF 是 0x00BBGGRR）
const uint32_t kPickerPresetColors[48] = {
    0xFF8080u, 0xFFFF80u, 0x80FF80u, 0x00FF80u, 0x80FFFFu, 0x0080FFu, 0xFF80C0u, 0xFF80FFu,
    0xFF0000u, 0xFFFF00u, 0x80FF00u, 0x00FF40u, 0x00FFFFu, 0x0080C0u, 0x8080C0u, 0xFF00FFu,
    0x804040u, 0xFF8040u, 0x00FF00u, 0x008080u, 0x004080u, 0x8080FFu, 0x800040u, 0xFF0080u,
    0x800000u, 0xFF8000u, 0x008000u, 0x008040u, 0x0000FFu, 0x0000A0u, 0x800080u, 0x8000FFu,
    0x400000u, 0x804000u, 0x004000u, 0x004040u, 0x000080u, 0x000040u, 0x400040u, 0x400080u,
    0x000000u, 0x808000u, 0x808040u, 0x808080u, 0x408080u, 0xC0C0C0u, 0x400040u, 0xFFFFFFu,
};
inline Color RgbColor(uint32_t rgb, uint8_t a = 255) {
    return Color{ uint8_t((rgb >> 16) & 0xFF), uint8_t((rgb >> 8) & 0xFF), uint8_t(rgb & 0xFF), a };
}
}   // namespace

uint32_t Hud::PickerPreset(int idx) { return (idx >= 0 && idx < 48) ? kPickerPresetColors[idx] : 0u; }

void Hud::DrawPicker(float w, float h, float dpi, const HudPicker& pk) {
    m_pickPanel = m_pickSv = m_pickHue = HudRect{};
    m_pickHits.clear();
    if (!m_r2d) return;
    SyncDpi(dpi);
    const float d = std::max(1.0f, dpi);
    const float canvasH = h > 100.0f * d ? h - 100.0f * d : h;   // 同 DrawSettings/DrawMenu

    // 基准板 620×498（单位 1 = 1 逻辑像素），按窗口/画布放不下就整体等比缩
    const float baseW = 620.0f, baseH = 498.0f;
    float k = 1.0f;
    if (w > 0.0f && baseW * d > w - 16.0f * d) k = std::min(k, (w - 16.0f * d) / (baseW * d));
    if (canvasH > 16.0f * d && baseH * d > canvasH - 16.0f * d) k = std::min(k, (canvasH - 16.0f * d) / (baseH * d));
    k = std::max(k, 0.35f);
    const float s = d * k;   // 1 基准单位

    const float pw = baseW * s, ph = baseH * s;
    const float px = std::round((w - pw) * 0.5f);
    const float py = std::round((canvasH - ph) * 0.5f);
    m_pickPanel = HudRect(px, py, px + pw, py + ph);
    m_r2d->rrect(Rect{ px, py, pw, ph }, 8.0f * s, Color{ 0, 0, 0, 205 });
    m_r2d->rring(Rect{ px, py, pw, ph }, 8.0f * s, std::max(1.0f, s), Color{ 255, 255, 255, 34 });

    const float pad = 14.0f * s;
    const float titleH = 44.0f * s;
    auto fs = [&](float v) { return std::max(1, (int)std::lround(v * s)); };
    const int titleFs = fs(24.0f);
    TextAt(px + pad, py + std::round((titleH - float(m_r2d->text_height(titleFs))) * 0.5f),
           L"强调色", titleFs, Color{ 255, 255, 255, 255 });
    {
        const int hfs = fs(14.0f);
        const std::wstring hint = L"拖色块/色相条选色  ·  Enter 确定  ·  Esc 取消";
        const float hw = m_r2d->text_width(hint, hfs);
        TextAt(px + pw - pad - hw, py + std::round((titleH - float(m_r2d->text_height(hfs))) * 0.5f),
               hint, hfs, Color{ 255, 255, 255, 140 });
    }

    const float top = py + titleH;
    const float svSize = 210.0f * s;
    const float hueW = 22.0f * s, hueGap = 10.0f * s;
    m_pickSv = HudRect(px + pad, top, px + pad + svSize, top + svSize);
    m_pickHue = HudRect(m_pickSv.right + hueGap, top, m_pickSv.right + hueGap + hueW, top + svSize);

    // SVG: 逐格实色（40×30），x = 饱和度，y = 明度（上亮下暗）
    {
        const int NX = 40, NY = 30;
        const float cw = svSize / float(NX), ch = svSize / float(NY);
        for (int iy = 0; iy < NY; ++iy) {
            const float v = 1.0f - (float(iy) + 0.5f) / float(NY);
            const float y = m_pickSv.top + float(iy) * ch;
            for (int ix = 0; ix < NX; ++ix) {
                const float st = (float(ix) + 0.5f) / float(NX);
                const uint32_t rgb = HsvToRgb(pk.hue, st, v);
                m_r2d->rect(Rect{ m_pickSv.left + float(ix) * cw, y, cw + 0.5f, ch + 0.5f },
                            RgbColor(rgb));
            }
        }
        m_r2d->rring(Rect{ m_pickSv.left, m_pickSv.top, svSize, svSize }, 3.0f * s,
                     std::max(1.0f, s), Color{ 255, 255, 255, 70 });
        // 选中标记：黑圈 + 白圈（内白外黑，深浅背景都看得见）
        const float mx = m_pickSv.left + std::clamp(pk.sat, 0.0f, 1.0f) * svSize;
        const float my = m_pickSv.top + (1.0f - std::clamp(pk.val, 0.0f, 1.0f)) * svSize;
        const float r1 = 6.0f * s, r2 = 4.0f * s;
        m_r2d->rring(Rect{ mx - r1, my - r1, r1 * 2, r1 * 2 }, r1, std::max(1.0f, 1.8f * s), Color{ 0, 0, 0, 200 });
        m_r2d->rring(Rect{ mx - r2, my - r2, r2 * 2, r2 * 2 }, r2, std::max(1.0f, 1.6f * s), Color{ 255, 255, 255, 245 });
    }
    // 色相条：上 0°（红）→ 下 360°
    {
        const int NB = 48;
        const float bh = svSize / float(NB);
        for (int i = 0; i < NB; ++i) {
            const uint32_t rgb = HsvToRgb((float(i) + 0.5f) / float(NB) * 360.0f, 1.0f, 1.0f);
            m_r2d->rect(Rect{ m_pickHue.left, m_pickHue.top + float(i) * bh, hueW, bh + 0.5f }, RgbColor(rgb));
        }
        m_r2d->rring(Rect{ m_pickHue.left, m_pickHue.top, hueW, svSize }, 3.0f * s,
                     std::max(1.0f, s), Color{ 255, 255, 255, 60 });
        const float hy = m_pickHue.top + std::clamp(pk.hue / 360.0f, 0.0f, 1.0f) * svSize;
        m_r2d->rrect(Rect{ m_pickHue.left - 2.0f * s, hy - 3.0f * s, hueW + 4.0f * s, 6.0f * s },
                     3.0f * s, Color{ 255, 255, 255, 245 });
        m_r2d->rring(Rect{ m_pickHue.left - 2.0f * s, hy - 3.0f * s, hueW + 4.0f * s, 6.0f * s },
                     3.0f * s, std::max(1.0f, s), Color{ 0, 0, 0, 190 });
    }

    // 右侧：当前色预览、hex、原色、加入自定义
    const float rx = m_pickHue.right + 22.0f * s;
    const float rw = px + pw - pad - rx;
    {
        const float pvH = 62.0f * s;
        m_r2d->rrect(Rect{ rx, top, rw, pvH }, 4.0f * s, RgbColor(pk.rgb));
        m_r2d->rring(Rect{ rx, top, rw, pvH }, 4.0f * s, std::max(1.0f, s), Color{ 255, 255, 255, 80 });
        wchar_t hex[16];
        swprintf(hex, 16, L"#%02X%02X%02X", (pk.rgb >> 16) & 0xFF, (pk.rgb >> 8) & 0xFF, pk.rgb & 0xFF);
        const int hexFs = fs(21.0f);
        const float hy = top + pvH + 8.0f * s;
        TextAt(rx, hy, hex, hexFs, Color{ 255, 255, 255, 245 });
        wchar_t ohex[32];
        swprintf(ohex, 32, L"原 #%02X%02X%02X", (pk.origRgb >> 16) & 0xFF, (pk.origRgb >> 8) & 0xFF,
                 pk.origRgb & 0xFF);
        const int ofs = fs(13.0f);
        const float ow = m_r2d->text_width(ohex, ofs);
        TextAt(rx + rw - ow, hy + float(m_r2d->text_height(hexFs) - m_r2d->text_height(ofs)) * 0.6f,
               ohex, ofs, Color{ 255, 255, 255, 140 });

        const float addY = hy + float(m_r2d->text_height(hexFs)) + 10.0f * s;
        const HudRect addR(rx, addY, rx + rw, addY + 32.0f * s);
        m_r2d->rrect(Rect{ addR.left, addR.top, addR.right - addR.left, addR.bottom - addR.top },
                     4.0f * s, Color{ 255, 255, 255, 28 });
        m_r2d->rring(Rect{ addR.left, addR.top, addR.right - addR.left, addR.bottom - addR.top },
                     4.0f * s, std::max(1.0f, s), Color{ 255, 255, 255, 45 });
        TextCenter(addR, L"加入自定义", fs(16.0f), Color{ 255, 255, 255, 235 });
        m_pickHits.push_back(PickHit{ kPickAdd, -1, addR });

        const int nfs = fs(12.0f);
        TextAt(rx, addR.bottom + 8.0f * s, L"自定义格 16（本次运行内保留）", nfs, Color{ 255, 255, 255, 110 });
    }

    // 预设 48 色（12×4）+ 自定义 16 格（8×2）
    const float palTop = m_pickSv.bottom + 14.0f * s;
    const float cellW = 28.0f * s, cellH = 18.0f * s, cellGap = 4.0f * s;
    const int gridFs = fs(15.0f);
    auto drawLabel = [&](float y, const wchar_t* t) {
        TextAt(px + pad, y, t, gridFs, Color{ 255, 255, 255, 170 });
    };
    auto drawSwatch = [&](const HudRect& r, uint32_t rgb, bool used, bool selected) {
        if (used) {
            m_r2d->rrect(Rect{ r.left, r.top, r.right - r.left, r.bottom - r.top }, 2.0f * s, RgbColor(rgb));
            m_r2d->rring(Rect{ r.left, r.top, r.right - r.left, r.bottom - r.top }, 2.0f * s,
                         selected ? std::max(1.5f, 2.0f * s) : std::max(1.0f, s),
                         selected ? Color{ 255, 255, 255, 255 } : Color{ 255, 255, 255, 55 });
        } else {
            m_r2d->rrect(Rect{ r.left, r.top, r.right - r.left, r.bottom - r.top }, 2.0f * s,
                         Color{ 255, 255, 255, 14 });
            m_r2d->rring(Rect{ r.left, r.top, r.right - r.left, r.bottom - r.top }, 2.0f * s,
                         std::max(1.0f, s), Color{ 255, 255, 255, 30 });
        }
    };
    {
        drawLabel(palTop, L"预设");
        const float gy = palTop + 20.0f * s;
        for (int i = 0; i < 48; ++i) {
            const int cx = i % 12, cy = i / 12;
            const float x = px + pad + float(cx) * (cellW + cellGap);
            const float y = gy + float(cy) * (cellH + cellGap);
            const HudRect r(x, y, x + cellW, y + cellH);
            drawSwatch(r, kPickerPresetColors[i], true, kPickerPresetColors[i] == pk.rgb);
            m_pickHits.push_back(PickHit{ kPickPreset, i, r });
        }
        const float cy0 = gy + 4.0f * (cellH + cellGap) + 6.0f * s;
        drawLabel(cy0, L"自定义");
        const float gy2 = cy0 + 20.0f * s;
        for (int i = 0; i < 16; ++i) {
            const int cx = i % 8, cy = i / 8;
            const float x = px + pad + float(cx) * (cellW + cellGap);
            const float y = gy2 + float(cy) * (cellH + cellGap);
            const HudRect r(x, y, x + cellW, y + cellH);
            const bool used = (pk.customMask & (1u << i)) != 0;
            drawSwatch(r, pk.custom[i], used, used && pk.custom[i] == pk.rgb);
            m_pickHits.push_back(PickHit{ kPickCustom, i, r });
        }

        // 取消 / 确定（右对齐，样式同 F2 控件：白底黑字 = 确认，白 28 底白字 = 取消）
        const float btnH = 30.0f * s, btnW = 86.0f * s, btnGap = 10.0f * s;
        const float by = gy2 + 2.0f * (cellH + cellGap) + 14.0f * s;
        const HudRect okR(px + pw - pad - btnW, by, px + pw - pad, by + btnH);
        const HudRect caR(okR.left - btnGap - btnW, by, okR.left - btnGap, by + btnH);
        m_r2d->rrect(Rect{ caR.left, caR.top, btnW, btnH }, 4.0f * s, Color{ 255, 255, 255, 26 });
        m_r2d->rring(Rect{ caR.left, caR.top, btnW, btnH }, 4.0f * s, std::max(1.0f, s), Color{ 255, 255, 255, 45 });
        TextCenter(caR, L"取消", fs(16.0f), Color{ 255, 255, 255, 235 });
        m_r2d->rrect(Rect{ okR.left, okR.top, btnW, btnH }, 4.0f * s, Color{ 255, 255, 255, 235 });
        TextCenter(okR, L"确定", fs(16.0f), Color{ 0, 0, 0, 235 });
        m_pickHits.push_back(PickHit{ kPickCancel, -1, caR });
        m_pickHits.push_back(PickHit{ kPickOk, -1, okR });
    }
}

bool Hud::PickerHit(float x, float y, int& part, int& idx) const {
    part = kPickNone;
    idx = -1;
    auto in = [&](const HudRect& r) {
        return r.right > r.left && x >= r.left && x <= r.right && y >= r.top && y <= r.bottom;
    };
    if (in(m_pickSv)) { part = kPickSV; return true; }
    if (in(m_pickHue)) { part = kPickHue; return true; }
    for (const PickHit& h : m_pickHits) {
        if (in(h.r)) {
            part = h.part;
            idx = h.idx;
            return part != kPickNone;
        }
    }
    return false;
}

bool Hud::PickerRegion(int part, HudRect& out) const {
    if (part == kPickSV) { out = m_pickSv; return out.right > out.left; }
    if (part == kPickHue) { out = m_pickHue; return out.right > out.left; }
    return false;
}

// 左右侧边悬停的翻页箭头。
void Hud::DrawSideArrows(float w, float h, float dpi, int side, bool enabled) {
    if (!m_r2d || side == 0) return;
    SyncDpi(dpi);
    HudLayout L = Compute(w, h, dpi);
    if (!L.valid) return;
    const float d = dpi;
    const float sz = 160.0f * d;
    const float margin = 50.0f * d;
    const float top = std::round((L.bar.top - sz) * 0.5f);   // 画布（底栏以上）垂直居中
    const float left = (side < 0) ? margin : (w - margin - sz);
    const float x = std::round(left), y = top;
    Color col = enabled ? Color{ 255, 255, 255, 255 } : OffSoft();   // 白色
    col.a = (uint8_t)(col.a * 75 / 100);   // 75% 透明
    // 实心三角：上、下各收 10px（只压高度，宽度不按比例缩）；无描边
    const HudRect box(x, y, x + sz, y + sz);
    Tri(box, side, 0.28f * sz, 0.33f * sz - 10.0f * d, col);
}

// F1 快捷信息。全部键位集中在这里，改键位时只改这两张表。
// 面板几何照搬 DrawMenu 的 mpv 参数（黑底 alpha 175 无描边、24u 字号、1.2u 行高、10u 边距、8u 圆角），
// 左列保留产品区（二维码 + ClassRonin + 请我喝杯咖啡），右侧两列键位。
// 返回 false = 这一帧一个字都没画（窗口小到连 0.5 倍都装不下）。
// App 收到 false 就把 F1 关掉：开着却看不见，按 Esc 还要多按一次，是多余的。
bool Hud::DrawHelp(float w, float h, float dpi, bool escOn, bool enterFull, bool dblFull,
                   const wchar_t* seekLR, const wchar_t* seekUD, int subStep) {
    m_helpClose = HudRect{};
    if (!m_r2d) return false;

    struct Row { const wchar_t* key; const wchar_t* desc; };
    // 左列：播放与文件；右列：画面与字幕
    Row kLeft[] = {
        { L"F1",       L"本页开关" },
        { L"F2",       L"设置面板" },
        { L"Esc",      escOn ? L"关帮助 / 退出播放器" : L"已禁用（ini [keys] esc）" },
        { L"空格",     L"暂停 / 继续" },
        { L"单击",     L"播放 / 暂停" },
        { L"← →",      seekLR ? seekLR : L"退 / 进" },
        { L"↑ ↓",      seekUD ? seekUD : L"退 / 进" },
        { L"A / Z",    L"上一个 / 下一个" },
        { L"F3",       L"打开文件" },
        { L"F4",       L"载入字幕" },
        { L"S",        L"字幕轨切换" },
        { L"右键字幕", L"字幕轨列表 / 加载外挂" },
        { L"右键声音", L"选择音频设备" },
        { L"F12",      L"截图（无损 PNG）" },
        { L"+ / -",    L"播放速度加 / 减" },
        { L"Ctrl",     L"进度板显示 / 隐藏" },
        { L"声音条", L"点击/拖动调音量 0~100%" },
        { L"回车",     enterFull ? L"真全屏 / 还原" : L"最大化 / 还原" },
        { L"双击",     dblFull ? L"真全屏 / 还原" : L"最大化 / 还原" },
    };
    wchar_t altPlus[64], altMinus[64];
    swprintf(altPlus, 64, L"字幕字号 +%dpx", subStep);
    swprintf(altMinus, 64, L"字幕字号 -%dpx", subStep);
    Row kRight[] = {
        { L"滚轮",     L"画面缩放" },
        { L"左键拖",   L"未缩放：移窗　缩放：平移画面" },
        { L"底栏滚轮", L"时间轴缩放" },
        { L"滚轮按拖", L"平移时间轴" },
        { L"R",        L"旋转 90°" },
        { L"H",        L"水平翻转" },
        { L"V",        L"垂直翻转" },
        { L"HOME",     L"画面与速度归零" },
        { L"画面右键", L"未缩放→实际尺寸 / 已缩放→适配" },
        { L"底栏右键", L"全片铺满 / 放大到上限" },
        { L"Shift+拖边", L"锁视频比例（默认自由）" },
        { L"Alt + +",  altPlus },
        { L"Alt + -",  altMinus },
        { L"Alt ↑ ↓",  L"字幕上 / 下移 2px" },
        { L"Alt + HOME", L"字幕字号与位移归零" },
        { L"拖入文件", L"直接播放" },
    };
    const int nL = (int)(sizeof(kLeft) / sizeof(kLeft[0]));
    const int nR = (int)(sizeof(kRight) / sizeof(kRight[0]));
    const int rows = nL > nR ? nL : nR;

    // 面板单位 u = DrawMenu 的 mpv scale_factor：字号 24u / 行高 1.2·24u / 边距 10u / 圆角 8u。
    // 窗口装不下整体等比缩（下限 0.5·dpi），否则 1080p 非最大化窗口会「F1 只在最大化时出现」。
    struct Geo {
        int fontSize, bSize1, bSize2;
        float pad, rowH, titleH, gap, keyW, colGap, brandW, bh1, bh2, brandH, brandGap, contentW, pw, ph, wL, wR;
    };
    // 反推字号：让文字实际宽度贴住目标宽度（ClassRonin 140u、请我喝杯咖啡 200u）。
    // GDI 的字宽不严格线性，按比例修两轮就够——别写成解方程。
    auto fitSize = [&](const wchar_t* s, float target, float u) {
        int sz = std::max(1, (int)std::lround(kMenuFont * u));
        for (int i = 0; i < 3; ++i) {
            const float tw = m_r2d->text_width(s, sz);
            if (tw <= 1.0f) break;
            const int ns = std::max(4, (int)std::lround(sz * (target / tw)));
            if (ns == sz) break;
            sz = ns;
        }
        return sz;
    };
    auto geo = [&](float u) {
        Geo g{};
        g.fontSize = std::max(1, (int)std::lround(kMenuFont * u));
        g.pad    = kMenuPad * u;
        g.rowH   = kMenuFont * (1.0f + kMenuGap) * u;
        g.titleH = kMenuPromptLines * g.rowH;      // 标题行 + 0.5 行空条，同 DrawMenu
        g.gap    = 24.0f * u;
        g.colGap = 20.0f * u;
        g.brandW = std::round(100.0f * u);
        // 两行文字同一字号（以“请我喝杯咖啡”目标宽 100u 拟合），放在二维码上方
        g.bSize2 = fitSize(L"请我喝杯咖啡", 100.0f * u, u);
        g.bSize1 = g.bSize2;
        g.bh1 = (float)m_r2d->text_height(g.bSize1);
        g.bh2 = (float)m_r2d->text_height(g.bSize2);
        g.brandH = g.bh1 + 6.0f * u + g.bh2 + 10.0f * u + g.brandW;
        g.brandGap = 16.0f * u;
        float keyMax = 0;
        for (int i = 0; i < nL; ++i) keyMax = std::max(keyMax, m_r2d->text_width(kLeft[i].key, g.fontSize));
        for (int i = 0; i < nR; ++i) keyMax = std::max(keyMax, m_r2d->text_width(kRight[i].key, g.fontSize));
        g.keyW = keyMax + 18.0f * u;
        auto colW = [&](const Row* t, int n) {
            float mx = 0;
            for (int i = 0; i < n; ++i) mx = std::max(mx, m_r2d->text_width(t[i].desc, g.fontSize));
            return g.keyW + mx + 16.0f * u;
        };
        g.wL = colW(kLeft, nL);
        g.wR = colW(kRight, nR);
        // 品牌区是面板最右侧的一列（贴右下角对齐），不再扩面板底部高度
        g.contentW = g.wL + g.gap + g.wR + g.brandGap + g.brandW;
        g.pw = g.pad * 2 + g.contentW;
        g.ph = g.pad * 2 + g.titleH + rows * g.rowH;
        return g;
    };

    const float dpi0 = std::max(1.0f, dpi);
    const float canvasH = h > 100.0f * dpi0 ? h - 100.0f * dpi0 : h;   // 同 DrawMenu/DrawSettings：只在底栏上方区域居中
    float u = std::clamp(h / (kOsdRefH * dpi0), 0.6f, 3.5f) * dpi0;
    // 求能装下的 u。结果按 (w,h,dpi) 记住：窗口不动时每帧不再试算。
    static float cw = -1.0f, ch = -1.0f, cdpi = -1.0f, cu = 1.0f;
    if (cw == w && ch == h && cdpi == dpi) {
        u = cu;
    } else {
        for (int i = 0; i < 6; ++i) {
            const Geo t = geo(u);
            const float aw = w - 40.0f * dpi0, ah = canvasH - 40.0f * dpi0;
            if (aw <= 1.0f || ah <= 1.0f) break;
            const float s = std::min(1.0f, std::min(aw / t.pw, ah / t.ph));
            if (s > 0.995f) break;
            const float nu = std::max(0.5f * dpi0, u * s);
            if (nu > 0.995f * u) break;
            u = nu;
        }
        cw = w; ch = h; cdpi = dpi; cu = u;
    }

    const Geo g = geo(u);
    if (g.pw > w - 20.0f * dpi0 || g.ph > canvasH - 20.0f * dpi0) return false;   // 极端小窗（缩到 0.5 仍装不下）
    const float px = std::round((w - g.pw) * 0.5f);             // 水平居中
    const float py = std::round((canvasH - g.ph) * 0.5f);       // 在底栏上方区域垂直居中

    m_r2d->rrect(Rect{ px, py, g.pw, g.ph }, kMenuCorner * u, Color{ 0, 0, 0, kMenuBgAlpha });
    const Color tc{ 255, 255, 255, 255 };
    TextAt(px + g.pad, py + g.pad, L"快捷信息", g.fontSize, tc);
    {
        // 标题行右侧白色 X：点击关闭 F1（与 DrawMenu 共用同一条标题行几何）
        m_helpClose = HudRect(px + g.pw - g.pad - g.rowH, py + g.pad, px + g.pw - g.pad, py + g.pad + g.rowH);
        Icon(m_helpClose, L"\xE8BB", g.fontSize, tc);
    }

    const float y0 = py + g.pad + g.titleH;
    const int textH = m_r2d->text_height(g.fontSize);
    // 键名与说明之间画虚线（leader），随 u 缩放；键太长顶满 keyW 时自然不画。
    const float dash = 4.0f * u, dashGap = 3.0f * u;
    const float dashTh = std::max(1.0f, std::round(u));
    auto drawCol = [&](const Row* t, int n, float x) {
        for (int i = 0; i < n; ++i) {
            const float y = std::round(y0 + float(i) * g.rowH + (g.rowH - float(textH)) * 0.5f);
            TextAt(x, y, t[i].key, g.fontSize, tc);
            const float lx0 = x + m_r2d->text_width(t[i].key, g.fontSize) + 8.0f * u;
            const float lx1 = x + g.keyW - 8.0f * u;
            if (lx1 > lx0) {
                const float ly = y + float(textH) * 0.5f - dashTh * 0.5f;
                for (float lx = lx0; lx + dash <= lx1; lx += dash + dashGap)
                    m_r2d->rect(Rect{ lx, ly, dash, dashTh }, Color{ 255, 255, 255, 120 });
            }
            TextAt(x + g.keyW, y, t[i].desc, g.fontSize, tc);
        }
    };

    // ---- 右下边：ClassRonin → 请我喝杯咖啡 → 二维码（同一字号、文字在二维码上方，最右列贴底对齐） ----
    {
        const float bx = px + g.pw - g.pad - g.brandW;
        const float byTop = py + g.ph - g.pad - g.brandH;
        // 二维码只在第一次解 RLE，之后一直是同一块 BGRA 缓冲；token 固定，
        // Render2D 里按 token 跳过重复上传（一帧一次绘制，不重复转纹理）。
        static std::vector<uint8_t> s_qr;
        if (s_qr.empty())
            ClassRonin::QRCode::Decode(s_qr, ClassRonin::QRCode::PixelFormat::Bgra32);
        float ty = byTop;
        {
            const float tw = m_r2d->text_width(L"ClassRonin", g.bSize1);
            TextAt(bx + (g.brandW - tw) * 0.5f, ty, L"ClassRonin", g.bSize1, tc);
            ty += g.bh1 + 6.0f * u;
        }
        {
            const float tw = m_r2d->text_width(L"请我喝杯咖啡", g.bSize2);
            TextAt(bx + (g.brandW - tw) * 0.5f, ty, L"请我喝杯咖啡", g.bSize2, tc);
            ty += g.bh2 + 10.0f * u;
        }
        if (!s_qr.empty())
            m_r2d->image(Rect{ bx, ty, g.brandW, g.brandW }, s_qr.data(),
                         ClassRonin::QRCode::Width, ClassRonin::QRCode::Height,
                         Color{}, 0, 0, 0, 0, 0x51520001ULL);
    }

    // ---- 标题下方：键位两列（品牌区已移至面板右下角） ----
    const float kx = px + g.pad;
    drawCol(kLeft, nL, kx);
    drawCol(kRight, nR, kx + g.wL + g.gap);
    return true;
}