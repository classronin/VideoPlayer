#include "Hud.h"
#include "Render2D.h"
#include "Util.h"
#include "ClassRonin_QRData.h"

#include <algorithm>
#include <cmath>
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

HudLayout Hud::Compute(float w, float h, float dpi) {
    HudLayout L;
    L.dpi = dpi;
    if (w < 120 || h < 60) return L;

    // 两行底栏，总高 40·dpi（上行 20 + 下行 20）。
    //   上行：◀ ▶ ｜ [ 当前时间 ——— 进度条 ——— 时间上限 ]
    //   下行：循环 声音 ｜ 刻度线 + 刻度标签（时间轴）
    // 用户要求两行对调：进度条在上、时间轴在下。左块的宽度仍按下行（循环/声音）算，
    // 两行共用同一个 trackLeft/trackRight，播放头竖线才在上下两行落在同一列。
    const float barH = 40.0f * dpi;
    L.barH = barH;
    L.bar = HudRect(0, h - barH, w, h);

    const float pad = 10.0f * dpi;
    const float btn = 18.0f * dpi;       // 点击区：两行各 20px，按钮 18 才点得准
    const float yTop = h - 30.0f * dpi;   // 上行中心（进度框、两段时间、◀ ▶）
    const float yBot = h - 10.0f * dpi;   // 下行中心（时间轴刻度带、循环、声音）
    // 当前时间/时间上限同宽：框内左右两段等宽，进度条才是正中的一段。
    const float timeW = 64.0f * dpi;

    // 上行左块：只剩 ◀ ▶（当前时间已经挪进进度框）
    float x = pad;
    L.btnPrev = HudRect(x, yTop - btn * 0.5f, x + btn, yTop + btn * 0.5f);
    x += btn + 4 * dpi;
    L.btnNext = HudRect(x, yTop - btn * 0.5f, x + btn, yTop + btn * 0.5f);

    // 下行左块：只剩循环、声音（两个时间都进了框）
    float xb = pad;
    L.btnLoop = HudRect(xb, yBot - btn * 0.5f, xb + btn, yBot + btn * 0.5f);
    xb += btn + 6 * dpi;
    L.btnMute = HudRect(xb, yBot - btn * 0.5f, xb + btn, yBot + btn * 0.5f);
    xb += btn;

    // 进度框：把「当前时间 — 进度条 — 时间上限」整段包住（用户画的方括号就是这个边界）。
    // 框 18·dpi 高、垂直居中于**上行**，左缘对齐下行左块的右缘（两行同轴），右端贴 pad。
    const float frameL = xb + 6 * dpi;
    const float frameR = std::round(w - pad);
    L.frame = HudRect(frameL, yTop - 9 * dpi, frameR, yTop + 9 * dpi);

    // 框内内边距 5·dpi：两个时间分别贴框的内左缘 / 内右缘
    const float fp = 5.0f * dpi;
    L.timeCur = HudRect(frameL + fp, yTop - 9 * dpi, frameL + fp + timeW, yTop + 9 * dpi);
    L.timeTotal = HudRect(frameR - fp - timeW, yTop - 9 * dpi, frameR - fp, yTop + 9 * dpi);

    // 进度条贯穿整个上行 —— 两个时间**在条里面**，一头一尾（用户原话：
    // "把时间移到进度里"，`[00:00:10------02:00:00]` 而不是 `00:00:10[------]02:00:00`）。
    // 所以轨道左右边界就是时间文字的左右外缘，中间不再被时间挤掉两段。
    float trackLeft = std::round(L.timeCur.left);
    float trackRight = std::round(L.timeTotal.right);
    if (trackRight < trackLeft + 60 * dpi) trackRight = trackLeft + 60 * dpi;
    // 轨道/刻度带落在整数设备像素上：刻度线是「整数 + 0.5」画的，进度填充是整数边，
    // 两者共用同一个左边界才不会出现半个像素的错位（Blender 的 region 本身就是整数矩形）。
    trackLeft = std::round(trackLeft);
    trackRight = std::round(trackRight);
    const float cyR = std::round(yTop);
    // 进度条画 4·dpi 细条（用户："20px 视觉上一般，改回 4px"），但**命中区**仍是整行
    // 20px：点/拖不需要精准戳到那 4 个像素。
    L.track = HudRect(trackLeft, cyR - 10 * dpi, trackRight, cyR + 10 * dpi);
    L.ruler = HudRect(trackLeft, yBot - 10 * dpi, trackRight, yBot + 10 * dpi);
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

void Hud::Draw(float w, float h, const HudState& st) {
    if (!m_r2d) return;
    SyncDpi(st.dpi);

    HudLayout L = Compute(w, h, st.dpi);
    if (!L.valid) return;

    const float dpi = st.dpi;
    // 两行 40px 的密度：控件 16、图标 11、时间 11。字号再大就会顶到行边。
    const int uiSize = int(std::lround(11.0f * dpi));
    const int smallSize = int(std::lround(10.0f * dpi));
    const int iconSize = int(std::lround(11.0f * dpi));

    // 没有视频源 = 整个进度板关闭：只画灰的，不接收任何操作（App 层同步拒绝命中）
    const bool on = st.enabled;
    const Color cFg = on ? Fg() : Off();
    const Color cAccent = on ? Accent() : OffSoft();
    const Color cDim = on ? Dim() : OffSoft();

    // 底栏
    m_r2d->rect(Rect{ L.bar.left, L.bar.top, L.bar.right - L.bar.left, L.bar.bottom - L.bar.top },
                Color{ 0, 0, 0, 140 });
    m_r2d->rect(Rect{ 0, h - L.barH, w, 1.0f }, Color{ 255, 255, 255, 15 });

    // 进度条自己就是那条边界：不再额外套一个可见的框，否则又变成"线外面还有框"。
    // 两个时间最后画（在轨道、播放头之上），压在条的两端。

    // ◀ ▶ 与循环开关互不相干：循环只决定播完接不接下一个，翻页随时收
    Icon(L.btnPrev, L"\xE892", iconSize, cFg);
    Icon(L.btnNext, L"\xE893", iconSize, cFg);

    const std::string cur = FormatTime(st.pos);
    const std::string tot = st.dur > 0 ? FormatTime(st.dur) : "--:--:--";
    const std::wstring wcur = Utf8ToWide(cur), wtot = Utf8ToWide(tot);
    // 两个时间同一档白，靠位置区分"当前 / 上限"，不靠灰阶。
    // 画在整条轨道的末端（轨道本身已经贯穿到时间外缘），所以它们在"进度里"，不在外面。
    // 字号与字高不一定严格单调（字体回退会让某几档跳一下），所以整段扫完取最大的一档，
    // 不提前 break。text_height 内部有缓存，扫一次之后每帧都是查表。
    const int bandH = int(std::lround(L.track.bottom - L.track.top));
    int timeSize = uiSize;
    for (int s = uiSize; s <= uiSize * 3; ++s) {
        if (m_r2d->text_height(s) <= bandH) timeSize = s;
    }
    const int textH = m_r2d->text_height(timeSize);
    const float tyTime = std::round((L.track.top + L.track.bottom) * 0.5f - float(textH) * 0.5f);

    // ---- 时间线：VideoEditor draw.cpp 的 draw_scrub / draw_playhead 原样调用
    const double span = st.viewSpan > 0 ? st.viewSpan : (st.dur > 0 ? st.dur : 1.0);
    const double v0 = st.viewStart;
    const double fps = st.fps > 1.0 ? st.fps : 25.0;
    const float trackW = L.track.right - L.track.left;

    RulerGeom rg{};
    // 刻度带（scrub）= 下行，网格区（lanes）= 上行：两行对调后时间轴整体挪到了下面。
    // Ruler 内部按 min/max 取包围带，所以 lanes 在上、scrub 在下也能画出贯穿两行的竖线。
    rg.scrub = RRect(L.ruler.left, L.ruler.top, trackW, L.ruler.bottom - L.ruler.top);
    rg.lanes = RRect(L.track.left, L.track.top, trackW, L.track.bottom - L.track.top);
    rg.pps = (float)((double)trackW / span);
    rg.scroll_t = v0;

    // 播放头钉在帧格上：VideoEditor 的播放头取的是「当前帧的时间」，一帧一跳、绝不连续滑。
    // 时钟是连续秒，这里先量化到帧，否则会出现 1px 丝滑爬行，和刻度格的语义对不上。
    const double phFrame = std::round(st.pos * fps) / fps;

    // 没开文件：没有时间轴，只留一条空轨道，不画刻度、不画播放头
    const bool hasMedia = st.dur > 0.0;

    if (hasMedia) m_ruler.DrawScrub(rg, phFrame, fps);

    auto mapX = [&](double t) -> float {
        return L.track.left + (float)((t - v0) / span) * trackW;
    };
    auto snapFill = [](float x) { return std::truncf(x); };

    // 进度条：4·dpi 细条，垂直居中于上行（命中区仍是整行 20px，见 Compute）。
    //   未播段 46/255 白，已播段高亮蓝。
    const float cy = (L.track.top + L.track.bottom) * 0.5f;
    const float xL = snapFill(L.track.left);
    const float xR = snapFill(L.track.right);
    const float th = 2.0f * dpi;
    m_r2d->rect(Rect{ xL, cy - th, xR - xL, th * 2.0f }, on ? Color{ 255, 255, 255, 46 } : Color{ 255, 255, 255, 18 });

    const float px = snapFill(std::clamp(mapX(phFrame), L.track.left, L.track.right));
    if (hasMedia && px > xL) m_r2d->rect(Rect{ xL, cy - th, px - xL, th * 2.0f }, cAccent);

    // 播放头（Blender 的 stalk + 时间框 + tip）。时间框按用户要求去掉了：只留一根竖线，
// 数字由左下角"当前时间"显示，不再在光标头上飘一个蓝框。
    if (hasMedia) m_ruler.DrawPlayhead(rg, phFrame, fps, false);

    // 暂停标记：播放头两侧各一根短竖线，暂停时可见，给按键一个明确回执
    if (st.paused) {
        for (float dx : { -6.0f, 6.0f }) {
            m_r2d->rect(Rect{ px + (dx - 1.0f) * dpi, cy - 6.0f * dpi, 2.0f * dpi, 12.0f * dpi },
                        cFg);
        }
    }

    // 两个时间压在进度条两端：轨道已经是贯穿的整条，时间是嵌在条里的数字，
    // 因此放在轨道/播放头之后画，字盖住线，读起来是 `[00:00:10------02:00:00]`。
    TextOutlined(L.timeCur.left, tyTime, wcur, timeSize, cFg);
    {
        const float tw = m_r2d->text_width(wtot, timeSize);
        TextOutlined(L.timeTotal.right - tw, tyTime, wtot, timeSize, on ? Fg() : OffSoft());
    }

    // 循环 / 声音（关闭态一律灰，不因状态变色误导）
    Icon(L.btnLoop, L"\xE8EE", iconSize, !on ? OffSoft() : (st.loop ? Accent() : Dim()));
    Icon(L.btnMute, st.muted ? L"\xE74F" : L"\xE767", iconSize,
         !on ? OffSoft() : (st.muted ? Dim() : Fg()));

    // 悬停/按住拖动时不再弹跟随光标的时间气泡：只留播放头自己的时间框（DrawPlayhead）
}

// F1 快捷信息。全部键位集中在这里，改键位时只改这两张表。
// 返回 false = 这一帧一个字都没画（窗口小到连 0.5 倍都装不下）。
// App 收到 false 就把 F1 关掉：开着却看不见，按 Esc 还要多按一次，是多余的。
bool Hud::DrawHelp(float w, float h, float dpi) {
    if (!m_r2d) return false;

    struct Row { const wchar_t* key; const wchar_t* desc; };
    // 左列：播放与文件；右列：画面与字幕
    static const Row kLeft[] = {
        { L"F1",       L"本页开关" },
        { L"Esc",      L"关帮助 / 退出播放器" },
        { L"空格",     L"暂停 / 继续" },
        { L"← →",      L"退 / 进 0.05% 片长（ini 可改）" },
        { L"↑ ↓",      L"退 / 进 10% 片长（ini 可改）" },
        { L"A / Z",    L"上一个 / 下一个" },
        { L"F3",       L"打开文件" },
        { L"F4",       L"载入字幕" },
        { L"S",        L"内嵌字幕轨切换" },
        { L"F12",      L"截图（无损 PNG）" },
        { L"+ / -",    L"播放速度 ±0.1" },
        { L"Ctrl",     L"进度板显示 / 隐藏" },
        { L"回车",     L"最大化 / 还原（不换外框）" },
        { L"F11",      L"边框 / 无边框（都不改窗口尺寸）" },
        { L"双击",     L"真全屏 / 还原" },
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
        { L"画面右键", L"适配窗口 / 实际尺寸" },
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