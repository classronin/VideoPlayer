#include "Ruler.h"
#include "Theme.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

// 主题常量：值照抄 VideoEditor\src\theme.h:143-165（Blender DNA_theme_types 的对应字段）。
// scrub_back 在这里给了半透明：本项目底栏是浮在画面上的半透明条，刻度带不能是实心板。
static const RColor seq_grid{ 0x30, 0x30, 0x30, 255 };          // theme.h:144
// 每帧细线单独一档更亮的灰：0x303030 在深底栏上几乎看不见，"一格一张图像"等于白画
static const RColor frame_grid{ 0x4a, 0x4a, 0x4a, 255 };
static const RColor seq_text_hi{ 0xff, 0xff, 0xff, 255 };       // theme.h:143
static const RColor scrub_back{ 0x1d, 0x1d, 0x1d, 110 };        // theme.h:159（原为不透明）
static const RColor scrub_text{ 0x99, 0x99, 0x99, 255 };        // 0x80 加亮一档
// 用户要求播放头竖线与进度条同色：橙色（原 Blender 播放头蓝 0x47,0x72,0xb3）
static const RColor playhead_col{ 0xff, 0x8f, 0x0d, 255 };

// ================================================================ 时间字符串
// 原样复制 VideoEditor draw.cpp:23-56（BLI_timecode_string_from_time 的 MINIMAL 分支）
static std::wstring timecode_minimal(double time_seconds, double fps, int brevity) {
    wchar_t buf[64];
    int hours = 0, minutes = 0, seconds = 0, frames = 0;
    double time = time_seconds;
    const wchar_t* neg = L"";
    if (time < 0) {  // 负时间的处理（timecode.cc:35-39）
        neg = L"-";
        time = -time;
    }
    if (time >= 3600.0) {
        hours = int(time) / 3600;
        time = std::fmod(time, 3600.0);
    }
    if (time >= 60.0) {
        minutes = int(time) / 60;
        time = std::fmod(time, 60.0);
    }
    if (brevity <= 0) {
        // 帧号由“这一秒的小数部分 * fps”再四舍五入得到（:62-64）。
        seconds = int(time);
        frames = int(std::lround((time - double(seconds)) * fps));
    } else {
        seconds = int(std::lround(time));
    }
    if (brevity <= 0) {
        if (hours) swprintf(buf, 64, L"%ls%02d:%02d:%02d+%02d", neg, hours, minutes, seconds, frames);
        else if (minutes) swprintf(buf, 64, L"%ls%02d:%02d+%02d", neg, minutes, seconds, frames);
        else swprintf(buf, 64, L"%ls00:%02d+%02d", neg, seconds, frames);
    } else {
        if (hours) swprintf(buf, 64, L"%ls%02d:%02d:%02d", neg, hours, minutes, seconds);
        else swprintf(buf, 64, L"%ls%02d:%02d", neg, minutes, seconds);
    }
    return buf;
}

// 播放头框与 HUD 的当前帧字符串（ED_time_scrub_frame_str_get，time_scrub_ui.cc:68-83）
static std::wstring time_str(double t, double fps) {
    return timecode_minimal(t, fps, -1);
}

// 标尺刻度字符串（draw.cpp:72-84，view2d_draw.cc:422-460）：
// 秒模式只在「步长 >= 帧率」时升到 brevity = 1，即不再显示帧位。
static std::wstring ruler_label(double frame, double fps, float step) {
    int brevity = -1;
    if (step >= float(fps)) brevity = 1;
    return timecode_minimal(frame / fps, fps, brevity);
}

// ================================================================ 网格步长
// draw.cpp:93-106（view2d_draw.cc get_divisor）
static int get_divisor(int distance) {
    const int divisors[3] = { 2, 3, 5 };
    bool clean[3];
    for (int i = 0; i < 3; ++i) {
        int result = distance / divisors[i];
        bool no_remainder = result * divisors[i] == distance;
        // 商为 2 的优先（2 秒一格对动画最有用）。
        if (no_remainder && result == 2) return divisors[i];
        clean[i] = no_remainder;
    }
    for (int i = 0; i < 3; ++i)
        if (clean[i]) return divisors[i];
    return distance;
}

// draw.cpp:108-123（view2d_draw.cc calculate_grid_step）
static int calculate_grid_step(int base, float pixel_width, float view_width, float min_distance) {
    if (view_width == 0.0f) return 1;
    float pixels_per_view_unit = pixel_width / view_width;
    int distance = std::max(base, 1);
    if (pixels_per_view_unit * distance > min_distance) {
        while (distance > 1) {
            int divisor = get_divisor(distance);
            int result = distance / divisor;
            if (pixels_per_view_unit * result < min_distance) break;
            distance = result;
        }
    } else {
        while (pixels_per_view_unit * distance < min_distance && distance < (1 << 30)) distance *= 2;
    }
    return distance == 0 ? 1 : distance;
}

// 坐标换算：ops.cpp:451-455 的 time_x / x_time（VideoEditor 原样：线性 pps）。
static float time_x(const RulerGeom& g, double t) {
    return g.lanes.x + float(t - g.scroll_t) * float(g.pps);
}
static double x_time(const RulerGeom& g, float x) {
    if (g.pps <= 0) return g.scroll_t;
    return g.scroll_t + (x - g.lanes.x) / g.pps;
}

// 主线最小间距 = max(MIN_MAJOR_LINE_DISTANCE, 最宽标签 + 6)。
// MIN_MAJOR_LINE_DISTANCE = U.v2d_min_gridsize * UI_SCALE_FAC，默认 45
// （DNA_userdef_types.h:1002）；标签宽度用 step=0 测量（get_label_width:465-482）。
static int font_of(const RulerGeom& g) {
    return g.font_px > 0 ? g.font_px : btheme::font_px;
}

static float grid_min_distance(const Ruler& r, double fps, double frame_lo, double frame_hi, int fsize) {
    float w = std::max(r.text_width(ruler_label(std::fabs(frame_lo), fps, 0.0f), fsize),
                       r.text_width(ruler_label(std::fabs(frame_hi), fps, 0.0f), fsize));
    return std::max(45.0f * btheme::scale, w + 6.0f);
}

// 视野内的主网格步长（单位：帧）。base = round(fps)（view2d_draw.cc:560）
static int grid_step_frames(const Ruler& r, const RulerGeom& g, double fps) {
    float view_w = g.lanes.w;
    float view_frames = float(view_w / g.pps * fps);
    float min_dist = grid_min_distance(r, fps, x_time(g, g.lanes.x) * fps,
                                       x_time(g, g.lanes.x + g.lanes.w) * fps, font_of(g));
    return calculate_grid_step(int(std::lround(fps)), view_w, view_frames, min_dist);
}

static void draw_playhead(Ruler& r, const RulerGeom& g, double playhead, double fps, bool time_box);

// ================================================================ 刻度带
// draw.cpp:738-783（draw_timeline_grid + 尺子），trace 那几行已删
static void draw_scrub(Ruler& r, const RulerGeom& g, double playhead, double fps, bool labels = true) {
    if (g.scrub.h <= 0) return;
    r.rect(g.scrub, scrub_back);

    const int fsize = font_of(g);
    const int step = grid_step_frames(r, g, fps);
    const float view_frames = float(g.lanes.w / g.pps * fps);
    const double f_lo = x_time(g, g.lanes.x) * fps;
    const double f_hi = f_lo + view_frames;
    // get_parallel_lines_draw_steps(:167-174)：起点 = ceil(min/step)*step。
    double start = step > 0 ? std::ceil(f_lo / step) * double(step) : 0.0;
    int steps = step > 0 && start <= f_hi ? int(std::floor((f_hi - start) / step)) + 1 : 0;
    if (steps > int(g.lanes.w)) steps = 0;  // steps >= steps_max 时整条网格不画（:206-210）
    const float line_top = std::min(g.scrub.y, g.lanes.y);
    // 网格线贯穿整个 region：scrub 与 lanes 谁在上都行，取两者的并集（两行对调后
    // lanes 跑到了 scrub 上面，写死 "lanes.y + lanes.h" 会得到高度 0）。
    const float line_bot = std::max(g.scrub.y + g.scrub.h, g.lanes.y + g.lanes.h);
    const double fd = 1.0 / fps;

    // 【本项目追加，VideoEditor 没有这一档】一格一张图像：帧宽够大时每帧一根竖线，
    // 打点用的还是同一个 time_x + truncf(...)+0.5 像素对齐，与主线是同一套坐标。
    // 帧宽 < 3px 时不画：线和线之间只剩 2px 空隙，整条刻度带会糊成实心。
    if (step > 1 && g.pps / float(fps) >= 3.0f) {
        for (double fr = std::ceil(f_lo); fr <= f_hi; fr += 1.0) {
            float x = std::truncf(time_x(g, fr * fd)) + 0.5f * btheme::pixelsize;
            r.rect({ x - 0.5f * btheme::pixelsize, line_top, btheme::pixelsize,
                     line_bot - line_top }, seq_grid);
        }
    }
    if (!labels) return;   // 第二行复用：只要背景 + 网格竖线

    // 字号按数字墨迹满行高拟合后，行框（text_height）可能比行高；让纹理在行内居中并交给 region 裁剪，
    // 不能钳到行顶——钳住会把数字下半截裁掉。
    float ty = std::floor(g.scrub.y + (g.scrub.h - float(r.text_height(fsize))) * 0.5f);

    const float pad_x = 2.0f * btheme::scale;
    const float min_gap = 6.0f * btheme::scale;

    // 【本项目追加】两端锚标签：左端 = 视口起点，右端 = 视口终点。
    // 按 step 凑整出来的刻度未必落在轨道两头，缩放成任意比例后两端就会空一截，
    // 看着像"没锁住"；这里把两个端点单独钉在轨道边缘，中间的刻度给它们让位。
    float left_edge = g.scrub.x + pad_x;
    float right_edge = g.scrub.x + g.scrub.w - pad_x;
    if (g.scrub.w > 40.0f * btheme::scale) {
        std::wstring lo = ruler_label(std::floor(f_lo + 0.5), fps, float(step));
        std::wstring hi = ruler_label(std::floor(f_hi + 0.5), fps, float(step));
        float lw0 = r.text_width(lo, fsize);
        float lw1 = r.text_width(hi, fsize);
        if (lw0 + lw1 + min_gap * 2.0f < g.scrub.w) {
            r.text(std::truncf(left_edge), ty, lo, fsize, scrub_text);
            r.text(std::truncf(right_edge - lw1), ty, hi, fsize, scrub_text);
            left_edge += lw0 + min_gap;
            right_edge -= lw1 + min_gap;
        }
    }

    float last_label_right = -1e9f;
    for (int i = 0; i < steps; ++i) {
        double frame = start + i * step;
        float x = std::truncf(time_x(g, frame * fd)) + 0.5f * btheme::pixelsize;
        r.rect({ x - 0.5f * btheme::pixelsize, line_top, btheme::pixelsize, line_bot - line_top },
               seq_grid);
        std::wstring label = ruler_label(frame, fps, float(step));
        float lw = r.text_width(label, fsize);
        // 横向同理：t=0 的标签居中后左半边会跑到轨道外被削掉（只剩"00"）。钳进带内，整字可见。
        float tx = std::truncf(x - lw * 0.5f);
        if (g.scrub.w > lw + pad_x * 2.0f)
            tx = std::clamp(tx, g.scrub.x + pad_x, g.scrub.x + g.scrub.w - lw - pad_x);
        // 已经顶到两端锚标签的位置就整条跳过，宁可刻度稀一点也不糊成一排。
        if (tx < left_edge || tx + lw > right_edge) continue;
        // 【本项目追加】DirectWrite 量出的宽度比实际绘制窄十几像素（Hud.cpp 的 DrawHelp 同款坑），
        // 于是 grid_min_distance 给出的"够宽"间距里，标签仍然会首尾相接糊成一排。
        // 这里不改正步长算法，只在绘制层做一次防重叠：与上一个已画标签不足 6px 就跳过。
        // 刻度线照画、标签变稀——这正是时间轴该有的疏密关系，长片下几乎不触发。
        if (tx < last_label_right + min_gap) continue;
        last_label_right = tx + lw;
        r.text(tx, ty, label, fsize, scrub_text);
    }
}

// ================================================================ 播放头
// draw.cpp:788-839（get_playhead_dimensions + draw_playhead_stalk/box/tip）
// 顺序是 stalk -> box -> tip；框内文字 = TH_TEXT_HI。
// time_box = false：不画顶部时间框与尖角（用户认为那是"光标头上的数字蓝框"，是噪声），
// 竖线改为一根贯穿刻度带与网格区的整线——刻度带里照样能看出播放头在哪一格。
static void draw_playhead(Ruler& r, const RulerGeom& g, double playhead, double fps, bool time_box) {
    if (g.scrub.h <= 0) return;
    const std::wstring str = time_str(playhead, fps);
    const int fsize = font_of(g);
    const float text_w = r.text_width(str, fsize);
    const float outline = std::max(1.0f, std::round(btheme::scale));
    const float text_pad = 4.0f * btheme::scale;
    const float box_min_w = 24.0f * btheme::scale;
    const float box_w = std::max(text_w + 2.0f * text_pad, box_min_w);
    const float box_margin = 1.0f * btheme::scale;   // 带子只剩 16px，上下各留 1px 才放得下字

    // clamp_playhead：框不出带（sequencer_scrubbing_region_draw 传的就是 true）。
    // 没有框时不需要让出半个字宽，竖线贴到轨道两端即可。
    float region_x = time_x(g, playhead);
    if (time_box) {
        float bound_l = g.scrub.x + text_w * 0.5f;
        float bound_r = g.scrub.x + g.scrub.w - text_w * 0.5f;
        region_x = bound_l > bound_r ? bound_r : std::clamp(region_x, bound_l, bound_r);
    } else {
        region_x = std::clamp(region_x, g.scrub.x, g.scrub.x + g.scrub.w);
    }

    // 【本项目改定】播放头竖线按用户要求收到**1px**：它只是"鼠标点到哪一刻"的指针，
    // 不该和进度条抢厚度。外圈仍是 1px 黑边（outline），保证压在蓝色填充上也看得见。
    const float stalk_x0 = std::floor(region_x) - outline;
    const float stalk_x1 = std::floor(region_x) + 1.0f + outline;
    // 竖线从带下缘一直画到时间线 window 区底（Blender 的 stalk_rect.ymax = scrub.ymin、ymin = 0）。
    // 没有时间框时从刻度带顶起画，带子里不留空白。
    // 两行对调后 scrub（时间轴）在下、lanes（网格区）在上：竖线取两者并集，
    // 从最上行顶一直落到底栏底，一根到底（同原来"贯穿两行"的效果）。
    const float band_top = std::min(g.scrub.y, g.lanes.y);
    const float stalk_top = time_box ? (g.scrub.y + g.scrub.h) : band_top;
    const float stalk_bot = std::max(g.scrub.y + g.scrub.h, g.lanes.y + g.lanes.h);
    const float band_bot = g.scrub.y + g.scrub.h;
    const float box_top = g.scrub.y + box_margin - outline;
    const float box_bot = band_bot - box_margin + outline;
    const float tip_top = box_bot - outline;
    const float tip_bottom = band_bot + outline;
    const float tip_half = 6.0f * btheme::scale;

    const RColor fg = playhead_col;
    const RColor bg{ 0, 0, 0, 255 };  // shade(TH_BACK, -20) 的加法结果被夹到 0

    // stalk：先画黑色投影框（bg），再画前景（draw_roundbox_4fv_ex 的 outline 语义）。
    RRect stalk{ stalk_x0, stalk_top, stalk_x1 - stalk_x0, stalk_bot - stalk_top };
    r.rect(stalk, bg);
    r.rect({ stalk.x + outline, stalk.y, stalk.w - outline * 2.0f, stalk.h }, fg);

    RRect box{ region_x - box_w * 0.5f, box_top, box_w + 1.0f, box_bot - box_top };
    if (time_box) {
        r.rect(box, bg);
        // 尖角：不用 roundbox，框内直接一块实心矩形（只留 outline 宽的外框）
        r.rect(box.inset(outline, outline, outline, outline), fg);
        const int th = r.text_height(fsize);
        const float ty_ideal = g.scrub.y + g.scrub.h * 0.5f + int(fsize * 0.38f) - float(th);
        const float ty_lo = box_top + 1.0f;
        const float ty_hi = std::max(ty_lo, box_bot - float(th) - 1.0f);
        r.text(region_x - text_w * 0.5f, std::clamp(ty_ideal, ty_lo, ty_hi), str, fsize,
               seq_text_hi);

        // tip：从框底往下收口到竖线宽度（draw_playhead_tip 的四点三角带）。
        r.tri(region_x - tip_half, tip_top, region_x + tip_half, tip_top,
              stalk_x0 + outline, tip_bottom, fg);
        r.tri(region_x - tip_half, tip_top, stalk_x1 - outline, tip_bottom,
              region_x + tip_half, tip_top, fg);
        r.tri(region_x + tip_half, tip_top, stalk_x1 - outline, tip_bottom,
              stalk_x0 + outline, tip_bottom, fg);
    }
}

// ================================================================ Ruler 本体
void Ruler::Init(Render2D* r2d, float dpi) {
    r2d_ = r2d;
    // Theme.h 的 set_dpi 吃系统 DPI：96 → scale=1.0、font_px=12；
    // 120 → scale=1.25、font_px=15。与本项目 dpi 因子（m_dpi/96）一一对应。
    btheme::set_dpi(int(std::lround(96.0f * dpi)));
}

void Ruler::DrawScrub(const RulerGeom& g, double playhead, double fps) {
    if (!r2d_) return;
    if (fps <= 0.0) fps = 25.0;
    // Blender 的 region 裁剪：刻度只在自己那条矩形里画（render2d.cpp:316-322 的 scissor 栈）。
    // 裁剪框要取 scrub 与 lanes 的并集：两行对调后 lanes 在上、scrub 在下，
    // 还按 "lanes 底 − scrub 顶" 算会得到 0 高，整条刻度和数字都被裁没。
    const float clip_top = std::min(g.scrub.y, g.lanes.y);
    const float clip_bot = std::max(g.scrub.y + g.scrub.h, g.lanes.y + g.lanes.h);
    r2d_->push_clip(Rect{ g.lanes.x, clip_top, g.lanes.w, clip_bot - clip_top });
    draw_scrub(*this, g, playhead, fps);
    r2d_->pop_clip();
}

void Ruler::DrawTrack(const RulerGeom& g, double fps) {
    if (!r2d_) return;
    if (fps <= 0.0) fps = 25.0;
    r2d_->push_clip(Rect{ g.lanes.x, g.lanes.y, g.lanes.w, g.lanes.h });
    draw_scrub(*this, g, 0.0, fps, false);
    r2d_->pop_clip();
}

void Ruler::DrawPlayhead(const RulerGeom& g, double playhead, double fps, bool timeBox) {
    if (!r2d_) return;
    if (fps <= 0.0) fps = 25.0;
    draw_playhead(*this, g, playhead, fps, timeBox);
}

void Ruler::rect(const RRect& r, RColor c) {
    if (!r2d_ || r.w <= 0 || r.h <= 0) return;
    r2d_->rect(r.rc(), c.c());
}

void Ruler::rrect(const RRect& r, float radius, RColor c) {
    if (!r2d_ || r.w <= 0 || r.h <= 0) return;
    r2d_->rrect(r.rc(), radius, c.c());
}

void Ruler::tri(float x0, float y0, float x1, float y1, float x2, float y2, RColor c) {
    if (!r2d_) return;
    r2d_->tri(x0, y0, x1, y1, x2, y2, c.c());
}

float Ruler::text(float x, float y, const std::wstring& s, int size, RColor c) {
    if (!r2d_ || s.empty()) return 0.0f;
    return r2d_->text(x, y, s, size, c.c());
}

float Ruler::text_width(const std::wstring& s, int size) const {
    if (!r2d_ || s.empty()) return 0.0f;
    return r2d_->text_width(s, size);
}

int Ruler::text_height(int size) const {
    if (!r2d_) return size;
    return r2d_->text_height(size);
}

void Ruler::push_clip(const RRect& r) {
    if (!r2d_) return;
    r2d_->push_clip(r.rc());
}

void Ruler::pop_clip() {
    if (!r2d_) return;
    r2d_->pop_clip();
}