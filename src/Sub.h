#pragma once
// 字幕：libass 渲染（.ass/.ssa 原生解析，.srt/.vtt 等经 FFmpeg 字幕解码器转成 ASS chunk）。
// 参照实现：mpv sub/ass_mp.c（库/渲染器/字体初始化）、sub/sd_ass.c（ass_process_chunk 喂事件）、
// sub/lavc_conv.c（avcodec_decode_subtitle2 得到 ASS 行）。颜色位序同样取自 mpv sub/draw_bmp.c:299-302。
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_set>
#include <vector>

#include <ass/ass_types.h>

class Sub {
 public:
  ~Sub();

  bool Init();                       // 库 + 渲染器 + 字体提供者（Win32 走 DirectWrite/GDI）
  void Shutdown();

  bool Load(const std::wstring& path);
  void Unload();
  // 内嵌字幕轨（mkv 里的文本字幕）：头来自 FFmpeg 解码器（ass 用脚本自带样式，
  // srt 等用我们自己的样式表），事件由 Player 解封装线程产出、这里逐条 ass_process_chunk。
  // 参照 mpv sub/sd_ass.c：ass_process_codec_private + ass_process_chunk。
  bool BeginEmbedded(const std::string& header, bool assScript, int frameH);
  void FeedAss(long long startMs, long long durMs, const char* line);
  // seek 之后把 libass 里已有事件全丢掉：解封装线程会从关键帧重读，同一条 cue 会再喂一遍，
  // 不清就是"同一条字幕堆成两三行"。mpv 的同款开关是 --sub-clear-on-seek
  // （DOCS/man/options.rst:3049：关掉跨 seek 的字幕缓存）。只对内嵌流式轨有意义，
  // 静态文件轨（整份已解析完）清了就没了，所以那种不动。
  void FlushEvents();
  bool Embedded() const { return embedded_; }
  bool Loaded() const { return track_ != nullptr; }
  const std::wstring& Path() const { return path_; }
  // 字号增量 / 垂直位移（都是屏幕像素）：Alt + - 与 Alt ↑ ↓ 用，对 ASS / srt / 内嵌一视同仁。
  // 字号走 libass 的 ass_set_font_scale（= mpv --sub-scale，文档明说"对 ASS 也生效"），
  // 位移由 App 在合成时按像素偏移（libass 的 line_position 是屏幕高度百分比，做不到 2px 一格）。
  void SetAdjust(int fontPx, int shiftPx);
  int ShiftPx() const { return adjShift_; }

  // 渲染 t 秒的字幕。坐标系现在就是**窗口客户区**（frameW×frameH）：
  // 字幕不再跟着画面缩放/平移，锚定在窗口底部，缩放只影响视频本身。
  // bottomMargin = 底栏高度（像素）：照 mpv sd_ass.c:544/581 的 ass_set_margins + ass_set_use_margins，
  // 把字幕顶到被遮区域之上。
  // 返回 true 表示本帧有内容可画（Bx/By/Bw/Bh + Pixels 为紧贴字幕的 bbox，BGRA 直通 alpha）。
  bool Render(double t, int frameW, int frameH, int bottomMargin = 0);
  int Bx() const { return bx_; }
  int By() const { return by_; }
  int Bw() const { return bw_; }
  int Bh() const { return bh_; }
  const uint8_t* Pixels() const { return px_.data(); }
  // 内容版本号：变一次 +1，Render2D::image 用它跳过重复上传
  uint64_t Token() const { return token_; }

 private:
  bool LoadAss(const std::wstring& path);
  bool LoadText(const std::wstring& path, int frameH);
  void FreeTrack();
  static float OutlineForHeight(int frameH);
  void SyncFontScale(int frameH);   // 按 adjPx_ 与画面高重算并下发 ass_set_font_scale

  ASS_Library* lib_ = nullptr;
  ASS_Renderer* ren_ = nullptr;
  ASS_Track* track_ = nullptr;
  std::wstring path_;
  std::wstring srcPath_;   // 文本字幕的源文件：画面高度一变就按新描边重建 track
  bool textMode_ = false;  // true = 我们自己的样式表（srt 家族），可改描边/字号/位移；false = 脚本自带样式的 .ass
  bool embedded_ = false;  // 当前 track 来自"内嵌字幕轨"（不按画面高度重建，事件是流式喂的）
  int adjPx_ = 0;          // 字号增量（屏幕像素）
  int adjShift_ = 0;       // 垂直位移（屏幕像素，正 = 往上）；实际偏移在 App 合成时施加
  double fontScale_ = -1;  // 上次下发的 ass_set_font_scale（-1 = 还没设过）

  std::vector<uint8_t> px_;   // bbox 区域的 BGRA（直通 alpha）
  // 已经喂给 libass 的 cue（按「起点+时长+正文」认）：libass 只按 ReadOrder 判重，
  // 而 ReadOrder 是每个解码器实例各自数的，同一句从两条路进来会叠成两行。
  std::unordered_set<uint64_t> seen_;
  std::deque<uint64_t> seenQ_;
  int bx_ = 0, by_ = 0, bw_ = 0, bh_ = 0;
  int fw_ = 0, fh_ = 0;       // 上次设置给 libass 的画面尺寸
  int mb_ = -1;               // 上次设置的底部保留高度
  uint64_t token_ = 0;
};