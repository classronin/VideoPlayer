#pragma once
#include "Common.h"
#include "Ruler.h"
#include <string>
#include <vector>
#include <mutex>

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
    HudRect btnPrev{}, btnNext{};   // 第一行播放/暂停左右 ◀ / ▶（与 A/Z 同功能：上/下一个文件）
    HudRect sepPrev{}, sepNext{};   // 第一行播放/暂停左右竖线（白 85%，高度同播放/暂停）
    HudRect btnPlay{};              // 第一行居中：播放/暂停（橙色）
    HudRect btnSlow{}, btnFast{};   // 加速/减速按钮：« 减 0.1，» 加 0.1
    HudRect btnLoop{}, btnMute{};
    HudRect btnSub{};  // 第一行：声音图标左侧的字幕轨道按钮（图标 + 当前/总数）
    float subIconW = 0; // 字幕按钮里图标占宽
    HudRect btnAudio{}; // 第一行：字幕按钮右侧的音轨按钮（图标 + 当前/总数）
    float audioIconW = 0; // 音轨按钮里图标占宽
    HudRect volBar{}; // 第一行声音图标右侧的常显 0~100% 音量条（宽 100·dpi）
    HudRect volHit{}; // 音量条有效点击/拖动区（上下扩到第一行全高）
    HudRect timeCur{}, timeTotal{};
    HudRect speed{};      // 第一行：倍速数值 x1.0（左对齐在 « 与 » 之间）
    HudRect track{};      // 第二行：整条进度条（既是绘制范围也是命中区）
    HudRect frame{};      // 保留：进度条自身就是边界，暂不单独绘制
    HudRect ruler{};      // 第三行：时间轴刻度/网格/播放头，与进度条同左右边界
    int timeSize = 0, clockSize = 0, iconSize = 0, symSize = 0, rulerSize = 0;   // 按行高拟合出的字号（满行高）
    int subIconSize = 0, subTextSize = 0;                         // 字幕按钮内的图标/数字字号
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
    int volume = 100;
    int subTotal = 0;                     // 内置文本字幕轨总数
    int subCur = -1;                      // 当前内置字幕轨（-1 = 关）
    int audioTotal = 0;                   // 视频音频轨总数（mpv track-list）
    int audioCur = -1;                    // 当前音频轨（-1 = 关/未选）
    float dpi = 1.0f;
};

// F2 设置面板的一行（Header 只画分组标题；其余行由 App 提供值，Hud 负责画控件并记录命中区）
enum class HudSetKind { Header, Toggle, Slider, Number, Color, Select };
// 一行内的命中分区（替代魔数 0/1/2/3）：Control = 开关/选择框/颜色色块，Slider = 滑块轨道，
// Field = 数值/颜色输入框，None = 行内空白（只吞事件，不动作、不改焦点）
enum class SetPart { None = 0, Control, Slider, Field };
inline constexpr int kSetResetId = -2;   // F2 标题栏「重置」按钮（标题栏关闭 X 用 id 0）

struct HudSetRow {
    int id = -1;
    HudSetKind kind = HudSetKind::Header;
    std::wstring text;            // Header = 分组标题；其余 = 设置名
    std::wstring note;            // 行尾浅色备注（如 重启生效）
    bool on = false;              // Toggle
    float norm = 0.0f;            // Slider 0..1
    std::wstring value;           // 显示值（滑块/数值/选择/颜色）
    bool editing = false;         // 正在输入
    std::wstring edit;            // 输入中的文本
    int editCaret = 0;            // 输入光标（0..字符数）
    int editSelA = 0, editSelB = 0;   // 选区锚点/光标（取 min/max 为高亮区间）
    bool invalid = false;
    Color swatch{ 255, 255, 255, 255 };   // Color 色块
};

// F2 强调色拾色器（自绘；与 F1/F2/右键菜单同款：黑半透明 + 纯白，不吃主题色）
// 配色逻辑借 ReactOS/Wine comdlg32 colordlg.c：SV 方块 + 垂直色相条 + 48 预设 + 16 自定义。
struct HudPicker {
    float hue = 0.0f;               // 0..360
    float sat = 0.0f, val = 1.0f;   // 0..1
    uint32_t rgb = 0x6E7B6C;        // 当前色（预览/hex）
    uint32_t origRgb = 0x6E7B6C;    // 打开时的原色
    uint32_t custom[16]{};          // 自定义色槽（0xRRGGBB）
    uint32_t customMask = 0;        // bit i = custom[i] 已占用
};
enum PickPart { kPickNone = 0, kPickSV, kPickHue, kPickPreset, kPickCustom, kPickAdd, kPickOk, kPickCancel };

class Hud {
public:
    bool Init(Render2D* r2d);
    void Shutdown();
    void SetAccent(Color c);   // [theme] accent：仅底栏（进度、播放键、倍速、循环、播放头）

    HudLayout Compute(float w, float h, float dpi) const;      // 仅渲染线程：会读 Render2D 字体缓存
    HudLayout HitLayout(float w, float h, float dpi) const;    // 仅 UI 线程：返回渲染线程最近快照；未命中时用纯数学估算，绝不碰 Render2D
    void Draw(float w, float h, const HudState& st);
    // F1 快捷信息：一块居中的覆盖层，两列「键 / 作用」。与进度板互不相干，
    // 底栏隐藏时也照画（它回答的是"这软件怎么用"，不是播放状态）。
    bool DrawHelp(float w, float h, float dpi, bool escOn, bool enterFull, bool dblFull,
                  const wchar_t* seekLR, const wchar_t* seekUD, int subStep);   // false = 一个字都没画（装不下），调用方据此关板
    // F1 面板标题行右侧的白色 X：DrawHelp 记录位置，App 点击命中就关掉 F1。
    bool HelpCloseHit(float x, float y) const {
        return x >= m_helpClose.left && x <= m_helpClose.right &&
               y >= m_helpClose.top && y <= m_helpClose.bottom;
    }
    // 居中列表菜单（右键字幕按钮 = 字幕轨道；右键声音按钮 = 音频设备）：照 mpv console.lua selectable 面板。
    void DrawMenu(float w, float h, float dpi, const std::wstring& title,
                  const std::vector<std::wstring>& items, int selected, int first, int hover);
    // 当前窗口高度能容纳的菜单行数（与 DrawMenu 用同一套 mpv 行高/边距公式推导）。
    static int MenuRowCapacity(float h, float dpi);
    // 命中：>=0 项序号（绝对序号）；-1 在面板外（点击关闭）；-2 在面板内但没点到项。
    int MenuHit(float x, float y) const;

    // F2 设置面板（模态；鼠标事件由 App 全拦截，不透传到底下画面/底栏）
    static int SettingsRowCapacity(float h, float dpi);
    // hotId/hotPart = 鼠标悬停控件（只亮控件自身，离开即灭）；dragId = 正在拖的滑块 id；
    // focusId/showFocus = 键盘焦点行（只有发生过键盘操作才显示整行焦点条）
    void DrawSettings(float w, float h, float dpi, const std::vector<HudSetRow>& rows,
                      int first, int hotId, SetPart hotPart, int dragId, int focusId, bool showFocus);
    // 命中：只认真正的控件（Aseprite pick / ImGui ItemHoverable：命中的是控件本身，不是整行）；
    // 面板内空白/标题均返回 false，由 App 的 m_setOpen 模态分支统一吞掉。
    bool SettingsHit(float x, float y, int& id, SetPart& part) const;
    bool SettingsSliderRect(int id, HudRect& out) const;
    // 编辑框内鼠标 x → 字符插入位置（用渲染线程发布的字符前缀宽度表）
    bool SettingsEditCaretAt(float x, int expectLen, int& idx) const;
    // Select 下拉列表（叠在 F2 面板上层）：按该行控件框锚定，上方/下方自动选边
    void DrawSelectDropdown(float w, float h, float dpi, int id, const std::vector<std::wstring>& items,
                            int selected, int hover);
    // 命中：>=0 选项序号；-1 面板外；-2 面板内空白
    int SelectDropHit(float x, float y) const;
    // 强调色拾色器：与 F2 同一个 canvasH 居中、同一套黑底/圆角/字号比例；命中区记在 m_pickHits。
    void DrawPicker(float w, float h, float dpi, const HudPicker& pk);
    // 命中：part = PickPart，idx = 预设/自定义槽位；未命中任何控件返回 false（面板内空白也为 false，由 App 吞掉）
    bool PickerHit(float x, float y, int& part, int& idx) const;
    // 取 SV 方块 / 色相条的矩形（拖拽换算用）：part = kPickSV / kPickHue
    bool PickerRegion(int part, HudRect& out) const;
    static uint32_t PickerPreset(int idx);   // 48 色预设表（ReactOS/Wine predefcolors，0xRRGGBB）
    // 左右侧边悬停的翻页箭头：160×160、距边 50，白填充 75% 透明无描边；side = -1 左（◀）/+1 右（▶）。
    void DrawSideArrows(float w, float h, float dpi, int side, bool enabled);

private:
    Color Accent() const { return m_accent; }
    void SyncDpi(float dpi);
    HudLayout ComputeWith(Render2D* r2d, float w, float h, float dpi) const;
    mutable std::mutex m_layoutMx;
    mutable HudLayout m_layoutSnap;
    mutable float m_snapW = -1, m_snapH = -1, m_snapDpi = -1;
    Color m_accent{ 110, 123, 108, 255 };   // [theme] accent，默认 #6E7B6C（灰绿）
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
    void DoubleChevron(const HudRect& rc, int dir, Color c, float vInset = 0.0f, float thInset = 0.0f);
    // 自绘播放/暂停图标：实心三角 + 加粗双竖线（不再用 MDL2，避免空心与细线）
    void DrawPlayPause(const HudRect& rc, bool paused, Color c);
    // 实心三角箭头（dir=-1 左◀ / +1 右▶）：居中在 rc 里，halfH/ halfW 为半高/半宽；
    // outline 为真时先垫一圈 1px 的 outCol 再画填充色。
    void Tri(const HudRect& rc, int dir, float halfW, float halfH, Color c, bool outline = false, Color outCol = Color{ 255, 255, 255, 255 });

    Render2D* m_r2d = nullptr;
    Ruler m_ruler;
    HudRect m_helpClose{};
    HudRect m_menuPanel{};
    std::vector<HudRect> m_menuItems;
    int m_menuFirstShown = 0;
    float m_dpi = 0;
    float m_rulerDpi = -1;
    struct SetWidget {
        int id = -1;
        SetPart part = SetPart::None;
        HudRect r{};
    };
    HudRect m_setPanel{};
    std::vector<SetWidget> m_setWidgets;
    int m_editPubId = -1;          // 渲染线程发布的正在编辑字段 id
    int m_editPubLen = 0;          // 发布时文本字符数（与 App 当前文本长度一致才可用）
    float m_editPubX = 0;          // 该字段文本左边界
    std::vector<float> m_editCum;  // 字符前缀宽度（m_editCum[i] = 前 i 个字符宽）
    HudRect m_dropPanel{};
    std::vector<HudRect> m_dropItems;
    int m_dropFirst = 0;
    mutable std::mutex m_hitMx;   // 渲染线程发布命中控件表 / UI 线程读取，共用此锁防 vector 重建竞态
    HudRect m_pickPanel{}, m_pickSv{}, m_pickHue{};
    struct PickHit {
        int part = 0;
        int idx = -1;
        HudRect r{};
    };
    std::vector<PickHit> m_pickHits;
};