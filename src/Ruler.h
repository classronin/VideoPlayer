#pragma once
// 进度条刻度尺：从 E:\GitHub\C\VideoEditor\VideoEditor\src\draw.cpp 原样搬来的
// draw_scrub(:738-783) / draw_playhead(:788-839)，连同它依赖的
// timecode_minimal(:23-56)、ruler_label(:72-84)、get_divisor(:93-106)、
// calculate_grid_step(:108-123)、grid_min_distance(:129-133)、grid_step_frames(:136-142)。
//
// 「画在哪」这一层现在直接就是 VideoEditor 的 Render2D（render2d.h:34-63 的同一套
// rect/rrect/tri/text/push_clip），不再经过 D2D 转译。算法、数值、取整、调用顺序没动。
#include "Common.h"
#include "Render2D.h"

#include <cmath>
#include <string>

// 与 Render2D 的 Color / Rect 同形，便于逐行对照 VideoEditor 的源码
struct RColor {
    uint8_t r = 255, g = 255, b = 255, a = 255;
    RColor() = default;
    RColor(uint8_t R, uint8_t G, uint8_t B, uint8_t A = 255) : r(R), g(G), b(B), a(A) {}
    Color c() const { return Color{ r, g, b, a }; }
};

struct RRect {
    float x = 0, y = 0, w = 0, h = 0;
    RRect() = default;
    RRect(float X, float Y, float W, float H) : x(X), y(Y), w(W), h(H) {}
    RRect inset(float l, float t, float r, float b) const {
        return { x + l, y + t, w - l - r, h - t - b };
    }
    Rect rc() const { return Rect{ x, y, w, h }; }
};

// 时间线几何：对应 VideoEditor 的 a.scrub / a.lanes / a.tl（app.h:332-345）
struct RulerGeom {
    RRect scrub;             // 刻度带：标签写在带里
    RRect lanes;             // 网格区：刻度线从 scrub 顶一直落到这里的底边
    float pps = 60.0f;       // 像素/秒（VideoEditor 的 tl.pps）
    double scroll_t = 0.0;   // 视窗左端时刻（秒）
    int font_px = 0;         // >0 时覆盖 btheme::font_px（HUD 按第三行行高拟合）
};

class Ruler {
public:
    void Init(Render2D* r2d, float dpi);
    void Release() { r2d_ = nullptr; }
    void SetPlayheadColor(RColor c) { playhead_col_ = c; }
    RColor PlayheadColor() const { return playhead_col_; }

    // draw_scrub / draw_playhead 的两个调用点。VideoEditor 里后者是前者的最后一行，
    // 本项目进度填充要压在格子之上、播放头之下，所以拆成两次调用。
    void DrawScrub(const RulerGeom& g, double playhead, double fps);
    // 只画「背景 + 竖网格线」不画刻度文字：给第二行进度条复用第三行同款背景。
    void DrawTrack(const RulerGeom& g, double fps);
    // timeBox = false：只画竖线（播放头贯穿刻度带与网格区），不画顶部时间框与尖角。
    void DrawPlayhead(const RulerGeom& g, double playhead, double fps, bool timeBox = true);

    bool Ready() const { return r2d_ != nullptr; }

    // Render2D 的子集转发（render2d.h:34-63）
    void rect(const RRect& r, RColor c);
    void rrect(const RRect& r, float radius, RColor c);
    void tri(float x0, float y0, float x1, float y1, float x2, float y2, RColor c);
    float text(float x, float y, const std::wstring& s, int size, RColor c);
    float text_width(const std::wstring& s, int size) const;
    int text_height(int size) const;
    void push_clip(const RRect& r);
    void pop_clip();

private:
    Render2D* r2d_ = nullptr;
    RColor playhead_col_{ 0x6E, 0x7B, 0x6C, 255 };   // 强调色（App 按 ini [theme] accent 设置，默认 #6E7B6C）
};