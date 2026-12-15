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
    HudRect btnPrev{}, btnNext{}, btnLoop{}, btnMute{};
    HudRect track{};      // 整条进度条（贯穿下行，两个时间在条内）：既是绘制范围也是命中区
    HudRect frame{};      // 保留：进度条自身就是边界，暂不单独绘制
    HudRect ruler{};      // 刻度带（轨道正上方，与轨道同左右边界）
    HudRect timeCur{}, timeTotal{};
    bool valid = false;
};

struct HudState {
    double pos = 0, dur = 0;
    double fps = 0;                       // 视频源帧率，刻度按它分帧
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

    static HudLayout Compute(float w, float h, float dpi);
    void Draw(float w, float h, const HudState& st);
    // F1 快捷信息：一块居中的覆盖层，两列「键 / 作用」。与进度板互不相干，
    // 底栏隐藏时也照画（它回答的是"这软件怎么用"，不是播放状态）。
    bool DrawHelp(float w, float h, float dpi);   // false = 一个字都没画（装不下），调用方据此关板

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

    Render2D* m_r2d = nullptr;
    Ruler m_ruler;
    float m_dpi = 0;
    float m_rulerDpi = -1;
};