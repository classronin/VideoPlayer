#pragma once
#include <windows.h>
#include <string>

// 配置项：只存界面/开关状态，不存播放进度。
// 落盘位置 = exe 同级目录的 VideoPlayer.ini（绿色程序，不碰注册表、不碰 %APPDATA%）。
struct Settings {
    // ini 里的 left/top/right/bottom 存的是**客户区**（画面区，屏幕坐标），不是外框。
    // 存外框会让无边框（外框=客户区）与有边框（外框=客户区+边框）两套口径互相打架，
    // 重启一次窗口就小一圈边框。
    RECT  rect{ 0, 0, 0, 0 };
    bool  hasRect = false;      // 第一次运行没有历史位置，交给系统 CW_USEDEFAULT
    bool  maximized = false;
    bool  borderless = false;   // 无边框窗口（F11 切换，尺寸/位置不变，仍可拖边改大小）
    bool  fullscreen = false;   // 真全屏（双击切换：无边框 + 铺满整个显示器，盖住任务栏）
    bool  loop = true;
    bool  muted = true;
    bool  hudHidden = false;    // 底栏隐藏状态也记着（极客风俗：关掉就关掉，别偷偷回来）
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
    int   subShift = 0;         // 字幕垂直位移（屏幕像素，正 = 往上，Alt ↑ / ↓）
    // 键盘快进退的步长按"时长百分比"算（固定秒数在短片里会一步跳完整片）：
    // ←/→ = 0.05%，↑/↓ = 10%。片长不同步长自然不同，ini 里改这两个数即可，不做上下限兜底。
    double seekPctLeft = 0.05;  // [seek] left_pct
    double seekPctUp = 10.0;    // [seek] up_pct
    // 帧仓预算（MB）。播放头身后 1 秒 + 身前 8 帧都靠它装；装不下的那部分只能现解。
    // 1080p 一帧 3.1MB、4K 一帧 12.7MB：256MB 在 1080p 约 80 帧、4K 约 20 帧。
    int   cacheMB = 256;        // [cache] mb
    int   cachePx = 0;          // [cache] px 入仓帧宽度（0 = 跟随窗口）

    void Load();                // 读 ini（不存在就落一份带中文注解的模板）
    void Save() const;          // 写 ini（只改自己的 key，注释与顺序原样保留）
    const std::wstring& Path() const { return path_; }

private:
    std::wstring path_;         // <exe 目录>\VideoPlayer.ini
};
