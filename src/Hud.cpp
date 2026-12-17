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
// 强调色：橙（用户要求把原来的浅蓝 107,184,255 换掉）。取 Blender 选中橙 0xff8f0d，
// 进度填充、循环激活、帮助面板的键名都吃这一个值。
static Color Accent() { return Color{ 255, 143, 13, 255 }; }
// 关闭态（没有视频源）：整块只留 35%/15% 的残影，说明"在这儿，但现在不接收你"
static Color Off()    { return Color{ 255, 255, 255, 60 }; }
static Color OffSoft(){ return Color{ 255, 255, 255, 36 }; }

bool Hud::Init(Render2D* r2d) {
    m_r2d = r2d;
    if (!m_r2d) return false;
    m_ruler.Init(m_r2d, 1.0f);
    m_rulerDpi = 1.0f;
    m_dpi = 1.0f;
    return true;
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

HudLayout Hud::Compute(float w, float h, float dpi) const {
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
    L.timeSize = FitRowSize(m_r2d, row1, nullptr);
    L.symSize = FitRowSize(m_r2d, row1, nullptr);
    L.iconSize = FitRowSize(m_r2d, row1, kIconFace);
    // 第三行刻度数字：固定 16px（用户指定），不再按墨迹满行高放大。
    L.rulerSize = std::max(1, int(std::lround(16.0f * dpi)));

    auto tw = [&](const std::wstring& s, int size, const wchar_t* face) -> float {
        return m_r2d ? m_r2d->text_width(s, size, face) : float(size) * 0.6f * float(s.size());
    };
    const float spaceW = tw(L" ", L.timeSize, nullptr);
    const float groupGap = 3.0f * spaceW;   // 当前时间 ↔ « x1.0 » 三格空；循环 ↔ 声音 同为三格空
    const float timeW = std::ceil(std::max(tw(L"00:00:00", L.timeSize, nullptr),
                                           tw(L"--:--:--", L.timeSize, nullptr))) + 2.0f * dpi;
    const float symW = std::max(24.0f * dpi, tw(L"\u00AB", L.symSize, nullptr) + 6.0f * dpi);
    const float speedW = tw(L"x1.0", L.timeSize, nullptr) + 4.0f * dpi;
    const float iconW = std::max(40.0f * dpi, float(L.iconSize) + 8.0f * dpi);

    // 第一行：当前时间贴左 → 减速「«」→ 倍速数值「x1.0」→ 加速「»」
    L.timeCur = HudRect(pad, row1Top, pad + timeW, row1Bot);
    const float spL = L.timeCur.right + groupGap;
    L.btnSlow = HudRect(spL, row1Top, spL + symW, row1Bot);
    const float valL = L.btnSlow.right + 2.0f * dpi;
    L.speed = HudRect(valL, row1Top, valL + speedW, row1Bot);
    const float fastL = L.speed.right + 2.0f * dpi;
    L.btnFast = HudRect(fastL, row1Top, fastL + symW, row1Bot);

    // 第一行中间：◀ ▶ 暂时闲置（几何照旧保留，不画不响应）；播放/暂停按底栏中线居中
    const float btn = 40.0f * dpi;
    const float centerW = btn * 2.0f + 4.0f * dpi;
    const float cx0 = std::round(w * 0.5f - centerW * 0.5f);
    L.btnPrev = HudRect(cx0, row1Top, cx0 + btn, row1Bot);
    L.btnNext = HudRect(cx0 + btn + 4.0f * dpi, row1Top,
                        cx0 + btn + 4.0f * dpi + btn, row1Bot);
    const float pcx = std::round(w * 0.5f);
    L.btnPlay = HudRect(pcx - iconW * 0.5f, row1Top, pcx + iconW * 0.5f, row1Bot);

    // 第一行右组：循环、声音靠右排，时间上限贴最右边
    const float rightEdge = std::round(w - pad);
    L.timeTotal = HudRect(rightEdge - timeW, row1Top, rightEdge, row1Bot);
    // 声音 ↔ 时间上限：三格空
    float xr = L.timeTotal.left - groupGap;
    L.btnMute = HudRect(xr - iconW, row1Top, xr, row1Bot);
    // 循环 ↔ 声音：恢复原来的 2px 紧贴
    xr = L.btnMute.left - 2.0f * dpi;
    L.btnLoop = HudRect(xr - iconW, row1Top, xr, row1Bot);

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
    if (paused) {
        // 播放：实心右向三角，高度满整行
        const float hh = rowH * 0.5f, hw = rowH * 0.40f;
        const float x = cx + rowH * 0.04f;
        m_r2d->tri(x + hw, cy, x - hw, cy - hh, x - hw, cy + hh, c);
    } else {
        // 暂停：加粗双竖线，高度满整行
        const float bh = rowH;
        const float bw = rowH * 0.17f;   // 竖线宽
        const float gap = rowH * 0.18f;  // 两线间距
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

void Hud::DoubleChevron(const HudRect& rc, int dir, Color c) {
    if (!m_r2d) return;
    const float rowH = rc.bottom - rc.top;
    const float cx = std::round((rc.left + rc.right) * 0.5f);
    const float cy = std::round((rc.top + rc.bottom) * 0.5f);
    const float hh = rowH * 0.32f;           // 半高：整符约占行高 2/3
    const float hw = rowH * 0.135f;
    const float th = std::max(2.0f, rowH * 0.10f);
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

    // 第二行进度头部：橙色竖线（1px 橙 + 1px 黑边，与第三行播放头同款），贯通第二行整行高度
    if (hasMedia) {
        const float ol = std::max(1.0f, std::round(dpi));
        const float fx = std::floor(px);
        m_r2d->rect(Rect{ fx - ol, L.track.top, 1.0f + 2.0f * ol, L.track.bottom - L.track.top },
                    Color{ 0, 0, 0, 255 });
        m_r2d->rect(Rect{ fx, L.track.top, 1.0f, L.track.bottom - L.track.top }, cAccent);
    }

    // 暂停标记：橙色播放头两侧各一根白色竖线，高度满整行（第二行 / 第三行同款，行高各自满格）
    auto drawPauseBars = [&](float cx, float top, float bottom) {
        for (float dx : { -6.0f, 6.0f }) {
            m_r2d->rect(Rect{ std::floor(cx + (dx - 1.0f) * dpi), top, 2.0f * dpi, bottom - top }, cFg);
        }
    };

    // 播放头：1px 竖线，落在第三行时间轴里（时间框按用户要求去掉）
    if (hasMedia) m_ruler.DrawPlayhead(rg, phFrame, fps, false);

    if (st.paused) {
        drawPauseBars(px, L.track.top, L.track.bottom);   // 第二行：满 40px 行高
        drawPauseBars(px, L.ruler.top, L.ruler.bottom);  // 第三行：满 20px 行高
    }

    // ---- 第一行：当前时间（贴左）｜« x1.0 »（加速减速按钮+数值）｜播放/暂停（居中橙色）｜循环 声音｜时间上限（贴右）
    // ◀ ▶ 暂时闲置：L.btnPrev / L.btnNext 几何仍在，但不绘制、不接点击。

    // 播放/暂停：按中线居中，橙色实心三角/加粗双竖线（无视频源时随底栏置灰）
    DrawPlayPause(L.btnPlay, st.paused, on ? Accent() : OffSoft());

    const std::string cur = FormatTime(st.pos);
    const std::string tot = st.dur > 0 ? FormatTime(st.dur) : "--:--:--";
    const std::wstring wcur = Utf8ToWide(cur), wtot = Utf8ToWide(tot);
    // 字号与字高不一定严格单调（字体回退会让某几档跳一下）；Compute 已拟合为满行高。
    const int timeSize = uiSize;
    const int textH = m_r2d->text_height(timeSize);
    const float tyTime = std::round((L.timeCur.top + L.timeCur.bottom) * 0.5f - float(textH) * 0.5f);

    TextOutlined(L.timeCur.left, tyTime, wcur, timeSize, cFg);
    {
        const float tw = m_r2d->text_width(wtot, timeSize);
        TextOutlined(L.timeTotal.right - tw, tyTime, wtot, timeSize, on ? Fg() : OffSoft());
    }

    // 加速/减速按钮：« 减 0.1、» 加 0.1；符号按第一行行高满格；中间倍速数值居中
    {
        // 自制矢量双尖角：字体引号符号天生很小，按行高自绘才能满格
        DoubleChevron(L.btnSlow, -1, cFg);
        DoubleChevron(L.btnFast, +1, cFg);

        const std::wstring wsol = speed_label(st.speed);
        const bool normal = std::fabs(st.speed - 1.0) <= 0.0005;
        const Color scol = !on ? OffSoft() : (normal ? Fg() : Accent());   // 常速白色，非 1.0 倍橙色
        TextCenter(L.speed, wsol, timeSize, scol);
    }

    // 循环 / 声音（关闭态一律灰，不因状态变色误导）
    // 循环图标按 MDL2 E8EE 的墨迹缩放：字号 30 时墨迹 30×30，与声音 E74F（35×30）同高
    const int loopSize = std::max(1, int(std::lround(iconSize * 0.75f)));
    Icon(L.btnLoop, L"\xE8EE", loopSize, !on ? OffSoft() : (st.loop ? Fg() : Dim()));
    Icon(L.btnMute, st.muted ? L"\xE74F" : L"\xE767", iconSize,
         !on ? OffSoft() : (st.muted ? Dim() : Fg()));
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
    // 实心三角：橙填充、无描边（160×160 方块里约 0.56 宽 / 0.66 高）
    const HudRect box(x, y, x + sz, y + sz);
    Tri(box, side, 0.28f * sz, 0.33f * sz, col);
}

// F1 快捷信息。全部键位集中在这里，改键位时只改这两张表。
// 返回 false = 这一帧一个字都没画（窗口小到连 0.5 倍都装不下）。
// App 收到 false 就把 F1 关掉：开着却看不见，按 Esc 还要多按一次，是多余的。
bool Hud::DrawHelp(float w, float h, float dpi, bool escOn, bool enterFull, bool dblFull) {
    if (!m_r2d) return false;

    struct Row { const wchar_t* key; const wchar_t* desc; };
    // 左列：播放与文件；右列：画面与字幕
    Row kLeft[] = {
        { L"F1",       L"本页开关" },
        { L"Esc",      escOn ? L"关帮助 / 退出播放器" : L"已禁用（ini [keys] esc）" },
        { L"空格",     L"暂停 / 继续" },
        { L"单击",     L"播放 / 暂停（画面未缩放）" },
        { L"← →",      L"退 / 进 0.05% 片长（ini 可改）" },
        { L"↑ ↓",      L"退 / 进 10% 片长（ini 可改）" },
        { L"A / Z",    L"上一个 / 下一个" },
        { L"F3",       L"打开文件" },
        { L"F4",       L"载入字幕" },
        { L"S",        L"内嵌字幕轨切换" },
        { L"F12",      L"截图（无损 PNG）" },
        { L"+ / -",    L"播放速度 ±0.1" },
        { L"Ctrl",     L"进度板显示 / 隐藏" },
        { L"回车",     enterFull ? L"真全屏 / 还原（ini 可改）" : L"最大化 / 还原（ini 可改）" },
        { L"双击",     dblFull ? L"真全屏 / 还原（ini 可改）" : L"最大化 / 还原（ini 可改）" },
    };
    static const Row kRight[] = {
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
        { L"Alt + +",  L"字幕字号 +2px" },
        { L"Alt + -",  L"字幕字号 -2px" },
        { L"Alt ↑ ↓",  L"字幕上 / 下移 2px" },
        { L"Alt + HOME", L"字幕字号与位移归零" },
        { L"拖入文件", L"直接播放" },
    };
    const int nL = (int)(sizeof(kLeft) / sizeof(kLeft[0]));
    const int nR = (int)(sizeof(kRight) / sizeof(kRight[0]));

    const int rows      = nL > nR ? nL : nR;

    // 布局：左列 200 宽 —— 二维码 200x200 在上，ClassRonin(橙)、请我喝杯咖啡(白) 在下；
    // 中/右是键位两列。面板水平居中。
    // 窗口装不下时整体等比缩（字号、行高、列宽、二维码同乘一个系数，下限 0.5），
    // 否则 1080p 的非最大化窗口会「F1 只在最大化时出现」。
    struct Geo {
        int titleSize, textSize, keySize, bSize1, bSize2;
        float pad, rowH, gap, keyW, colGap, titleH, brandW, bh1, bh2, brandH, contentW, pw, ph, wL, wR;
    };
    // 反推字号：让文字实际宽度贴住目标宽度（ClassRonin 140、请我喝杯咖啡 200）。
    // GDI 的字宽不严格线性，按比例修两轮就够——别写成解方程。
    auto fitSize = [&](const wchar_t* s, float target, float d) {
        int sz = int(std::lround(16.0f * d));
        for (int i = 0; i < 3; ++i) {
            const float tw = m_r2d->text_width(s, sz);
            if (tw <= 1.0f) break;
            const int ns = int(std::lround(sz * (target / tw)));
            if (ns == sz) break;
            sz = ns > 4 ? ns : 4;
        }
        return sz;
    };
    auto geo = [&](float d) {
        Geo g{};
        g.titleSize = int(std::lround(14.0f * d));
        g.textSize  = int(std::lround(13.0f * d));
        g.keySize   = int(std::lround(13.0f * d));
        g.pad    = 20.0f * d;
        g.rowH   = 24.0f * d;
        g.gap    = 28.0f * d;
        // 键名与说明的间距：固定 98·d（= 原来的 78 再放宽 20），列仍然对齐。
        // 不按 text_width 直接定列宽："Alt + HOME" 这种长键会顶到说明上（实测）。
        g.keyW   = 98.0f * d;
        g.colGap = 26.0f * d;        // 品牌列与键位表之间
        g.titleH = 30.0f * d;
        g.brandW = std::round(200.0f * d);   // 列宽 = 二维码宽，文字在这 200 里居中
        g.bSize1 = fitSize(L"ClassRonin", 140.0f * d, d);
        g.bSize2 = fitSize(L"请我喝杯咖啡", 200.0f * d, d);
        g.bh1 = (float)m_r2d->text_height(g.bSize1);
        g.bh2 = (float)m_r2d->text_height(g.bSize2);
        g.brandH = g.brandW + 10.0f * d + g.bh1 + 6.0f * d + g.bh2;
        // 两列宽按最长描述算，避免中文长句被切
        auto colW = [&](const Row* t, int n) {
            float mx = 0;
            for (int i = 0; i < n; ++i) {
                const float tw = m_r2d->text_width(t[i].desc, g.textSize);
                if (tw > mx) mx = tw;
            }
            return g.keyW + mx + 16.0f * d;
        };
        g.wL = colW(kLeft, nL);
        g.wR = colW(kRight, nR);
        g.contentW = g.brandW + g.colGap + g.wL + g.gap + g.wR;
        g.pw = g.pad * 2 + g.contentW;
        const float keysH = rows * g.rowH;
        g.ph = g.pad * 2 + g.titleH + std::max(keysH, g.brandH);
        return g;
    };

    // 求能装下的 d。结果按 (w,h,dpi) 记住：窗口不动时每帧不再试算。
    static float cw = -1.0f, ch = -1.0f, cdpi = -1.0f, cd = 1.0f;
    float d = dpi;
    if (cw == w && ch == h && cdpi == dpi) {
        d = cd;
    } else {
        for (int i = 0; i < 6; ++i) {
            const Geo t = geo(d);
            const float aw = w - 40.0f * d, ah = h - 40.0f * d;
            if (aw <= 1.0f || ah <= 1.0f) break;
            const float s = std::min(1.0f, std::min(aw / t.pw, ah / t.ph));
            if (s > 0.995f) break;
            const float nd = std::max(0.5f * dpi, d * s);
            if (nd > 0.995f * d) break;          // 已到下限
            d = nd;
        }
        cw = w; ch = h; cdpi = dpi; cd = d;
    }

    const Geo g = geo(d);
    if (g.pw > w - 20.0f * d || g.ph > h - 20.0f * d) return false;   // 极端小窗（缩到 0.5 仍装不下）
    const float px = std::round((w - g.pw) * 0.5f);             // 水平居中
    const float py = std::round((h - g.ph) * 0.5f);

    m_r2d->rrect(Rect{ px, py, g.pw, g.ph }, 8.0f * d, Color{ 12, 12, 12, 232 });
    m_r2d->rring(Rect{ px, py, g.pw, g.ph }, 8.0f * d, std::max(1.0f, d), Color{ 255, 255, 255, 34 });

    TextAt(px + g.pad, py + g.pad - 2 * d, L"快捷信息", g.titleSize, Fg());
    {
        const int hs = int(std::lround(11.0f * d));
        const wchar_t* hint = L"F1 / Esc 关闭";
        const float tw = m_r2d->text_width(hint, hs);
        TextAt(px + g.pw - g.pad - tw, py + g.pad + 2 * d, hint, hs, Dim());
    }

    auto drawCol = [&](const Row* t, int n, float x, float y0_, float width) {
        // 键名与说明之间一段虚线（leader）。理由是视觉分组：没有线时，
        // "F1 本页开关 / Esc 关帮助" 两行的键名与说明靠间距区分，眼睛会把
        // 上一行的说明读成下一行键名的注解——用户实测会误读。
        //
        // 力度问题：面板是 232/255 的黑，但它盖在视频画面上，背后可能是白墙也可能是
        // 黑场。单色灰线无论调多亮，总有一半场景读不出来（调亮了黑场上发白也是糊）。
        // 所以用「暗槽 + 亮虚线」两遍：下面 1px 黑实线当槽，上面 1px 亮虚线当骨。
        // 亮处靠黑槽定边界，暗处靠亮骨定位置，两遍都不用动面板不透明度。
        const float th = std::round(d) < 1.0f ? 1.0f : std::round(d);
        const float dash = 4.0f * d, gapd = 3.0f * d;
        const float thText = (float)m_r2d->text_height(g.keySize);
        for (int i = 0; i < n; ++i) {
            const float y = y0_ + i * g.rowH;
            TextAt(x, y, t[i].key, g.keySize, Accent());
            const float kw = m_r2d->text_width(t[i].key, g.keySize);
            const float lx0 = x + kw + 8.0f * d;
            const float lx1 = x + g.keyW - 10.0f * d;
            const float ly = y + thText * 0.5f - th * 0.5f;
            if (lx1 > lx0) {
                m_r2d->rect(Rect{ lx0, ly, lx1 - lx0, th }, Color{ 0, 0, 0, 120 });   // 槽
                for (float lx = lx0; lx + dash <= lx1; lx += dash + gapd)
                    m_r2d->rect(Rect{ lx, ly, dash, th }, Color{ 255, 255, 255, 132 });  // 骨
            }
            TextAt(x + g.keyW, y, t[i].desc, g.textSize, Fg());
        }
        (void)width;
    };
    const float y0 = py + g.pad + g.titleH;

    // ---- 左列：二维码 → ClassRonin(橙) → 请我喝杯咖啡(白)，全部居中在这 200 宽里 ----
    {
        const float bx = px + g.pad;
        // 二维码只在第一次解 RLE，之后一直是同一块 BGRA 缓冲；token 固定，
        // Render2D 里按 token 跳过重复上传（一帧一次绘制，不重复转纹理）。
        static std::vector<uint8_t> s_qr;
        if (s_qr.empty())
            ClassRonin::QRCode::Decode(s_qr, ClassRonin::QRCode::PixelFormat::Bgra32);
        if (!s_qr.empty())
            m_r2d->image(Rect{ bx, y0, g.brandW, g.brandW }, s_qr.data(),
                         ClassRonin::QRCode::Width, ClassRonin::QRCode::Height,
                         Color{}, 0, 0, 0, 0, 0x51520001ULL);

        float by = y0 + g.brandW + 10.0f * d;
        {
            const float tw = m_r2d->text_width(L"ClassRonin", g.bSize1);
            TextAt(bx + (g.brandW - tw) * 0.5f, by, L"ClassRonin", g.bSize1, Accent());
            by += g.bh1 + 6.0f * d;
        }
        {
            const float tw = m_r2d->text_width(L"请我喝杯咖啡", g.bSize2);
            TextAt(bx + (g.brandW - tw) * 0.5f, by, L"请我喝杯咖啡", g.bSize2, Fg());
        }
    }

    // ---- 中/右：键位两列 ----
    const float kx = px + g.pad + g.brandW + g.colGap;
    drawCol(kLeft, nL, kx, y0, g.wL);
    drawCol(kRight, nR, kx + g.wL + g.gap, y0, g.wR);
    return true;
}