#include "Settings.h"

#include <cwchar>
#include <cwctype>
#include <vector>

// 为什么不用 GetPrivateProfile* / WritePrivateProfile*：
//   1) 写回时会把整个文件里的注释全抹掉——用户手写的中文注解会在关窗那一刻消失；
//   2) 只认 ANSI / UTF-16，写不出干净的 UTF-8 中文。
// 所以自己按行读写：UTF-8（带 BOM，记事本/VS Code 都能正确显示），注释原样保留，
// 只改我们自己的 key=value，其余字节一律不动。

namespace {

// exe 所在目录（不带结尾反斜杠）
std::wstring ExeDir() {
    wchar_t buf[MAX_PATH] = L"";
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return L".";
    std::wstring p(buf, n);
    size_t slash = p.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L".";
    return p.substr(0, slash);
}

bool ReadText(const std::wstring& path, std::wstring& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER sz{};
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0 || sz.QuadPart > (1 << 20)) { CloseHandle(h); return false; }
    std::string buf((size_t)sz.QuadPart, '\0');
    DWORD got = 0;
    const BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &got, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    buf.resize(got);

    size_t off = 0;
    if (buf.size() >= 3 && (unsigned char)buf[0] == 0xEF && (unsigned char)buf[1] == 0xBB &&
        (unsigned char)buf[2] == 0xBF)
        off = 3;

    // 先按 UTF-8 严格解；解不动就退回本机 ANSI（老 ini 是 ANSI 写的也能读）
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int n = MultiByteToWideChar(cp, flags, buf.data() + off, (int)(buf.size() - off), nullptr, 0);
    if (n <= 0) {
        cp = CP_ACP;
        flags = 0;
        off = 0;
        n = MultiByteToWideChar(cp, flags, buf.data(), (int)buf.size(), nullptr, 0);
    }
    if (n <= 0) return false;
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(cp, flags, buf.data() + off, (int)(buf.size() - off), w.data(), n);
    out.swap(w);
    return true;
}

bool WriteText(const std::wstring& path, const std::wstring& text) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return false;
    std::string buf(3, '\0');
    buf[0] = (char)0xEF; buf[1] = (char)0xBB; buf[2] = (char)0xBF;   // BOM
    buf.resize(3 + (size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, text.data(), (int)text.size(), buf.data() + 3, n, nullptr, nullptr);

    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD wrote = 0;
    const BOOL ok = WriteFile(h, buf.data(), (DWORD)buf.size(), &wrote, nullptr);
    CloseHandle(h);
    return ok != 0;
}

std::vector<std::wstring> SplitLines(const std::wstring& t) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : t) {
        if (c == L'\n') {
            if (!cur.empty() && cur.back() == L'\r') cur.pop_back();
            out.push_back(cur);
            cur.clear();
        } else {
            cur.push_back(c);
        }
    }
    if (!cur.empty()) {
        if (cur.back() == L'\r') cur.pop_back();
        out.push_back(cur);
    }
    return out;
}

std::wstring JoinLines(const std::vector<std::wstring>& ls) {
    std::wstring out;
    out.reserve(ls.size() * 32);
    for (const auto& l : ls) { out += l; out += L"\r\n"; }
    return out;
}

std::wstring Trim(std::wstring s) {
    size_t b = 0, e = s.size();
    while (b < e && (iswspace(s[b]) || s[b] == 0xFEFF)) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

// "[section]" → 返回 section 名；否则空
std::wstring SectionOf(const std::wstring& line) {
    const std::wstring t = Trim(line);
    if (t.size() >= 3 && t.front() == L'[' && t.back() == L']') return t.substr(1, t.size() - 2);
    return std::wstring();
}

bool IsComment(const std::wstring& line) {
    const std::wstring t = Trim(line);
    return !t.empty() && (t[0] == L';' || t[0] == L'#');
}

// "key = value" → key/value；注释、空行、节头都返回 false
bool KeyValueOf(const std::wstring& line, std::wstring& key, std::wstring& val) {
    if (IsComment(line) || !SectionOf(line).empty()) return false;
    const size_t eq = line.find(L'=');
    if (eq == std::wstring::npos) return false;
    key = Trim(line.substr(0, eq));
    val = Trim(line.substr(eq + 1));
    return !key.empty();
}

bool FindValue(const std::vector<std::wstring>& ls, const wchar_t* sec, const wchar_t* key, std::wstring& out) {
    std::wstring cur;
    for (const auto& line : ls) {
        const std::wstring s = SectionOf(line);
        if (!s.empty()) { cur = s; continue; }
        std::wstring k, v;
        if (!KeyValueOf(line, k, v)) continue;
        if (_wcsicmp(cur.c_str(), sec) == 0 && _wcsicmp(k.c_str(), key) == 0) { out = v; return true; }
    }
    return false;
}

int ToInt(const std::vector<std::wstring>& ls, const wchar_t* sec, const wchar_t* key, int dflt) {
    std::wstring v;
    if (!FindValue(ls, sec, key, v) || v.empty()) return dflt;
    wchar_t* end = nullptr;
    const long n = wcstol(v.c_str(), &end, 10);
    return end == v.c_str() ? dflt : (int)n;
}

double ToPct(const std::vector<std::wstring>& ls, const wchar_t* sec, const wchar_t* key, double dflt) {
    std::wstring v;
    if (!FindValue(ls, sec, key, v) || v.empty()) return dflt;
    wchar_t* end = nullptr;
    const double d = wcstod(v.c_str(), &end);
    if (end == v.c_str() || !(d > 0.0) || d > 100.0) return dflt;   // 空/负数/超过 100% 都退回默认
    return d;
}

// 改一行 key=value；段里没有就在段内最后一组 key 之后补，段没有就在文件尾建段。
// 注释、空行、顺序原样保留（不往段尾的空白/注释后面塞，免得看着像别人家的东西）。
void SetKey(std::vector<std::wstring>& ls, const wchar_t* sec, const wchar_t* key, const std::wstring& val,
            bool onlyIfMissing = false) {
    const std::wstring newLine = std::wstring(key) + L"=" + val;
    int head = -1;          // [sec] 所在行
    int stop = (int)ls.size();
    int lastKey = -1;       // 段内最后一个 key=value 行
    std::wstring cur;
    for (int i = 0; i < (int)ls.size(); ++i) {
        const std::wstring s = SectionOf(ls[i]);
        if (!s.empty()) {
            if (head >= 0) { stop = i; break; }
            cur = s;
            if (_wcsicmp(cur.c_str(), sec) == 0) head = i;
            continue;
        }
        if (head < 0) continue;
        std::wstring k, v;
        if (!KeyValueOf(ls[i], k, v)) continue;
        lastKey = i;
        if (_wcsicmp(k.c_str(), key) == 0) {
            if (!onlyIfMissing) ls[i] = newLine;
            return;
        }
    }
    if (head >= 0) {
        const int at = (lastKey >= 0) ? lastKey + 1 : head + 1;
        ls.insert(ls.begin() + at, newLine);
    } else {
        if (!ls.empty() && !Trim(ls.back()).empty()) ls.push_back(L"");
        ls.push_back(std::wstring(L"[") + sec + L"]");
        ls.push_back(newLine);
    }
}

// 首次运行写一份带中文注解的 ini：用户是英盲，模板比事后猜有用。
const wchar_t* kTemplate = LR"(; VideoPlayer 配置 —— 这个文件可以手改，改完重开程序生效。
; 分号开头的行是注解：程序不读，也不会删，随手写中文没关系。
;
; [window] 窗口位置与状态
;   left/top/right/bottom  窗口客户区（画面区，屏幕像素），不用手填，拖动后自动记
;   maximized              1 = 启动时最大化
;   fullscreen             1 = 真全屏（双击切换时自动记）
;   restore_size           打开普通窗口时的尺寸：1 = 用本文件记下的尺寸（left/top/right/bottom 的宽高）；
;                          0（默认）= 普通窗口固定 1280x720，只沿用记下的位置（左上角）。
;                          最大化/全屏不受它影响，各看 maximized / fullscreen
;   restore_pos            打开普通窗口时的位置：1（默认）= 用本文件记下的位置，超出显示器就贴到显示器边上；
;                          0 = 居中（主显示器工作区中央）
;   窗口尺寸不跟随视频：默认 1280x720，只由你拖边/拖角、最大化、全屏决定。
;   换片窗口一动不动。
;
; 鼠标速查（这些不是配置项，只是说明，改不了）
;   画面右键     未缩放 → 实际尺寸（1 视频像素 = 1 屏幕像素）；已缩放（含实际尺寸）→ 适配窗口
;   底栏右键     全片铺满 ←→ 放大到上限（一格一帧，画面上约 max_frames 帧，见 [seek]）
;   拖边/拖角    自由改比例；按住 Shift 才把窗口锁在视频比例上
;   画面左键拖   没缩放时移窗；缩放后平移画面
;   滚轮         画面上 = 缩放画面；底栏轨道上 = 缩放时间轴
;   滚轮按拖     平移时间轴（不改播放位置）
;
; [playback] 播放状态
;   loop                   1 = 循环当前片（0 = 播完接下一个）
;   muted                  1 = 静音
;   hud_hidden             1 = 启动时隐藏底栏（Ctrl 切换时自动记）
;   resume                 1 = 双击同一部片从上次停的地方继续（A/Z 换片、连播不续播）
;                          位置存在同目录的 VideoPlayer.db 里，删了那个文件就是"全部从零"
;
; [diag] 起播计时（排查"打开后黑底多久"用，平时不用管）
;   startup                1 = 每次启动把下面五个毫秒数写回本文件，0 = 不写
;   ms_gfx                 程序写：D3D11 设备与交换链就绪（从进程启动算）
;   ms_mpv                 程序写：mpv 初始化 + 渲染上下文就绪
;   ms_first               程序写：首帧进交换链
;   ms_total               程序写：窗口显示（用户在屏幕上看到窗口的那一刻）
;   ms_switch              程序写：最近一次 A/Z 换片（PlayIndex 全程）的耗时，毫秒
;                          换片后关窗看这一行：>200 说明换片本身在卡，<50 说明沙漏在别处
;   ms_video               程序写：mpv 的第一格画面真上屏（不是 HUD 空帧）。与 ms_first 的差
;                          = 窗口已经出现、画面还没来的那段"干等"。要重测就把这行删掉
;
; [subtitle] 字幕
;   px                     字号增量（屏幕像素，Alt + / - 每次 2px）
;   shift                  垂直位移（像素，正数往上，Alt ↑ / ↓ 每次 2px）
;
; [seek] 键盘快进退，按「片长的百分比」算
;   left_pct               ← / → 一次跳多少 %（默认 0.05，即万分之五）
;   up_pct                 ↑ / ↓ 一次跳多少 %（默认 10）
;   例：2 小时的片，left_pct=0.05 一跳约 3.6 秒；up_pct=10 就是 12 分钟。
;   可以写小数，例如 0.05 / 2.5。
;   max_frames            时间轴放大到上限时，画面上能看到的帧数（默认 60，一格 = 一帧）。
;                         越小放得越大（每格越宽），越大一次看到的帧越多。范围 2 ~ 500。
;                         底栏右键「放大到上限」和滚轮缩放的最深都认这个数。
;
; [keys] 三个键的开关
;   esc                   1 = Esc 可用（F1 开着先关 F1，否则退出程序）；0 = Esc 什么都不做
;   dblclick              双击画面/标题栏切什么：fullscreen（真全屏）或 maximize（最大化/还原）
;   enter                 回车切什么：fullscreen（真全屏）或 maximize（最大化/还原）
;   dblclick_ms           单击画面播放/暂停前，等多久（毫秒）确认不是双击（默认 200，范围 0~2000）。
;                         0 = 立即响应（双击会先触发一次暂停）；数值越小越跟手
;   写错或留空就按默认：esc=1、dblclick=fullscreen、enter=fullscreen、dblclick_ms=200。
;
; [cache] 帧仓（已解码的画面留多少在显存里）
;   px                     入仓帧宽度，默认 0 = 跟随窗口（仓里的帧和屏幕 1:1，不糊也不浪费）。
;                          帧一解出来就在显卡里缩到这个宽度再进仓，所以仓里装的是「缩过的画面」：
;                          4K 片开在 1920 窗口里，一帧从 12.7MB 降到 3.1MB，一仓多装 4 倍，
;                          逐格前后走不用再碰解封装。写死一个数（如 1280）就更浅但更省显存。
;   mb                     单位 MB，默认 256。装的是播放头身后 1 秒 + 身前 8 帧，超了按远近淘汰。
;                          数值越大，来回点格越不吃力；显存不够时改小。

[window]
maximized=0
fullscreen=0
restore_size=0
restore_pos=1

[playback]
loop=1
muted=1
hud_hidden=0
resume=1

[subtitle]
px=0
shift=0

[seek]
left_pct=0.05
up_pct=10
max_frames=60

[keys]
esc=1
dblclick=fullscreen
enter=fullscreen
dblclick_ms=200

[cache]
px=0
mb=256

[diag]
startup=0
)";

}  // namespace

void Settings::Load() {
    path_ = ExeDir() + L"\\VideoPlayer.ini";

    std::wstring text;
    if (!ReadText(path_, text)) {          // 没有就落一份带注解的模板，用户能直接看着改
        WriteText(path_, kTemplate);
        text = kTemplate;
    }
    const auto ls = SplitLines(text);

    const int l = ToInt(ls, L"window", L"left", INT_MIN);
    const int t = ToInt(ls, L"window", L"top", INT_MIN);
    const int r = ToInt(ls, L"window", L"right", INT_MIN);
    const int b = ToInt(ls, L"window", L"bottom", INT_MIN);
    if (l != INT_MIN && t != INT_MIN && r != INT_MIN && b != INT_MIN && r > l + 200 && b > t + 120) {
        rect = RECT{ l, t, r, b };
        hasRect = true;
    }
    maximized = ToInt(ls, L"window", L"maximized", 0) != 0;
    fullscreen = ToInt(ls, L"window", L"fullscreen", 0) != 0;
    loop = ToInt(ls, L"playback", L"loop", 1) != 0;
    muted = ToInt(ls, L"playback", L"muted", 1) != 0;
    hudHidden = ToInt(ls, L"playback", L"hud_hidden", 0) != 0;
    resume = ToInt(ls, L"playback", L"resume", 1) != 0;
    diagStartup = ToInt(ls, L"diag", L"startup", 0) != 0;
    msGfx = ToInt(ls, L"diag", L"ms_gfx", 0);
    msMpv = ToInt(ls, L"diag", L"ms_mpv", 0);
    msFirst = ToInt(ls, L"diag", L"ms_first", 0);
    msTotal = ToInt(ls, L"diag", L"ms_total", 0);
    msSwitch = ToInt(ls, L"diag", L"ms_switch", 0);
    msVideo = ToInt(ls, L"diag", L"ms_video", 0);
    subPx = ToInt(ls, L"subtitle", L"px", 0);
    subShift = ToInt(ls, L"subtitle", L"shift", 0);
    seekPctLeft = ToPct(ls, L"seek", L"left_pct", 0.05);
    seekPctUp = ToPct(ls, L"seek", L"up_pct", 10.0);
    seekMaxFrames = ToInt(ls, L"seek", L"max_frames", 60);
    restoreSize = ToInt(ls, L"window", L"restore_size", 0) != 0;
    restorePos = ToInt(ls, L"window", L"restore_pos", 1) != 0;
    escKey = ToInt(ls, L"keys", L"esc", 1) != 0;
    dblclickMs = ToInt(ls, L"keys", L"dblclick_ms", 200);
    if (dblclickMs < 0) dblclickMs = 0;
    if (dblclickMs > 2000) dblclickMs = 2000;
    {
        std::wstring v;
        if (FindValue(ls, L"keys", L"dblclick", v)) {
            v = Trim(v);
            if (_wcsicmp(v.c_str(), L"maximize") == 0) dblclickFullscreen = false;
            else if (_wcsicmp(v.c_str(), L"fullscreen") == 0) dblclickFullscreen = true;
        }
        if (FindValue(ls, L"keys", L"enter", v)) {
            v = Trim(v);
            if (_wcsicmp(v.c_str(), L"maximize") == 0) enterFullscreen = false;
            else if (_wcsicmp(v.c_str(), L"fullscreen") == 0) enterFullscreen = true;
        }
    }
    if (seekMaxFrames < 2) seekMaxFrames = 2;
    if (seekMaxFrames > 500) seekMaxFrames = 500;
    cacheMB = ToInt(ls, L"cache", L"mb", 256);
    if (cacheMB < 32) cacheMB = 32;
    if (cacheMB > 2048) cacheMB = 2048;
    cachePx = ToInt(ls, L"cache", L"px", 0);
    if (cachePx < 0) cachePx = 0;
    if (cachePx > 7680) cachePx = 7680;
    if (cachePx > 0 && cachePx < 320) cachePx = 320;
}

void Settings::Save() const {
    if (path_.empty()) return;

    std::wstring text;
    std::vector<std::wstring> ls;
    if (ReadText(path_, text)) ls = SplitLines(text);

    auto put = [&ls](const wchar_t* sec, const wchar_t* key, const std::wstring& v) { SetKey(ls, sec, key, v); };
    // 只补缺不覆盖：这两个数用户会在关程序时手改，运行时我们自己从不改它们，
    // 覆盖回去等于把用户的编辑吞掉（实测：运行中改成 2.5，关窗后被打回 1）。
    auto putOnce = [&ls](const wchar_t* sec, const wchar_t* key, const std::wstring& v) {
        SetKey(ls, sec, key, v, true);
    };
    auto puti = [&](const wchar_t* sec, const wchar_t* key, int v) { put(sec, key, std::to_wstring(v)); };
    auto putp = [&](const wchar_t* sec, const wchar_t* key, double v) {
        wchar_t s[32];
        swprintf_s(s, L"%g", v);     // 注意：wsprintf 不支持 %g（会写出一个 "g"），浮点必须 swprintf_s
        putOnce(sec, key, s);
    };

    if (hasRect) {
        puti(L"window", L"left", rect.left);
        puti(L"window", L"top", rect.top);
        puti(L"window", L"right", rect.right);
        puti(L"window", L"bottom", rect.bottom);
    }
    puti(L"window", L"maximized", maximized ? 1 : 0);
    puti(L"window", L"fullscreen", fullscreen ? 1 : 0);
    puti(L"playback", L"loop", loop ? 1 : 0);
    puti(L"playback", L"muted", muted ? 1 : 0);
    puti(L"playback", L"hud_hidden", hudHidden ? 1 : 0);
    // resume 是用户偏好：程序从不改它，只补缺（运行中手改 0 不该被关窗时的旧值打回去）
    putOnce(L"playback", L"resume", resume ? L"1" : L"0");
    // 起播计时：只有开关开着才写这几行（关着时连 key 都不出现，ini 保持干净）
    if (diagStartup) {
        put(L"diag", L"startup", L"1");
        puti(L"diag", L"ms_gfx", msGfx);
        puti(L"diag", L"ms_mpv", msMpv);
        puti(L"diag", L"ms_first", msFirst);
        puti(L"diag", L"ms_total", msTotal);
        puti(L"diag", L"ms_switch", msSwitch);
        puti(L"diag", L"ms_video", msVideo);
    } else {
        // 关掉时要把 1 改回 0：用 putOnce 会让"运行中手改成 0"永远关不掉（值留在文件里下次又读成 1）
        put(L"diag", L"startup", L"0");
    }
    puti(L"subtitle", L"px", subPx);
    puti(L"subtitle", L"shift", subShift);
    putp(L"seek", L"left_pct", seekPctLeft);
    putp(L"seek", L"up_pct", seekPctUp);
    putOnce(L"seek", L"max_frames", std::to_wstring(seekMaxFrames));
    putOnce(L"window", L"restore_size", restoreSize ? L"1" : L"0");
    putOnce(L"window", L"restore_pos", restorePos ? L"1" : L"0");
    putOnce(L"keys", L"esc", escKey ? L"1" : L"0");
    putOnce(L"keys", L"dblclick", dblclickFullscreen ? L"fullscreen" : L"maximize");
    putOnce(L"keys", L"enter", enterFullscreen ? L"fullscreen" : L"maximize");
    putOnce(L"keys", L"dblclick_ms", std::to_wstring(dblclickMs));
    wchar_t mb[16];
    swprintf_s(mb, L"%d", cacheMB);
    putOnce(L"cache", L"mb", mb);
    wchar_t cpx[16];
    swprintf_s(cpx, L"%d", cachePx);
    putOnce(L"cache", L"px", cpx);

    WriteText(path_, JoinLines(ls));
}


