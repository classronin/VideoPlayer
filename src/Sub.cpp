#include "Sub.h"
#include "Util.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include <ass/ass.h>

extern "C" {
#include "libavformat/avformat.h"
#include "libavcodec/avcodec.h"
}

// .srt/.vtt/.sub 交给 FFmpeg 字幕解码器，它产出的是「chunk」格式事件：
//   ReadOrder,Layer,Style,Name,MarginL,MarginR,MarginV,Effect,Text
// 时间由 ass_process_chunk 单独给（libass ass.c:1304-1356 就是这么切字段的）。
// 所以 [Events] Format 必须是标准那行，前 3 个字段（Layer/Start/End）会被跳过。
// 样式自己给：FFmpeg 默认头是 Arial 16（libavcodec/ass.h:28-42），中文会掉字；
// PlayRes 仍用 384×288（与 FFmpeg 一致），字号 17 脚本像素。
// 描边只留 BorderStyle=1 / Shadow=0：一个描边效果，没有背景板、没有阴影。
// Outline 单位是脚本像素，要「屏幕上永远 1px」就得写成 PlayResY / 画面高（见 OutlineForHeight）。
// 字号/垂直位移在这里只做字号：位移是 2px 一格的精确量，libass 的 line_position 是
// 屏幕高度百分比（ass_render.c:2937 按 scr_top/scr_bottom 插值），给不出整数像素，
// 所以位移改成合成阶段偏移（App 里画的时候挪 By）。
// 字号本身是脚本像素，按 288/H 折算，屏幕上永远是「17·H/288 + 增量」像素。
static std::string BuildTextHeader(int frameH) {
  const float k = (frameH > 0) ? 288.0f / (float)frameH : 288.0f / 1080.0f;
  const float font = 17.0f;
  const float marginV = 24.0f;
  char style[512];
  snprintf(style, sizeof(style),
           "Style: Default,Microsoft YaHei,%.2f,&H00FFFFFF,&H000000FF,&H00000000,&H00000000,"
           "0,0,0,0,100,100,0,0,1,%.3f,0,2,20,20,%.2f,1\n", font, k, marginV);
  return "[Script Info]\n"
         "ScriptType: v4.00+\n"
         "PlayResX: 384\n"
         "PlayResY: 288\n"
         "WrapStyle: 0\n"
         "ScaledBorderAndShadow: yes\n"
         "\n"
         "[V4+ Styles]\n"
         "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, "
         "BackColour, Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, "
         "BorderStyle, Outline, Shadow, Alignment, MarginL, MarginR, MarginV, Encoding\n" +
         std::string(style) +
         "\n"
         "[Events]\n"
         "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text\n";
}

float Sub::OutlineForHeight(int frameH) {
  // 脚本像素 = 屏幕像素 × PlayResY / 画面高；要 1 屏幕像素 → 288 / 画面高
  return frameH > 0 ? 288.0f / (float)frameH : 288.0f / 1080.0f;
}

static bool EndsWithNoCase(const std::wstring& s, const wchar_t* tail) {
  const size_t n = wcslen(tail);
  return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, tail) == 0;
}

Sub::~Sub() { Shutdown(); }

bool Sub::Init() {
  if (lib_) return true;
  lib_ = ass_library_init();
  if (!lib_) return false;
  ass_set_extract_fonts(lib_, 1);
  ren_ = ass_renderer_init(lib_);
  if (!ren_) { ass_library_done(lib_); lib_ = nullptr; return false; }
  // Win32 桌面构建的 libass 只有 DirectWrite/GDI 提供者（meson.build:196-216），
  // 传 AUTODETECT 即可；default_family 给中文字族，缺字面时也有东西可用。
  ass_set_fonts(ren_, nullptr, "Microsoft YaHei", ASS_FONTPROVIDER_AUTODETECT, nullptr, 1);
  ass_set_hinting(ren_, ASS_HINTING_LIGHT);
  ass_set_margins(ren_, 0, 0, 0, 0);
  ass_set_use_margins(ren_, 0);
  ass_set_line_position(ren_, 0.0);
  return true;
}

void Sub::Shutdown() {
  FreeTrack();
  if (ren_) { ass_renderer_done(ren_); ren_ = nullptr; }
  if (lib_) { ass_library_done(lib_); lib_ = nullptr; }
  px_.clear();
  bx_ = by_ = bw_ = bh_ = 0;
  fw_ = fh_ = 0;
  mb_ = -1;
}

void Sub::FreeTrack() {
  if (track_) { ass_free_track(track_); track_ = nullptr; }
  seen_.clear();
  seenQ_.clear();
  path_.clear();
  embedded_ = false;
  px_.clear();
  bx_ = by_ = bw_ = bh_ = 0;
}

void Sub::Unload() { FreeTrack(); }

// 内嵌字幕轨：建空 track + 喂 ASS 头，之后事件由 Player 逐条喂进来。
bool Sub::BeginEmbedded(const std::string& header, bool assScript, int frameH) {
  if (!Init()) return false;
  FreeTrack();
  ASS_Track* tr = ass_new_track(lib_);
  if (!tr) return false;
  tr->track_type = ASS_Track::TRACK_TYPE_ASS;
  // .ass/.ssa 用容器里带过来的脚本头（样式、PlayRes 都是作者定的）；
  // srt 等解码器给的默认头是 Arial 16，中文会掉字，所以换成我们自己的样式表（同 LoadText）
  const std::string h = (assScript && !header.empty()) ? header : BuildTextHeader(frameH);
  ass_process_codec_private(tr, h.c_str(), (int)h.size());
  // 1 = 用包里的 ReadOrder 判重（libass 默认值，也是 mpv 的默认：DOCS/man/options.rst:3049
  // 说 ReadOrder「libass 用它快速消除重复」）。之前这里写 0 = 不求判重，seek 回读的字幕包
  // 就一条条叠进 track，同一条字幕能画出两三行。
  ass_set_check_readorder(tr, 1);
  track_ = tr;
  textMode_ = false;                // 不按画面高度重建：事件是流式的，重建会把已喂的全丢掉
  embedded_ = true;
  srcPath_.clear();
  fontScale_ = -1;                  // 新 track 的 PlayRes 可能变了，字号比例要重算
  return true;
}

void Sub::FlushEvents() {
  if (!track_) return;
  // 静态文件轨整份事件都在内存里，清了就没了；只有内嵌流式轨需要（也只能）清
  if (!embedded_) return;
  ass_flush_events(track_);   // 同时清掉 ReadOrder 位图（ass.c: ass_flush_events）
  // 我们自己的判重表也要跟着清：清完之后同一句是可以再喂一遍的（那是新的一份事件）
  seen_.clear();
  seenQ_.clear();
}

// 同一条 cue 只许进 libass 一次。
// libass 自己的判重只看 chunk 里的 ReadOrder（ass.c:1343-1345），而 ReadOrder 是
// **每个解码器实例**自己数的：同一句从两条路喂进来（主解封装一路 + 换轨/定位时的回读）
// 会带两个不同的号，判重失效、同一句叠成两行。所以按「起点+时长+正文」自己认一次。
void Sub::FeedAss(long long startMs, long long durMs, const char* line) {
  if (!track_ || !line || !*line) return;
  const size_t n = strlen(line);
  uint64_t h = 1469598103934665603ull;
  auto mix = [&h](const void* p, size_t k) {
    const unsigned char* b = (const unsigned char*)p;
    for (size_t i = 0; i < k; ++i) { h ^= b[i]; h *= 1099511628211ull; }
  };
  mix(&startMs, sizeof(startMs));
  mix(&durMs, sizeof(durMs));
  mix(line, n);
  if (!seen_.insert(h).second) return;   // 这一条已经喂过
  seenQ_.push_back(h);
  if (seenQ_.size() > 8192) { seen_.erase(seenQ_.front()); seenQ_.pop_front(); }
  ass_process_chunk(track_, line, (int)n, startMs, durMs);
}

bool Sub::Load(const std::wstring& path) {
  if (!Init()) return false;
  FreeTrack();
  srcPath_ = path;
  textMode_ = !(EndsWithNoCase(path, L".ass") || EndsWithNoCase(path, L".ssa"));
  const bool ok = textMode_ ? LoadText(path, fh_ > 0 ? fh_ : 1080) : LoadAss(path);
  if (ok) { path_ = path; fontScale_ = -1; }
  else srcPath_.clear();
  return ok;
}

// 字号增量（屏幕像素）：对 srt / 内嵌 / .ass 一视同仁，走 libass 的 font_scale
// （= mpv --sub-scale，DOCS/man/options.rst:2574 明说"对 ASS 字幕也生效"）。
// 基准字号：文本轨是我们自己的 17 脚本像素（→ 17·H/288 屏幕像素）；
// .ass / 内嵌用脚本自己的 default style，按 PlayResY 折到屏幕像素，这样"2px 一格"是真 2px。
void Sub::SetAdjust(int fontPx, int shiftPx) {
  adjPx_ = fontPx;
  adjShift_ = shiftPx;
}

void Sub::SyncFontScale(int frameH) {
  if (!ren_ || frameH <= 0) return;
  double base = 17.0 * (double)frameH / 288.0;
  if (track_ && track_->PlayResY > 0 && track_->n_styles > 0) {
    int sid = track_->default_style;
    if (sid < 0 || sid >= track_->n_styles) sid = 0;
    const double fs = track_->styles[sid].FontSize;
    if (fs > 0.5) base = fs * (double)frameH / (double)track_->PlayResY;
  }
  if (base < 1.0) base = 1.0;
  double scale = (base + (double)adjPx_) / base;
  scale = std::clamp(scale, 0.2, 6.0);
  if (std::fabs(scale - fontScale_) < 1e-4) return;
  ass_set_font_scale(ren_, scale);
  fontScale_ = scale;
}

// 原生 ASS/SSA：整份交给 libass，样式、定位、特效都由脚本自己决定。
bool Sub::LoadAss(const std::wstring& path) {
  const std::string u8 = WideToUtf8(path);
  // codepage = NULL：不转码，由 libass 按 BOM/UTF-8 自行判断（ass.c:1643-1663 只在非 NULL 时调 iconv）
  ASS_Track* tr = ass_read_file(lib_, u8.c_str(), nullptr);
  if (!tr) return false;
  ass_set_check_readorder(tr, 1);   // 静态文件按文件序，允许 libass 用读序判重
  track_ = tr;
  return true;
}

// 文本字幕：libavformat 拆 cue → libavcodec 字幕解码器出 ASS chunk → ass_process_chunk 落事件。
bool Sub::LoadText(const std::wstring& path, int frameH) {
  const std::string u8 = WideToUtf8(path);
  AVFormatContext* fmt = nullptr;
  if (avformat_open_input(&fmt, u8.c_str(), nullptr, nullptr) < 0) return false;
  if (avformat_find_stream_info(fmt, nullptr) < 0) { avformat_close_input(&fmt); return false; }

  int sidx = -1;
  for (unsigned i = 0; i < fmt->nb_streams; ++i) {
    if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_SUBTITLE) { sidx = (int)i; break; }
  }
  if (sidx < 0) { avformat_close_input(&fmt); return false; }

  AVStream* st = fmt->streams[sidx];
  const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
  AVCodecContext* cc = dec ? avcodec_alloc_context3(dec) : nullptr;
  if (!cc || avcodec_parameters_to_context(cc, st->codecpar) < 0 || avcodec_open2(cc, dec, nullptr) < 0) {
    if (cc) avcodec_free_context(&cc);
    avformat_close_input(&fmt);
    return false;
  }
  cc->pkt_timebase = st->time_base;

  ASS_Track* tr = ass_new_track(lib_);
  if (!tr) { avcodec_free_context(&cc); avformat_close_input(&fmt); return false; }
  tr->track_type = ASS_Track::TRACK_TYPE_ASS;
  const std::string header = BuildTextHeader(frameH);
  ass_process_codec_private(tr, header.c_str(), (int)header.size());
  // 1 = 按 ReadOrder 判重：srt 解码器的 readorder 是自增的（libavcodec/srtdec.c:87
  // `s->readorder++`），一份文件里唯一，所以正常读取时一条都不会被误丢；
  // 万一以后改成流式重读，它也能顶住重复。
  ass_set_check_readorder(tr, 1);

  bool any = false;
  AVPacket* pkt = av_packet_alloc();
  AVSubtitle sub{};
  const AVRational ms{1, 1000};
  while (pkt && av_read_frame(fmt, pkt) >= 0) {
    if (pkt->stream_index == sidx && pkt->size > 0) {
      int got = 0;
      if (avcodec_decode_subtitle2(cc, &sub, &got, pkt) >= 0 && got) {
        const long long pktMs = pkt->pts == AV_NOPTS_VALUE ? 0 : av_rescale_q(pkt->pts, st->time_base, ms);
        const long long pktDur = pkt->duration > 0 ? av_rescale_q(pkt->duration, st->time_base, ms) : 0;
        for (unsigned r = 0; r < sub.num_rects; ++r) {
          const char* line = sub.rects[r]->ass;
          if (!line) continue;                     // 位图字幕（PGS 等）没有 ass 行，跳过
          // FFmpeg 9 把显示时段挪到了 AVSubtitle 上（avcodec.h AVSubtitle: start/end_display_time）
          long long start = pktMs + (long long)sub.start_display_time;
          long long dur = sub.end_display_time == UINT32_MAX
                              ? pktDur
                              : (long long)sub.end_display_time - (long long)sub.start_display_time;
          if (dur <= 0) dur = 2000;
          ass_process_chunk(tr, line, (int)strlen(line), start, dur);
          any = true;
        }
      }
      avsubtitle_free(&sub);
    }
    av_packet_unref(pkt);
  }
  if (pkt) av_packet_free(&pkt);
  avcodec_free_context(&cc);
  avformat_close_input(&fmt);

  if (!any) { ass_free_track(tr); return false; }
  track_ = tr;
  return true;
}

// 合成：libass 给的是 1 字节 alpha 图 + 颜色（RGBA 打包，alpha 取反，见 ass.h:71 与 mpv draw_bmp.c:299-302）。
// 只算所有图元的并集 bbox，字幕不变就不重算（ass_render_frame 的 detect_change 为 0）。
bool Sub::Render(double t, int frameW, int frameH, int bottomMargin) {
  if (!ren_ || frameW <= 0 || frameH <= 0) { bw_ = bh_ = 0; return false; }
  bool forced = false;
  // 文本字幕的描边是按画面高反算的（要"屏幕上永远 1px"），画面高度一变就重建一遍；
  // .ass / 内嵌不重建（样式归脚本，事件是流式的）。
  if (textMode_ && frameH != fh_ && !srcPath_.empty()) {
    FreeTrack();
    if (!LoadText(srcPath_, frameH)) { bw_ = bh_ = 0; return false; }
    path_ = srcPath_;
    forced = true;
  }
  if (!track_) { bw_ = bh_ = 0; return false; }
  bool layoutDirty = forced;
  if (frameW != fw_ || frameH != fh_) {
    ass_set_frame_size(ren_, frameW, frameH);
    fw_ = frameW;
    fh_ = frameH;
    bx_ = by_ = bw_ = bh_ = 0;    // 尺寸变了必须重算
    layoutDirty = true;
    fontScale_ = -1;              // 基准字号随画面高变，下一句重算 font_scale
  }
  SyncFontScale(frameH);          // Alt + - 的字号增量（对 ASS / srt / 内嵌一致）
  if (bottomMargin != mb_) {
    // 底栏压住的那一条不算可用区域：交给 libass 自己避让（字幕上移），而不是我们裁字。
    // use_margins = 0 才是「不许画进这块」，=1 反而允许画进黑边（ass.h ass_set_use_margins）。
    ass_set_margins(ren_, 0, bottomMargin, 0, 0);
    ass_set_use_margins(ren_, 0);
    mb_ = bottomMargin;
    layoutDirty = true;
  }

  int det = 0;
  ASS_Image* list = ass_render_frame(ren_, track_, (long long)llround(t * 1000.0), &det);
  if (layoutDirty) det = 2;

  int x0 = frameW, y0 = frameH, x1 = 0, y1 = 0;
  bool any = false;
  for (ASS_Image* im = list; im; im = im->next) {
    if (!im->bitmap || im->w <= 0 || im->h <= 0) continue;
    any = true;
    x0 = std::min(x0, im->dst_x);
    y0 = std::min(y0, im->dst_y);
    x1 = std::max(x1, im->dst_x + im->w);
    y1 = std::max(y1, im->dst_y + im->h);
  }
  if (!any) {
    const bool had = bw_ > 0;
    bw_ = bh_ = 0;
    if (had) ++token_;
    return false;
  }
  x0 = std::clamp(x0, 0, frameW);
  y0 = std::clamp(y0, 0, frameH);
  x1 = std::clamp(x1, 0, frameW);
  y1 = std::clamp(y1, 0, frameH);
  if (x1 <= x0 || y1 <= y0) { bw_ = bh_ = 0; return false; }

  const bool sizeChanged = (x1 - x0) != bw_ || (y1 - y0) != bh_;
  if (det == 0 && !sizeChanged && !px_.empty()) return true;   // 与上帧一模一样，复用纹理

  bx_ = x0; by_ = y0; bw_ = x1 - x0; bh_ = y1 - y0;
  px_.assign((size_t)bw_ * bh_ * 4, 0);

  for (ASS_Image* im = list; im; im = im->next) {
    if (!im->bitmap || im->w <= 0 || im->h <= 0) continue;
    const float sr = (float)((im->color >> 24) & 0xFF);
    const float sg = (float)((im->color >> 16) & 0xFF);
    const float sb = (float)((im->color >> 8) & 0xFF);
    const float sa = (float)(0xFF - (im->color & 0xFF));   // libass 存的是反相 alpha

    for (int y = 0; y < im->h; ++y) {
      const int dy = im->dst_y + y - by_;
      if (dy < 0 || dy >= bh_) continue;
      const uint8_t* row = im->bitmap + (size_t)y * im->stride;
      for (int x = 0; x < im->w; ++x) {
        const int dx = im->dst_x + x - bx_;
        if (dx < 0 || dx >= bw_) continue;
        const float v = row[x];
        if (v == 0.0f) continue;
        const float fa = (sa / 255.0f) * (v / 255.0f);     // 源透明度
        if (fa <= 0.0f) continue;
        uint8_t* p = px_.data() + ((size_t)dy * bw_ + dx) * 4;
        const float da = p[3] / 255.0f;
        const float oa = fa + da * (1.0f - fa);
        if (oa <= 0.0f) continue;
        const float inv = 1.0f / oa;
        p[0] = (uint8_t)std::clamp((sb * fa + p[0] * da * (1.0f - fa)) * inv, 0.0f, 255.0f);
        p[1] = (uint8_t)std::clamp((sg * fa + p[1] * da * (1.0f - fa)) * inv, 0.0f, 255.0f);
        p[2] = (uint8_t)std::clamp((sr * fa + p[2] * da * (1.0f - fa)) * inv, 0.0f, 255.0f);
        p[3] = (uint8_t)std::clamp(oa * 255.0f, 0.0f, 255.0f);
      }
    }
  }
  ++token_;
  return true;
}