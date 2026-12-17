#pragma once
#include <windows.h>
#include <cstdint>
#include <string>

inline constexpr uint32_t kAccentDefault = 0x6E7B6Cu;   // 默认强调色 #6E7B6C（灰绿）

// 配置项：只存界面/开关状态，不存播放进度。
// 落盘位置 = exe 同级目录的 VideoPlayer.ini（绿色程序，不碰注册表、不碰 %APPDATA%）。
struct Settings {
    // ini 里的 left/top/right/bottom 存的是**客户区**（画面区，屏幕坐标），不是外框。
    // 窗口是标准有边框窗口，外框 = 客户区 + 边框厚度；存外框会让重启一次就小一圈边框。
    RECT  rect{ 0, 0, 0, 0 };
    bool  hasRect = false;      // 第一次运行没有历史位置，交给系统 CW_USEDEFAULT
    bool  maximized = false;
    bool  fullscreen = false;   // 真全屏（双击切换：铺满整个显示器，盖住任务栏）
    bool  loop = true;
    bool  muted = false;
    bool  hudHidden = false;    // 底栏隐藏状态也记着（极客风俗：关掉就关掉，别偷偷回来）
    bool  hudReserve = true;    // [playback] hud_reserve：1 = 底栏占位（画面让出底部 100px）；0 = 进度板悬浮，画面满窗
    int   hudAutoHideMs = 3000; // [playback] hud_autohide_ms：进度板自动隐藏毫秒；0 = 关；只在 hud_reserve=0 且播放中生效
    int   cursorHideMs = 2000;  // [playback] cursor_hide_ms：鼠标指针自动隐藏毫秒；0 = 关
    bool  sideArrows = true;    // [playback] side_arrows：1 = 画面左右 ◀ / ▶ 翻页箭头启用；0 = 关闭
    // [theme] accent：强调色，十六进制 #RRGGBB（默认 #6E7B6C）
    uint32_t accentRgb = kAccentDefault;
    std::wstring accentText = L"#6E7B6C";
    bool  savePosOnClose = true; // [playback] save_pos_on_close：1 = 自动保存播放进度（换片/关窗写入 db）；0 = 不自动保存，旧 db 记录不清除
    int   volume = 100;         // [playback] volume：音量 0~100（默认 100）
    bool  audio = true;         // [playback] audio：1（默认）= 启用音轨（mpv aid=auto 解码输出）；0 = 不解码音轨（仅画面）
    std::wstring audioDevice = L"auto";  // [playback] audio_device：mpv audio-device（auto = 跟随系统默认）
    // 续播：双击/拖入/命令行打开同一部片时，从 VideoPlayer.db 里记的位置继续。
    // A/Z 换片与连播**不续播**（那里要的是"从头看下一集"，不是"接着上次"）。
    bool  resume = true;        // [playback] resume
    // 起播计时：只在排查"打开后黑底多久"时开。开了就把下面四个毫秒数写回本文件，
    // 内容不是日志、不落别处、界面一个字都不显示。默认 0 = 连写都不写。
    bool  diagStartup = false;  // [diag] startup
    int   msGfx = 0;            // D3D11 设备 + 交换链就绪（从进程启动算）
    int   msMpv = 0;            // mpv 初始化 + 渲染上下文就绪
    int   msFirst = 0;          // 首帧进交换链
    int   msTotal = 0;          // 窗口显示（Run 里交给外壳之前的最后一步）
    int   msSwitch = 0;         // 最近一次 A/Z（步进换片）PlayIndex 的耗时，毫秒
    // 视频首帧真上屏（mpv 的第一格画面，不是 HUD 空帧）。与 ms_first 的差 = 窗口出现后
    // 还要干瞪着等多久才动。只有 diag 开着才写。
    int   msVideo = 0;
    int   subPx = 0;            // 字幕字号增量（屏幕像素，Alt + / -）
    int   subStep = 2;          // [subtitle] step：Alt + / - 每次放大/缩小的像素（默认 2，范围 1~50）
    int   subShift = 0;         // 字幕垂直位移（屏幕像素，正 = 往上，Alt ↑ / ↓）
    // 键盘快进退的步长按"时长百分比"算（固定秒数在短片里会一步跳完整片）：
    // ←/→ = 0.05%，↑/↓ = 10%。片长不同步长自然不同，ini 里改这两个数即可，不做上下限兜底。
    bool  seekUseSeconds = true;    // [seek] mode：true = 秒；false = 片长比例（两者互斥）
    double seekSecLeft = 5.0;       // [seek] left_sec：秒模式 ← / → 步长
    double seekSecUp = 20.0;        // [seek] up_sec：秒模式 ↑ / ↓ 步长
    double seekPctLeft = 0.05;  // [seek] left_pct
    double seekPctUp = 10.0;    // [seek] up_pct
    double speedStep = 1.0;     // [playback] speed_step：« / » 的调速步长（默认 ±1.0；x1.0 固定 ±0.1）
    double speedMax = 50.0;     // [playback] speed_max：播放速度上限（默认 x50）
    double keySpeedStep = 2.0;  // [playback] key_speed_step：键盘 + / - 的调速步长（默认 ±2.0）
    // 时间轴最深能缩到「画面上可见多少帧」（一格 = 一帧）：底栏右键「放大到上限」、滚轮下限都认它。
    // 数字越小放得越大（每格越宽），越大一次看到的帧越多。
    int   seekMaxFrames = 60;   // [seek] max_frames
    // 三个键的开关（[keys]）：
    bool  escKey = true;             // esc=1 可用（F1 开着先关 F1，否则退出）；0 = 无效
    bool  dblclickFullscreen = true; // dblclick=fullscreen / maximize（双击画面与标题栏）
    bool  enterFullscreen = true;    // enter=fullscreen / maximize（回车）
    bool  restoreSize = false;       // [window] restore_size：1 = 启动恢复 ini 记的窗口尺寸；0 = 固定 1280x720
    bool  restorePos = true;         // [window] restore_pos：1 = 沿用 ini 位置（超出显示器就贴边）；0 = 居中
    int   dblclickMs = 200;          // [keys] dblclick_ms：单击等多久（毫秒）确认不是双击；0 = 不等

    void Load();                // 读 ini（不存在就落一份带中文注解的模板）
    void Save() const;          // 写 ini（只改自己的 key，注释与顺序原样保留）
    const std::wstring& Path() const { return path_; }

private:
    std::wstring path_;         // <exe 目录>\VideoPlayer.ini
};
