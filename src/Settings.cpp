#include "Settings.h"

#include <cwchar>
#include <cwctype>
#include <algorithm>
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

// 解析 [theme] accent：#RRGGBB / #RGB。十六进制里把字母 O 当 0 容忍（常见手抄笔误）。
bool ParseAccent(const std::wstring& raw, uint32_t& outRgb, std::wstring* outHex = nullptr) {
    std::wstring h = Trim(raw);
    if (h.empty()) return false;
    if (h[0] == L'#') h.erase(h.begin());
    if (h.size() != 6 && h.size() != 3) return false;
    auto hexDigit = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c == L'O' || c == L'o') return 0;
        if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
        if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
        return -1;
    };
    int d[6] = { 0, 0, 0, 0, 0, 0 };
    for (size_t i = 0; i < h.size(); ++i) {
        d[i] = hexDigit(h[i]);
        if (d[i] < 0) return false;
    }
    int r, g, b;
    if (h.size() == 3) { r = d[0] * 17; g = d[1] * 17; b = d[2] * 17; }
    else { r = d[0] * 16 + d[1]; g = d[2] * 16 + d[3]; b = d[4] * 16 + d[5]; }
    outRgb = (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
    if (outHex) {
        wchar_t buf[16];
        swprintf(buf, 16, L"#%02X%02X%02X", r, g, b);
        *outHex = buf;
    }
    return true;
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
;   画面左键单击 播放 / 暂停（松手没拖且按住不足 500ms，等 dblclick_ms 确认不是双击后生效）
;   画面左键拖   没缩放时移窗；缩放后平移画面（鼠标移动越过系统拖动阈值后才开始）
;   右键声音     弹出音频设备列表，选择音频输出设备
;   滚轮         画面上 = 缩放画面；底栏轨道上 = 缩放时间轴
;   滚轮按拖     平移时间轴（不改播放位置）
;
; [playback] 播放状态
;   loop                   1 = 循环当前片（0 = 播完接下一个）
;   muted                  1 = 静音；0（默认）= 不静音
;   hud_hidden             1 = 启动时隐藏底栏（Ctrl 切换时自动记）
;   hud_reserve            1（默认）= 底栏占位：底部留 100px 黑底，画面不占这块；
;                          0 = 进度板悬浮在画面上，画面铺满整个窗口
;   hud_autohide_ms        进度板自动隐藏毫秒，默认 3000；0 = 关闭
;                          只在 hud_reserve=0（画面满窗）且播放中生效；暂停时进度板常显；
;                          鼠标移动立即恢复，鼠标停在进度板上方时不隐藏；Ctrl 硬隐藏优先
;   cursor_hide_ms         鼠标指针自动隐藏毫秒，默认 2000；0 = 关闭
;                          鼠标移动立即恢复；鼠标停在进度板上方时不隐藏
;   side_arrows            1（默认）= 画面左右悬停出现 ◀ / ▶ 翻页箭头（与 A/Z 同功能）；0 = 关闭
;   save_pos_on_close      1（默认）= 自动保存视频进度（换片前 / 关窗口时写进 VideoPlayer.db）；
;                          0 = 不自动保存，已有的过期存档 .db 不清除（本地续播仍读取旧记录）
;   volume                 音量 0~100，默认 100。单击声音图标：静音/取消静音；
;                          声音图标仅单击：静音/取消静音；声音图标右侧常显 0~100% 音量条（点击跳转、拖动调音量）
;   audio                  1（默认）= 启用音轨（mpv 解码并输出声音）；0 = 不解码音轨，仅画面
;   audio_device           音频输出设备，默认 auto（自动选择）。右键底栏声音图标可选择，选中后自动记到这里
;   resume                 1 = 双击同一部片从上次停的地方继续（A/Z 换片、连播不续播）
;                          位置存在同目录的 VideoPlayer.db 里，删了那个文件就是"全部从零"
;   speed_step             点底栏 « / » 按钮（及按住连发）的调速步长，默认 1.0（±1.0）
;                          （例如 0.25 就是每次 ±0.25；x1.0 数字单击/按住固定 ±0.1；
;                           右键 x1.0 随时回 x1.0）
;   speed_max              播放速度上限，默认 50（x50），范围 0.1 ~ 100（mpv 上限 100）
;   key_speed_step         键盘 + / - 的调速步长，默认 2.0（±2.0）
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
; [theme] 界面强调色
;   accent                 仅底栏（进度/播放/倍速/循环/播放头）的强调色，十六进制 #RRGGBB，默认 #6E7B6C（灰绿）；F1/F2/弹出面板一律白色
;
; [subtitle] 字幕
;   px                     字号增量（屏幕像素，Alt + / - 每次按 step 加减）
;   step                   Alt + / - 每次放大/缩小的像素（默认 2，范围 1 ~ 50）
;   shift                  垂直位移（像素，正数往上，Alt ↑ / ↓ 每次 2px）
;
; [seek] 键盘快进退：秒 / 片长比例二选一（mode 互斥）
;   mode                   seconds（默认，按秒）或 percent（按片长百分比）
;   left_sec               ← / → 一次跳多少秒（默认 5，范围 0.1 ~ 3600）
;   up_sec                 ↑ / ↓ 一次跳多少秒（默认 20，范围 0.1 ~ 3600）
;   left_pct               ← / → 一次跳多少 %（默认 0.05，即万分之五）
;   up_pct                 ↑ / ↓ 一次跳多少 %（默认 10）
;   例：2 小时的片，left_pct=0.05 一跳约 3.6 秒；up_pct=10 就是 12 分钟。
;   可以写小数，例如 0.05 / 2.5。两套数值都会保存，切模式不丢另一套。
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

[window]
maximized=0
fullscreen=0
restore_size=0
restore_pos=1

[playback]
loop=1
muted=0
hud_hidden=0
hud_reserve=1
hud_autohide_ms=3000
cursor_hide_ms=2000
side_arrows=1
save_pos_on_close=1
volume=100
audio=1
audio_device=auto
resume=1
speed_step=1
speed_max=50
key_speed_step=2

[theme]
accent=#6E7B6C

[subtitle]
px=0
step=2
shift=0

[seek]
mode=seconds
left_sec=5
up_sec=20
left_pct=0.05
up_pct=10
max_frames=60

[keys]
esc=1
dblclick=fullscreen
enter=fullscreen
dblclick_ms=200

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
    muted = ToInt(ls, L"playback", L"muted", 0) != 0;
    hudHidden = ToInt(ls, L"playback", L"hud_hidden", 0) != 0;
    hudReserve = ToInt(ls, L"playback", L"hud_reserve", 1) != 0;
    hudAutoHideMs = ToInt(ls, L"playback", L"hud_autohide_ms", 3000);
    if (hudAutoHideMs < 0) hudAutoHideMs = 0;
    if (hudAutoHideMs > 60000) hudAutoHideMs = 60000;
    cursorHideMs = ToInt(ls, L"playback", L"cursor_hide_ms", 2000);
    if (cursorHideMs < 0) cursorHideMs = 0;
    if (cursorHideMs > 60000) cursorHideMs = 60000;
    sideArrows = ToInt(ls, L"playback", L"side_arrows", 1) != 0;
    savePosOnClose = ToInt(ls, L"playback", L"save_pos_on_close", 1) != 0;
    volume = ToInt(ls, L"playback", L"volume", 100);
    if (volume < 0) volume = 0;
    if (volume > 100) volume = 100;
    audio = ToInt(ls, L"playback", L"audio", 1) != 0;
    {
        std::wstring v;
        if (FindValue(ls, L"playback", L"audio_device", v)) {
            v = Trim(v);
            if (!v.empty()) audioDevice = v;
        }
    }
    resume = ToInt(ls, L"playback", L"resume", 1) != 0;
    {
        std::wstring v;
        if (FindValue(ls, L"playback", L"speed_step", v) && !v.empty()) {
            wchar_t* end = nullptr;
            const double d = wcstod(v.c_str(), &end);
            if (end != v.c_str() && d > 0.0 && d <= 10.0) speedStep = d;
        }
        if (FindValue(ls, L"playback", L"speed_max", v) && !v.empty()) {
            wchar_t* end = nullptr;
            const double d = wcstod(v.c_str(), &end);
            if (end != v.c_str() && d >= 0.1 && d <= 100.0) speedMax = d;
        }
        if (FindValue(ls, L"playback", L"key_speed_step", v) && !v.empty()) {
            wchar_t* end = nullptr;
            const double d = wcstod(v.c_str(), &end);
            if (end != v.c_str() && d > 0.0 && d <= 100.0) keySpeedStep = d;
        }
    }
    diagStartup = ToInt(ls, L"diag", L"startup", 0) != 0;
    msGfx = ToInt(ls, L"diag", L"ms_gfx", 0);
    msMpv = ToInt(ls, L"diag", L"ms_mpv", 0);
    msFirst = ToInt(ls, L"diag", L"ms_first", 0);
    msTotal = ToInt(ls, L"diag", L"ms_total", 0);
    msSwitch = ToInt(ls, L"diag", L"ms_switch", 0);
    msVideo = ToInt(ls, L"diag", L"ms_video", 0);
    {
        accentRgb = kAccentDefault;
        accentText = L"#6E7B6C";
        std::wstring v;
        if (FindValue(ls, L"theme", L"accent", v)) {
            uint32_t rgb = 0;
            std::wstring hex;
            if (ParseAccent(v, rgb, &hex)) { accentRgb = rgb; accentText = hex; }
        }
    }
    subPx = ToInt(ls, L"subtitle", L"px", 0);
    subStep = ToInt(ls, L"subtitle", L"step", 2);
    if (subStep < 1) subStep = 1;
    if (subStep > 50) subStep = 50;
    subShift = ToInt(ls, L"subtitle", L"shift", 0);
    seekUseSeconds = true;
    {
        std::wstring v;
        if (FindValue(ls, L"seek", L"mode", v)) {
            v = Trim(v);
            if (_wcsicmp(v.c_str(), L"percent") == 0) seekUseSeconds = false;
            else if (_wcsicmp(v.c_str(), L"seconds") == 0) seekUseSeconds = true;
        }
        auto readSec = [&](const wchar_t* key, double& dst) {
            std::wstring sv;
            if (FindValue(ls, L"seek", key, sv) && !sv.empty()) {
                wchar_t* end = nullptr;
                const double d = wcstod(sv.c_str(), &end);
                if (end != sv.c_str() && d >= 0.1 && d <= 3600.0) dst = d;
            }
        };
        readSec(L"left_sec", seekSecLeft);
        readSec(L"up_sec", seekSecUp);
    }
    seekSecLeft = std::clamp(seekSecLeft, 0.1, 3600.0);
    seekSecUp = std::clamp(seekSecUp, 0.1, 3600.0);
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
        put(sec, key, s);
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
    put(L"playback", L"hud_reserve", hudReserve ? L"1" : L"0");
    put(L"playback", L"hud_autohide_ms", std::to_wstring(hudAutoHideMs));
    put(L"playback", L"cursor_hide_ms", std::to_wstring(cursorHideMs));
    put(L"playback", L"side_arrows", sideArrows ? L"1" : L"0");
    put(L"playback", L"save_pos_on_close", savePosOnClose ? L"1" : L"0");
    puti(L"playback", L"volume", volume);
    put(L"playback", L"audio", audio ? L"1" : L"0");
    put(L"playback", L"audio_device", audioDevice);
    put(L"playback", L"resume", resume ? L"1" : L"0");
    putp(L"playback", L"speed_step", speedStep);
    putp(L"playback", L"speed_max", speedMax);
    putp(L"playback", L"key_speed_step", keySpeedStep);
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
    put(L"theme", L"accent", accentText);
    puti(L"subtitle", L"px", subPx);
    puti(L"subtitle", L"step", subStep);
    puti(L"subtitle", L"shift", subShift);
    put(L"seek", L"mode", seekUseSeconds ? L"seconds" : L"percent");
    putp(L"seek", L"left_sec", seekSecLeft);
    putp(L"seek", L"up_sec", seekSecUp);
    putp(L"seek", L"left_pct", seekPctLeft);
    putp(L"seek", L"up_pct", seekPctUp);
    put(L"seek", L"max_frames", std::to_wstring(seekMaxFrames));
    put(L"window", L"restore_size", restoreSize ? L"1" : L"0");
    put(L"window", L"restore_pos", restorePos ? L"1" : L"0");
    put(L"keys", L"esc", escKey ? L"1" : L"0");
    put(L"keys", L"dblclick", dblclickFullscreen ? L"fullscreen" : L"maximize");
    put(L"keys", L"enter", enterFullscreen ? L"fullscreen" : L"maximize");
    put(L"keys", L"dblclick_ms", std::to_wstring(dblclickMs));

    WriteText(path_, JoinLines(ls));
}


