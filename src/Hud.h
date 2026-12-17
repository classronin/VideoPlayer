#pragma once
#include "Common.h"
#include "Ruler.h"

class Render2D;

// 左上原点的像素矩形（原来直接用 D2D1_RECT_F，去掉 D2D 后自带一个同形结构）
struct HudRect {
    float left = 0, top = 0, right = 0, bottom = 0;
    HudRect() = default;
    HudRect(float l, float t, float r, float b) : left(l), top(t), right(r), bottom(b) {}
};

struct HudLayout {
    float dpi = 1.0f;
    float barH = 0;
    HudRect bar{};
    HudRect btnPrev{}, btnNext{};   // ◀ ▶ 暂时隐藏闲置：位置照算，不画不响应（以后要用直接恢复）
    HudRect btnPlay{};              // 第一行居中：播放/暂停（橙色）
    HudRect btnSlow{}, btnFast{};   // 加速/减速按钮：« 减 0.1，» 加 0.1
    HudRect btnLoop{}, btnMute{};
    HudRect timeCur{}, timeTotal{};
    HudRect speed{};      // 第一行：倍速数值 x1.0（左对齐在 « 与 » 之间）
    HudRect track{};      // 第二行：整条进度条（既是绘制范围也是命中区）
    HudRect frame{};      // 保留：进度条自身就是边界，暂不单独绘制
    HudRect ruler{};      // 第三行：时间轴刻度/网格/播放头，与进度条同左右边界
    int timeSize = 0, iconSize = 0, symSize = 0, rulerSize = 0;   // 按行高拟合出的字号（满行高）
    bool valid = false;
};

struct HudState {
    double pos = 0, dur = 0;
    double fps = 0;                       // 视频源帧率，刻度按它分帧
    double speed = 1.0;                   // 播放倍速（第一行 » x1.0）
    double viewStart = 0, viewSpan = 0;   // 时间轴可视窗口
    bool paused = false;
    bool enabled = false;                 // 有视频源才启用：无视频时整块只画灰、不接操作
    bool loop = true;
    bool muted = true;
    bool hoverBar = false;
    float hoverX = 0;
    bool dragging = false;
    float dpi = 1.0f;
};

class Hud {
public:
    bool Init(Render2D* r2d);
    void Shutdown();

    HudLayout Compute(float w, float h, float dpi) const;
    void Draw(float w, float h, const HudState& st);
    // F1 快捷信息：一块居中的覆盖层，两列「键 / 作用」。与进度板互不相干，
    // 底栏隐藏时也照画（它回答的是"这软件怎么用"，不是播放状态）。
    bool DrawHelp(float w, float h, float dpi, bool escOn, bool enterFull, bool dblFull);   // false = 一个字都没画（装不下），调用方据此关板
    // 左右侧边悬停的翻页箭头：160×160、距边 50，白填充 75% 透明无描边；side = -1 左（◀）/+1 右（▶）。
    void DrawSideArrows(float w, float h, float dpi, int side, bool enabled);

private:
    void SyncDpi(float dpi);
    // 单行文字：从 (x, y) 顶左落下，size 是像素字号
    void TextAt(float x, float y, const std::wstring& s, int size, Color c,
                const wchar_t* face = nullptr);
    // 带 1px 黑描边的文字（时间码压在进度条上，不描边会和轨道线糊在一起）
    void TextOutlined(float x, float y, const std::wstring& s, int size, Color c);
    // 在矩形里水平居中、垂直居中
    void TextCenter(const HudRect& rc, const std::wstring& s, int size, Color c,
                    const wchar_t* face = nullptr);
    void Icon(const HudRect& rc, const wchar_t* glyph, int size, Color c);
    // 自制矢量双尖角（« / »）：字体里的引号符号天生很小，按行高自绘才够大够硬。
    void StrokeSegment(float x0, float y0, float x1, float y1, float th, Color c);
    void DoubleChevron(const HudRect& rc, int dir, Color c);
    // 自绘播放/暂停图标：实心三角 + 加粗双竖线（不再用 MDL2，避免空心与细线）
    void DrawPlayPause(const HudRect& rc, bool paused, Color c);
    // 实心三角箭头（dir=-1 左◀ / +1 右▶）：居中在 rc 里，halfH/ halfW 为半高/半宽；
    // outline 为真时先垫一圈 1px 的 outCol 再画填充色。
    void Tri(const HudRect& rc, int dir, float halfW, float halfH, Color c, bool outline = false, Color outCol = Color{ 255, 255, 255, 255 });

    Render2D* m_r2d = nullptr;
    Ruler m_ruler;
    float m_dpi = 0;
    float m_rulerDpi = -1;
};