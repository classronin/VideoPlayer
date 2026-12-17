#include "App.h"
#include "Util.h"
#include <algorithm>
#include <cmath>

// ================================================================ F2 设置面板
namespace {
enum SetId {
    kSetLoop = 1, kSetMuted, kSetVolume, kSetAudio, kSetAudioDevice, kSetResume, kSetSavePos,
    kSetSpeedStep, kSetSpeedMax, kSetKeySpeedStep,
    kSetHudReserve, kSetHudAutoHide, kSetCursorHide, kSetSideArrows,
    kSetAccent, kSetSubPx, kSetSubStep, kSetSubShift,
    kSetSeekMode, kSetSeekSecLeft, kSetSeekSecUp, kSetSeekLeft, kSetSeekUp, kSetSeekFrames,
    kSetEsc, kSetDblClickMode, kSetEnterMode, kSetDblClickMs,
    kSetRestoreSize, kSetRestorePos,
};

struct SetMeta {
    int id;
    const wchar_t* section;
    const wchar_t* label;
    HudSetKind kind;
    double minV, maxV, step;
    int decimals;
    const wchar_t* suffix;
    const wchar_t* note;
};

static const SetMeta kSetMeta[] = {
    { kSetLoop,           L"播放",   L"循环播放",            HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetMuted,          L"播放",   L"静音",                HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetVolume,         L"播放",   L"音量",                HudSetKind::Slider, 0, 100, 1, 0, L"", nullptr },
    { kSetAudio,          L"播放",   L"启用音轨",            HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetAudioDevice,    L"播放",   L"音频设备",            HudSetKind::Select, 0, 0, 0, 0, nullptr, nullptr },
    { kSetResume,         L"播放",   L"续播上次位置",        HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetSavePos,        L"播放",   L"关闭时保存进度",      HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetSpeedStep,      L"播放",   L"« » 调速步长",        HudSetKind::Number, 0.1, 10, 0.1, 2, L"", nullptr },
    { kSetSpeedMax,       L"播放",   L"速度上限",            HudSetKind::Number, 0.1, 100, 1, 2, L"x", nullptr },
    { kSetKeySpeedStep,   L"播放",   L"键盘 + - 调速步长",   HudSetKind::Number, 0.1, 100, 0.1, 2, L"", nullptr },
    { kSetHudReserve,     L"界面",   L"底栏占位（黑底）",    HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetHudAutoHide,    L"界面",   L"进度板自动隐藏",      HudSetKind::Number, 0, 60000, 100, 0, L" ms", L"仅底栏不占位时" },
    { kSetCursorHide,     L"界面",   L"鼠标指针自动隐藏",    HudSetKind::Number, 0, 60000, 100, 0, L" ms", nullptr },
    { kSetSideArrows,     L"界面",   L"画面侧边翻页箭头",    HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetAccent,         L"主题",   L"强调色",              HudSetKind::Color, 0, 0, 0, 0, nullptr, L"#RRGGBB" },
    { kSetSubPx,          L"字幕",   L"字号偏移",            HudSetKind::Number, -14, 200, 2, 0, L" px", nullptr },
    { kSetSubStep,        L"字幕",   L"放大 / 缩小步长",     HudSetKind::Number, 1, 50, 1, 0, L" px", L"Alt + / -" },
    { kSetSubShift,       L"字幕",   L"垂直偏移",            HudSetKind::Number, -400, 400, 2, 0, L" px", nullptr },
    { kSetSeekMode,       L"进度",   L"快进方式",            HudSetKind::Select, 0, 0, 0, 0, nullptr, nullptr },
    { kSetSeekSecLeft,    L"进度",   L"← → 步长",            HudSetKind::Number, 0.1, 3600, 1, 1, L" 秒", nullptr },
    { kSetSeekSecUp,      L"进度",   L"↑ ↓ 步长",            HudSetKind::Number, 0.1, 3600, 1, 1, L" 秒", nullptr },
    { kSetSeekLeft,       L"进度",   L"← → 步长",            HudSetKind::Number, 0.01, 100, 0.01, 3, L" %", nullptr },
    { kSetSeekUp,         L"进度",   L"↑ ↓ 步长",            HudSetKind::Number, 0.01, 100, 0.1, 2, L" %", nullptr },
    { kSetSeekFrames,     L"进度",   L"帧级放大上限",        HudSetKind::Number, 2, 500, 1, 0, L" 帧", nullptr },
    { kSetEsc,            L"按键",   L"Esc 可用",            HudSetKind::Toggle, 0, 0, 0, 0, nullptr, nullptr },
    { kSetDblClickMode,   L"按键",   L"双击画面 / 标题栏",   HudSetKind::Select, 0, 0, 0, 0, nullptr, nullptr },
    { kSetEnterMode,      L"按键",   L"回车",                HudSetKind::Select, 0, 0, 0, 0, nullptr, nullptr },
    { kSetDblClickMs,     L"按键",   L"单击确认等待",        HudSetKind::Number, 0, 2000, 10, 0, L" ms", nullptr },
    { kSetRestoreSize,    L"窗口",   L"恢复上次窗口尺寸",    HudSetKind::Toggle, 0, 0, 0, 0, nullptr, L"重启生效" },
    { kSetRestorePos,     L"窗口",   L"恢复上次窗口位置",    HudSetKind::Toggle, 0, 0, 0, 0, nullptr, L"重启生效" },
};

const SetMeta* FindSetMeta(int id) {
    for (const SetMeta& m : kSetMeta) if (m.id == id) return &m;
    return nullptr;
}

std::wstring FmtSettingNum(double v, int dec) {
    wchar_t buf[64];
    swprintf(buf, 64, L"%.*f", dec, v);
    std::wstring s = buf;
    if (dec > 0) {
        while (s.size() > 1 && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    return s;
}

bool SetVisibleInMode(int id, bool useSec) {
    if (id == kSetSeekLeft || id == kSetSeekUp) return !useSec;
    if (id == kSetSeekSecLeft || id == kSetSeekSecUp) return useSec;
    return true;
}
}   // namespace

bool App::ParseHexSetting(const wchar_t* s, uint32_t& outRgb, std::wstring& outHex) const {
    std::wstring h = s ? s : L"";
    while (!h.empty() && (h.front() == L' ' || h.front() == L'\t')) h.erase(h.begin());
    while (!h.empty() && (h.back() == L' ' || h.back() == L'\t')) h.pop_back();
    if (!h.empty() && h[0] == L'#') h.erase(h.begin());
    if (h.size() != 6 && h.size() != 3) return false;
    auto hd = [](wchar_t c) -> int {
        if (c >= L'0' && c <= L'9') return c - L'0';
        if (c == L'O' || c == L'o') return 0;
        if (c >= L'a' && c <= L'f') return 10 + (c - L'a');
        if (c >= L'A' && c <= L'F') return 10 + (c - L'A');
        return -1;
    };
    int d[6] = { 0, 0, 0, 0, 0, 0 };
    for (size_t i = 0; i < h.size(); ++i) {
        d[i] = hd(h[i]);
        if (d[i] < 0) return false;
    }
    int r, g, b;
    if (h.size() == 3) { r = d[0] * 17; g = d[1] * 17; b = d[2] * 17; }
    else { r = d[0] * 16 + d[1]; g = d[2] * 16 + d[3]; b = d[4] * 16 + d[5]; }
    outRgb = (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
    wchar_t buf[16];
    swprintf(buf, 16, L"#%02X%02X%02X", r, g, b);
    outHex = buf;
    return true;
}

bool App::GetSettingBool(int id) const {
    switch (id) {
    case kSetLoop: return m_loop.load();
    case kSetMuted: return m_muted.load();
    case kSetAudio: return m_cfg.audio;
    case kSetResume: return m_cfg.resume;
    case kSetSavePos: return m_cfg.savePosOnClose;
    case kSetHudReserve: return m_cfg.hudReserve;
    case kSetSideArrows: return m_cfg.sideArrows;
    case kSetEsc: return m_cfg.escKey;
    case kSetSeekMode: return m_cfg.seekUseSeconds;
    case kSetDblClickMode: return m_cfg.dblclickFullscreen;
    case kSetEnterMode: return m_cfg.enterFullscreen;
    case kSetRestoreSize: return m_cfg.restoreSize;
    case kSetRestorePos: return m_cfg.restorePos;
    default: return false;
    }
}

double App::GetSettingNum(int id) const {
    switch (id) {
    case kSetVolume: return m_volume.load();
    case kSetSpeedStep: return m_cfg.speedStep;
    case kSetSpeedMax: return m_cfg.speedMax;
    case kSetKeySpeedStep: return m_cfg.keySpeedStep;
    case kSetHudAutoHide: return m_cfg.hudAutoHideMs;
    case kSetCursorHide: return m_cfg.cursorHideMs;
    case kSetSubPx: return m_subPx;
    case kSetSubStep: return m_cfg.subStep;
    case kSetSubShift: return m_subShift;
    case kSetSeekSecLeft: return m_cfg.seekSecLeft;
    case kSetSeekSecUp: return m_cfg.seekSecUp;
    case kSetSeekLeft: return m_cfg.seekPctLeft;
    case kSetSeekUp: return m_cfg.seekPctUp;
    case kSetSeekFrames: return m_cfg.seekMaxFrames;
    case kSetDblClickMs: return m_cfg.dblclickMs;
    default: return 0.0;
    }
}

void App::SetSettingBool(int id, bool v) {
    switch (id) {
    case kSetLoop:
        m_loop = v; m_cfg.loop = v; m_player.SetLoop(v);
        break;
    case kSetMuted:
        ApplyMuted(v); m_cfg.muted = v;
        break;
    case kSetAudio:
        m_cfg.audio = v; m_player.SetAudio(v);
        break;
    case kSetResume: m_cfg.resume = v; break;
    case kSetSavePos: m_cfg.savePosOnClose = v; break;
    case kSetHudReserve:
        m_cfg.hudReserve = v;
        if (v) m_hudAutoHidden = false;
        EvaluateIdle();
        ArmIdleTimer();
        break;
    case kSetSideArrows:
        m_cfg.sideArrows = v;
        if (!v) m_sideHover = 0;
        break;
    case kSetEsc: m_cfg.escKey = v; break;
    case kSetSeekMode: m_cfg.seekUseSeconds = v; break;
    case kSetDblClickMode: m_cfg.dblclickFullscreen = v; break;
    case kSetEnterMode: m_cfg.enterFullscreen = v; break;
    case kSetRestoreSize: m_cfg.restoreSize = v; break;
    case kSetRestorePos: m_cfg.restorePos = v; break;
    default: break;
    }
    m_dirty = true;
}

void App::SetSettingNum(int id, double v) {
    const SetMeta* m = FindSetMeta(id);
    if (!m) return;
    if (m->maxV > m->minV) {
        v = std::clamp(v, m->minV, m->maxV);
        if (m->kind == HudSetKind::Slider && m->step > 0.0)
            v = m->minV + std::round((v - m->minV) / m->step) * m->step;
    }
    switch (id) {
    case kSetVolume:
        ApplyVolume((int)std::lround(v), true);
        m_cfg.volume = m_volume.load();
        m_cfg.muted = m_muted.load();
        break;
    case kSetSpeedStep: m_cfg.speedStep = v; break;
    case kSetSpeedMax: m_cfg.speedMax = v; break;
    case kSetKeySpeedStep: m_cfg.keySpeedStep = v; break;
    case kSetHudAutoHide:
        m_cfg.hudAutoHideMs = (int)std::lround(v);
        EvaluateIdle();
        ArmIdleTimer();
        break;
    case kSetCursorHide:
        m_cfg.cursorHideMs = (int)std::lround(v);
        ArmIdleTimer();
        break;
    case kSetSubPx:
        m_subPx = (int)std::lround(v);
        m_cfg.subPx = m_subPx;
        break;
    case kSetSubStep: m_cfg.subStep = (int)std::lround(v); break;
    case kSetSubShift:
        m_subShift = (int)std::lround(v);
        m_cfg.subShift = m_subShift;
        break;
    case kSetSeekSecLeft: m_cfg.seekSecLeft = v; break;
    case kSetSeekSecUp: m_cfg.seekSecUp = v; break;
    case kSetSeekLeft: m_cfg.seekPctLeft = v; break;
    case kSetSeekUp: m_cfg.seekPctUp = v; break;
    case kSetSeekFrames: m_cfg.seekMaxFrames = (int)std::lround(v); break;
    case kSetDblClickMs: m_cfg.dblclickMs = (int)std::lround(v); break;
    default: break;
    }
    m_dirty = true;
}

void App::ResetAllSettings() {
    // F2 全部项恢复 Settings.h 默认值（运行中立即生效；写回 ini 仍走正常关窗保存）
    if (m_setEditDrag) { m_setEditDrag = false; ReleaseCapture(); }
    if (m_setDragId >= 0) { m_setDragId = -1; ReleaseCapture(); }
    m_setEditId = -1;
    m_setEditFresh = false;
    m_setEditCaret = m_setEditAnchor = 0;
    SetSettingBool(kSetLoop, true);
    SetSettingNum(kSetVolume, 100);
    SetSettingBool(kSetMuted, false);
    SetSettingBool(kSetAudio, true);
    m_cfg.audioDevice = L"auto";
    m_player.SetAudioDevice("auto");
    SetSettingBool(kSetResume, true);
    SetSettingBool(kSetSavePos, true);
    SetSettingNum(kSetSpeedStep, 1.0);
    SetSettingNum(kSetSpeedMax, 50.0);
    SetSettingNum(kSetKeySpeedStep, 2.0);
    SetSettingBool(kSetHudReserve, true);
    SetSettingNum(kSetHudAutoHide, 3000);
    SetSettingNum(kSetCursorHide, 2000);
    SetSettingBool(kSetSideArrows, true);
    m_cfg.accentRgb = kAccentDefault;
    m_cfg.accentText = L"#6E7B6C";
    ApplyAccent();
    SetSettingNum(kSetSubPx, 0);
    SetSettingNum(kSetSubStep, 2);
    SetSettingNum(kSetSubShift, 0);
    SetSettingBool(kSetSeekMode, true);
    SetSettingNum(kSetSeekSecLeft, 5.0);
    SetSettingNum(kSetSeekSecUp, 20.0);
    SetSettingNum(kSetSeekLeft, 0.05);
    SetSettingNum(kSetSeekUp, 10.0);
    SetSettingNum(kSetSeekFrames, 60);
    SetSettingBool(kSetEsc, true);
    SetSettingBool(kSetDblClickMode, true);
    SetSettingBool(kSetEnterMode, true);
    SetSettingNum(kSetDblClickMs, 200);
    SetSettingBool(kSetRestoreSize, false);
    SetSettingBool(kSetRestorePos, true);
    m_setHover = kSetLoop;
    m_setHot = -1;
    m_setHoverPart = SetPart::None;
    m_setNavVisible = false;
    m_setDropId = -1;
    m_setDropHover = -1;
    m_setFirst = 0;
    m_dirty = true;
}

void App::BuildSelectOptions(int id, std::vector<std::wstring>& opts, int& cur) const {
    opts.clear();
    cur = 0;
    if (id == kSetSeekMode) {
        opts.push_back(L"比例");
        opts.push_back(L"秒");
        cur = m_cfg.seekUseSeconds ? 1 : 0;
    } else if (id == kSetDblClickMode || id == kSetEnterMode) {
        opts.push_back(L"最大化");
        opts.push_back(L"全屏");
        const bool on = id == kSetDblClickMode ? m_cfg.dblclickFullscreen : m_cfg.enterFullscreen;
        cur = on ? 1 : 0;
    } else if (id == kSetAudioDevice) {
        opts.push_back(L"自动（默认设备）");
        for (const MpvAudioDevice& d : m_player.AudioDevices()) {
            const std::wstring nm = Utf8ToWide(d.name);
            if (nm.empty()) continue;
            bool dup = false;
            for (const auto& s : opts) if (s != L"自动（默认设备）" && _wcsicmp(s.c_str(), nm.c_str()) == 0) { dup = true; break; }
            if (!dup) opts.push_back(nm);
        }
        cur = 0;
        if (_wcsicmp(m_cfg.audioDevice.c_str(), L"auto") != 0) {
            for (int i = 1; i < (int)opts.size(); ++i)
                if (_wcsicmp(opts[(size_t)i].c_str(), m_cfg.audioDevice.c_str()) == 0) { cur = i; break; }
        }
    }
}

void App::ApplySelectOption(int id, int idx) {
    if (idx < 0) return;
    if (id == kSetSeekMode) {
        m_cfg.seekUseSeconds = (idx == 1);
        SettingEnsureVisible(m_setHover);
        m_dirty = true;
        return;
    }
    if (id == kSetDblClickMode) {
        m_cfg.dblclickFullscreen = (idx == 1);
        m_dirty = true;
        return;
    }
    if (id == kSetEnterMode) {
        m_cfg.enterFullscreen = (idx == 1);
        m_dirty = true;
        return;
    }
    if (id == kSetAudioDevice) {
        std::vector<std::wstring> opts;
        int cur = 0;
        BuildSelectOptions(id, opts, cur);
        if (idx >= (int)opts.size()) return;
        if (idx == 0) {
            m_cfg.audioDevice = L"auto";
            m_player.SetAudioDevice("auto");
        } else {
            m_cfg.audioDevice = opts[(size_t)idx];
            m_player.SetAudioDevice(WideToUtf8(m_cfg.audioDevice));
        }
        m_dirty = true;
    }
}

void App::CycleSettingSelect(int id, int dir) {
    std::vector<std::wstring> opts;
    int cur = 0;
    BuildSelectOptions(id, opts, cur);
    if (opts.empty()) return;
    const int nxt = (cur + dir + (int)opts.size()) % (int)opts.size();
    ApplySelectOption(id, nxt);
}

void App::OpenSettingDropdown(int id) {
    m_player.RefreshAudioDevices();
    std::vector<std::wstring> opts;
    int cur = 0;
    BuildSelectOptions(id, opts, cur);
    if (opts.empty()) return;
    m_setDropId = id;
    m_setDropHover = cur;
    m_setHot = -1;
    m_setHoverPart = SetPart::None;
    m_dirty = true;
}

void App::CloseSettingDropdown() {
    if (m_setDropId < 0 && m_setDropHover < 0) return;
    m_setDropId = -1;
    m_setDropHover = -1;
    m_dirty = true;
}

void App::SettingBeginEdit(int id) {
    const SetMeta* m = FindSetMeta(id);
    if (!m) return;
    m_setEditId = id;
    m_setEditFresh = true;
    std::wstring s;
    if (id == kSetAccent) {
        uint32_t rgb = m_cfg.accentRgb;
        wchar_t buf[16];
        swprintf(buf, 16, L"#%02X%02X%02X", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
        s = buf;
    } else {
        s = FmtSettingNum(GetSettingNum(id), m->decimals);
    }
    wcsncpy_s(m_setEditText, s.c_str(), _TRUNCATE);
    const int n = (int)wcslen(m_setEditText);
    m_setEditCaret = n;
    m_setEditAnchor = n;
    m_setEditDrag = false;
    m_dirty = true;
}

void App::SettingCommitEdit(bool cancel) {
    if (m_setEditId < 0) return;
    const int id = m_setEditId;
    if (m_setEditDrag) {
        m_setEditDrag = false;
        ReleaseCapture();
    }
    m_setEditCaret = m_setEditAnchor = 0;
    if (cancel) {
        m_setEditId = -1;
        m_setEditFresh = false;
        m_dirty = true;
        return;
    }
    const SetMeta* m = FindSetMeta(id);
    if (!m) { m_setEditId = -1; m_dirty = true; return; }
    const std::wstring s = m_setEditText;
    if (id == kSetAccent) {
        uint32_t rgb = 0;
        std::wstring hex;
        if (!ParseHexSetting(s.c_str(), rgb, hex)) return;   // 非法颜色：保持编辑框让用户改
        m_cfg.accentRgb = rgb;
        m_cfg.accentText = hex;
        ApplyAccent();
    } else {
        wchar_t* end = nullptr;
        const double v = wcstod(s.c_str(), &end);
        if (s.empty() || end == s.c_str() || *end != 0) return;   // 非法数字：保持编辑框
        SetSettingNum(id, v);
    }
    m_setEditId = -1;
    m_setEditFresh = false;
    m_dirty = true;
}

void App::SettingAdjust(int id, int dir) {
    const SetMeta* m = FindSetMeta(id);
    if (!m) return;
    if (m->kind == HudSetKind::Toggle) {
        SetSettingBool(id, dir > 0);
    } else if (m->kind == HudSetKind::Select) {
        CycleSettingSelect(id, dir);
    } else if (m->kind == HudSetKind::Slider || m->kind == HudSetKind::Number) {
        SetSettingNum(id, GetSettingNum(id) + m->step * dir);
    }
}

void App::BuildSettingRows(std::vector<HudSetRow>& rows) const {
    rows.clear();
    const wchar_t* lastSec = nullptr;
    for (const SetMeta& m : kSetMeta) {
        if (!SetVisibleInMode(m.id, m_cfg.seekUseSeconds)) continue;
        if (!lastSec || wcscmp(lastSec, m.section) != 0) {
            HudSetRow h;
            h.kind = HudSetKind::Header;
            h.text = m.section;
            rows.push_back(std::move(h));
            lastSec = m.section;
        }
        HudSetRow r;
        r.id = m.id;
        r.kind = m.kind;
        r.text = m.label;
        if (m.note) r.note = m.note;
        if (m_setEditId == m.id) {
            r.editing = true;
            r.edit = m_setEditText;
            r.editCaret = m_setEditCaret;
            r.editSelA = m_setEditAnchor;
            r.editSelB = m_setEditCaret;
        }
        switch (m.kind) {
        case HudSetKind::Toggle:
            r.on = GetSettingBool(m.id);
            break;
        case HudSetKind::Slider: {
            const double v = GetSettingNum(m.id);
            const double span = m.maxV - m.minV;
            r.norm = span > 0.0 ? (float)std::clamp((v - m.minV) / span, 0.0, 1.0) : 0.0f;
            r.value = FmtSettingNum(v, m.decimals) + (m.suffix ? m.suffix : L"");
            break;
        }
        case HudSetKind::Number:
            r.value = FmtSettingNum(GetSettingNum(m.id), m.decimals) + (m.suffix ? m.suffix : L"");
            break;
        case HudSetKind::Color: {
            const uint32_t rgb = m_cfg.accentRgb;
            wchar_t buf[16];
            swprintf(buf, 16, L"#%02X%02X%02X", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
            r.value = buf;
            r.swatch = Color{ uint8_t((rgb >> 16) & 0xFF), uint8_t((rgb >> 8) & 0xFF),
                              uint8_t(rgb & 0xFF), 255 };
            break;
        }
        case HudSetKind::Select:
            if (m.id == kSetAudioDevice) {
                r.value = _wcsicmp(m_cfg.audioDevice.c_str(), L"auto") == 0 ? L"自动（默认设备）" : m_cfg.audioDevice;
            } else if (m.id == kSetSeekMode) {
                r.value = m_cfg.seekUseSeconds ? L"秒" : L"比例";
            } else {
                r.value = GetSettingBool(m.id) ? L"全屏" : L"最大化";
            }
            break;
        default: break;
        }
        rows.push_back(std::move(r));
    }
}

int App::SettingsTotalRows() const {
    int n = 0;
    const wchar_t* lastSec = nullptr;
    for (const SetMeta& m : kSetMeta) {
        if (!SetVisibleInMode(m.id, m_cfg.seekUseSeconds)) continue;
        if (!lastSec || wcscmp(lastSec, m.section) != 0) { ++n; lastSec = m.section; }
        ++n;
    }
    return n;
}

int App::SettingsVisualIndex(int id) const {
    int n = 0;
    const wchar_t* lastSec = nullptr;
    for (const SetMeta& m : kSetMeta) {
        if (!SetVisibleInMode(m.id, m_cfg.seekUseSeconds)) continue;
        if (!lastSec || wcscmp(lastSec, m.section) != 0) { ++n; lastSec = m.section; }
        if (m.id == id) return n;
        ++n;
    }
    return 0;
}

void App::SettingEnsureVisible(int id) {
    const int cap = std::max(1, Hud::SettingsRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
    const int idx = SettingsVisualIndex(id);
    if (idx < m_setFirst) m_setFirst = idx;
    if (idx >= m_setFirst + cap) m_setFirst = idx - cap + 1;
    m_setFirst = std::clamp(m_setFirst, 0, std::max(0, SettingsTotalRows() - cap));
}

void App::OpenSettings() {
    if (m_setOpen) { CloseSettings(); return; }
    CloseMenu();
    m_help = false;
    m_sideHover = 0;
    m_hoverBar = false;
    m_clickPending = false;
    KillTimer(m_hwnd, 1);
    if (m_speedHold) EndSpeedHold();
    if (m_dragSeek) {
        m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
        m_scrubSec = -1.0;
    }
    m_dragSeek = m_dragPan = m_dragWin = false;
    m_lbDown = m_lbZoomed = m_winDragMoved = false;
    m_volBarDrag = false;
    m_mmbDown = false;
    m_ctrlDown = false;
    m_setOpen = true;
    m_pickOpen = false;
    m_pickDrag = 0;
    m_setHover = kSetLoop;
    m_setHot = -1;
    m_setHoverPart = SetPart::None;
    m_setNavVisible = false;   // 初始不显示整行焦点条，避免"凭空一条静选"
    m_setDropId = -1;
    m_setDropHover = -1;
    m_setFirst = 0;
    m_setDragId = -1;
    m_setEditId = -1;
    m_setEditFresh = false;
    m_setEditCaret = m_setEditAnchor = 0;
    m_setEditDrag = false;
    m_setEditText[0] = 0;
    m_cursorHidden = false;
    m_hudAutoHidden = false;
    m_player.RefreshAudioDevices();
    TouchMouseActivity();
    EvaluateIdle();
    ArmIdleTimer();
    m_dirty = true;
}

void App::CloseSettings() {
    if (m_pickOpen) ClosePicker(false);   // 关 F2 连带取消拾色器（还原原色）
    if (m_setDragId >= 0) {
        m_setDragId = -1;
        ReleaseCapture();
    }
    if (m_setEditDrag) {
        m_setEditDrag = false;
        ReleaseCapture();
    }
    m_setEditId = -1;
    m_setEditFresh = false;
    m_setEditCaret = m_setEditAnchor = 0;
    m_setDropId = -1;
    m_setDropHover = -1;
    m_setOpen = false;
    m_lastActivity = GetTickCount64();
    EvaluateIdle();
    ArmIdleTimer();
    m_dirty = true;
}

void App::ToggleHud() {
    // 当前恰好在「实际尺寸」（1 视频像素 = 1 屏幕像素）时，画布一换 s 就变了，
    // 记一下这个状态，切换后把 k 重新对准新画布的 1/s —— 否则右键的「实际尺寸 ↔ 适配」会认不出它。
    // 例外：k=1 且 s=1 时「未缩放(适配)」与「实际尺寸」数值重合，必须按未缩放处理，
    // 否则 Ctrl 隐藏后 s 变成 1，再显示时会被误判成实际尺寸，画面不再随新画布适配。
    const double sOld = FitScale();
    const bool atActual = sOld > 0.0 && std::fabs(m_k.load() - 1.0f) > 1e-4f &&
                          std::fabs(m_k.load() - (float)(1.0 / sOld)) <= 0.01f;
    m_hudHidden = !m_hudHidden;
    if (atActual) {
        const double sNew = FitScale();
        if (sNew > 0.0) m_k = (float)(1.0 / sNew);
    }
    if (m_hudHidden) {
        m_hoverBar = false;
        if (m_dragSeek) {   // 拖动中途隐藏底栏：先把预览收尾，否则 scrubbing 会一直挂着
            m_player.EndScrub(m_scrubSec >= 0.0 ? m_scrubSec : m_player.Clock());
            m_scrubSec = -1.0;
        }
        m_dragSeek = false;
        m_hudAutoHidden = false;
    } else {
        // 重新显示：从这一刻开始重新数自动隐藏的 3 秒（别一按 Ctrl 显示就立刻又收起）
        m_hudAutoHidden = false;
        m_lastActivity = GetTickCount64();
    }
    ClampPan();   // 画布高度变了，位移边界跟着变
    EvaluateIdle();
    m_dirty = true;
}

// ================================================================ 强调色拾色器
// F2 色块点击 → 自绘拾色器（黑半透明 + 纯白，几何/命中/手感同 F1/F2/右键菜单）。
// 不再调系统 ChooseColorW（浅色系统对话框，和面板风格打架）。
void App::PickAccentColor() { OpenPicker(); }

void App::OpenPicker() {
    m_pickOrig = m_cfg.accentRgb;
    RgbToHsv(m_pickOrig, m_pickH, m_pickS, m_pickV);
    m_pickDrag = 0;
    m_pickOpen = true;
    m_dirty = true;
}

uint32_t App::PickerRgb() const { return HsvToRgb(m_pickH, m_pickS, m_pickV); }

// 拖动/按键时实时写入 accent 并刷新底栏+播放头：所见即所得；取消时 ClosePicker(false) 还原原色。
void App::ApplyPickerLive() {
    const uint32_t rgb = PickerRgb();
    m_cfg.accentRgb = rgb;
    wchar_t buf[16];
    swprintf(buf, 16, L"#%02X%02X%02X", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
    m_cfg.accentText = buf;
    ApplyAccent();
    m_dirty = true;
}

void App::ClosePicker(bool commit) {
    if (!m_pickOpen) return;
    if (m_pickDrag) {
        m_pickDrag = 0;
        ReleaseCapture();
    }
    if (!commit) {
        m_cfg.accentRgb = m_pickOrig;
        wchar_t buf[16];
        swprintf(buf, 16, L"#%02X%02X%02X", (m_pickOrig >> 16) & 0xFF, (m_pickOrig >> 8) & 0xFF,
                 m_pickOrig & 0xFF);
        m_cfg.accentText = buf;
        ApplyAccent();
    }
    m_pickOpen = false;
    m_lastActivity = GetTickCount64();
    ArmIdleTimer();
    m_dirty = true;
}

LRESULT App::HandlePickerMouse(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    (void)wp;
    const POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    auto dragTo = [&]() {
        HudRect r{};
        if (m_pickDrag == kPickSV) {
            if (m_hud.PickerRegion(kPickSV, r) && r.right > r.left && r.bottom > r.top) {
                const float fx = std::clamp(((float)p.x - r.left) / (r.right - r.left), 0.0f, 1.0f);
                const float fy = std::clamp(((float)p.y - r.top) / (r.bottom - r.top), 0.0f, 1.0f);
                m_pickS = fx;
                m_pickV = 1.0f - fy;
                ApplyPickerLive();
            }
        } else if (m_pickDrag == kPickHue) {
            if (m_hud.PickerRegion(kPickHue, r) && r.bottom > r.top) {
                const float fy = std::clamp(((float)p.y - r.top) / (r.bottom - r.top), 0.0f, 1.0f);
                m_pickH = fy * 360.0f;
                ApplyPickerLive();
            }
        }
    };
    switch (msg) {
    case WM_MOUSEMOVE:
        if (m_pickDrag) {
            dragTo();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
        }
        {
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
        }
        return 0;
    case WM_LBUTTONDOWN: {
        if (m_pickDrag) return 0;
        int part = 0, idx = -1;
        if (!m_hud.PickerHit((float)p.x, (float)p.y, part, idx)) return 0;   // 面板内空白/面板外：吞掉
        auto pickExact = [&](uint32_t rgb) {
            // 预设/自定义格按原值落色（HSV 往返四舍五入会差 1，预览/hex 必须一致）
            float nh, ns, nv;
            RgbToHsv(rgb, nh, ns, nv);
            if (ns > 1e-5f) m_pickH = nh;
            m_pickS = ns;
            m_pickV = nv;
            m_cfg.accentRgb = rgb;
            wchar_t buf[16];
            swprintf(buf, 16, L"#%02X%02X%02X", (rgb >> 16) & 0xFF, (rgb >> 8) & 0xFF, rgb & 0xFF);
            m_cfg.accentText = buf;
            ApplyAccent();
            m_dirty = true;
        };
        switch (part) {
        case kPickSV:
            m_pickDrag = kPickSV;
            SetCapture(hwnd);
            dragTo();
            break;
        case kPickHue:
            m_pickDrag = kPickHue;
            SetCapture(hwnd);
            dragTo();
            break;
        case kPickPreset:
            if (idx >= 0 && idx < 48) pickExact(Hud::PickerPreset(idx));
            break;
        case kPickCustom:
            if (idx >= 0 && idx < 16 && (m_pickCustomMask & (1u << idx))) pickExact(m_pickCustom[idx]);
            break;
        case kPickAdd:
            m_pickCustom[m_pickCustomNext & 15] = m_cfg.accentRgb;
            m_pickCustomMask |= (1u << (m_pickCustomNext & 15));
            m_pickCustomNext = (m_pickCustomNext + 1) & 15;
            m_dirty = true;
            break;
        case kPickOk:
            ClosePicker(true);
            return 0;
        case kPickCancel:
            ClosePicker(false);
            return 0;
        default:
            break;
        }
        m_lastActivity = GetTickCount64();
        ArmIdleTimer();
        m_dirty = true;
        return 0;
    }
    case WM_LBUTTONUP:
        if (m_pickDrag) {
            m_pickDrag = 0;
            ReleaseCapture();
            m_dirty = true;
        }
        m_lastActivity = GetTickCount64();
        ArmIdleTimer();
        return 0;
    default:
        return 0;
    }
}

LRESULT App::HandlePickerKey(UINT msg, WPARAM wp, LPARAM lp) {
    (void)lp;
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        if (wp == VK_ESCAPE) { ClosePicker(false); return 0; }
        if (wp == VK_RETURN) { ClosePicker(true); return 0; }
        if (wp == VK_F2) { ClosePicker(false); CloseSettings(); return 0; }
        bool changed = false;
        if (wp == VK_LEFT) { m_pickH -= 2.0f; if (m_pickH < 0.0f) m_pickH += 360.0f; changed = true; }
        else if (wp == VK_RIGHT) { m_pickH += 2.0f; if (m_pickH >= 360.0f) m_pickH -= 360.0f; changed = true; }
        else if (wp == VK_UP) { m_pickV = std::min(1.0f, m_pickV + 0.02f); changed = true; }
        else if (wp == VK_DOWN) { m_pickV = std::max(0.0f, m_pickV - 0.02f); changed = true; }
        else if (wp == VK_PRIOR) { m_pickS = std::min(1.0f, m_pickS + 0.02f); changed = true; }
        else if (wp == VK_NEXT) { m_pickS = std::max(0.0f, m_pickS - 0.02f); changed = true; }
        if (changed) {
            ApplyPickerLive();
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
        }
        return 0;   // 其余按键（含 WM_CHAR）一律吞掉，不穿透
    }
    return 0;
}

// F2 面板开着时的鼠标事件：面板内部结构（kSetMeta）只在本文件可见，Handle 不直接摸。
LRESULT App::HandleSettingsMouse(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (m_pickOpen) return HandlePickerMouse(hwnd, msg, wp, lp);   // 拾色器层优先，全部吞掉
    const POINT p{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    // Select 下拉列表打开时独占鼠标（combobox 语义）：只在列表内悬停/选择，点外面只关列表不穿透
    if (m_setDropId >= 0) {
        switch (msg) {
        case WM_MOUSEMOVE: {
            const int idx = m_hud.SelectDropHit((float)p.x, (float)p.y);
            if (idx >= 0 && idx != m_setDropHover) {
                m_setDropHover = idx;
                m_dirty = true;
            }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_LBUTTONDOWN: {
            const int did = m_setDropId;
            const int idx = m_hud.SelectDropHit((float)p.x, (float)p.y);
            CloseSettingDropdown();
            if (idx >= 0) ApplySelectOption(did, idx);
            m_setHot = -1;
            m_setHoverPart = SetPart::None;
            m_dirty = true;
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        }
        case WM_LBUTTONUP:
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            return 0;
        default:
            return 0;
        }
    }
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (m_setEditDrag && m_setEditId >= 0) {
            // 编辑框拖选：光标跟手移动，锚点不动 → 蓝色选区实时伸缩
            m_setEditFresh = false;
            int ci = 0;
            if (m_hud.SettingsEditCaretAt((float)p.x, (int)wcslen(m_setEditText), ci) &&
                ci != m_setEditCaret) {
                m_setEditCaret = ci;
                m_dirty = true;
            }
        } else if (m_setDragId >= 0) {
            HudRect sr{};
            const SetMeta* mt = FindSetMeta(m_setDragId);
            if (mt && m_hud.SettingsSliderRect(m_setDragId, sr) && sr.right > sr.left) {
                const float f = std::clamp(((float)p.x - sr.left) / (sr.right - sr.left), 0.0f, 1.0f);
                SetSettingNum(m_setDragId, mt->minV + (double)f * (mt->maxV - mt->minV));
                m_dirty = true;
            }
        } else if (m_setEditId < 0) {
            // 鼠标悬停 = 逐帧 HoveredId（ImGui ItemHoverable）：离开控件/落到空白立即熄灭，
            // 不保留、不复用为键盘焦点；只有落在控件矩形上才亮该控件自身。
            int id = -1;
            SetPart part = SetPart::None;
            const bool onCtrl = m_hud.SettingsHit((float)p.x, (float)p.y, id, part) &&
                                part != SetPart::None && (id >= 0 || id == kSetResetId);
            const int nh = onCtrl ? id : -1;
            const SetPart np = onCtrl ? part : SetPart::None;
            if (nh != m_setHot || np != m_setHoverPart) {
                m_setHot = nh;
                m_setHoverPart = np;
                if (onCtrl) m_setNavVisible = false;   // 鼠标介入则收起键盘焦点条
                m_dirty = true;
            }
        }
        TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
        TrackMouseEvent(&tme);
        return 0;
    }
    case WM_LBUTTONDOWN:
        if (m_setDragId >= 0) return 0;
        {
            int id = -1;
            SetPart part = SetPart::None;
            const bool hit = m_hud.SettingsHit((float)p.x, (float)p.y, id, part);
            // 同一时刻只允许一个 active 控件（ImGui ActiveId 语义）：
            // 点自己输入框 → 保持编辑不重置；点其他任何地方 → 先结算/取消编辑再处理。
            if (m_setEditId >= 0) {
                if (hit && id == m_setEditId && part == SetPart::Field) {
                    // 已在本输入框：落光标并开始按住拖选（不再直接 return 保持原位）
                    int ci = 0;
                    if (m_hud.SettingsEditCaretAt((float)p.x, (int)wcslen(m_setEditText), ci))
                        m_setEditCaret = ci;
                    m_setEditAnchor = m_setEditCaret;
                    m_setEditFresh = false;
                    m_setEditDrag = true;
                    SetCapture(hwnd);
                    m_lastActivity = GetTickCount64();
                    ArmIdleTimer();
                    m_dirty = true;
                    return 0;
                }
                SettingCommitEdit(false);
                if (m_setEditId >= 0) SettingCommitEdit(true);
                if (m_setEditId >= 0) return 0;   // 非法输入：留在原框继续改
            }
            if (!hit || part == SetPart::None || (id < 0 && id != kSetResetId)) {
                m_setHot = -1;   // 空白：清掉悬停控件，吞掉不动作
                m_setHoverPart = SetPart::None;
                m_dirty = true;
                return 0;
            }
            const SetMeta* m = FindSetMeta(id);
            if (!m) {
                if (id == kSetResetId) { ResetAllSettings(); return 0; }   // 标题栏「重置」
                if (id == 0) { CloseSettings(); return 0; }   // 标题栏关闭 X
                return 0;
            }
            m_setHover = id;   // 点击即把键盘焦点给该行（之后 ←→ 可继续调它）
            m_setHot = id;
            m_setHoverPart = part;
            m_setNavVisible = false;
            // 激活按「行种类 × 命中分区」分派，每个控件只认自己的命中区（同列表项：点项才触发）
            switch (m->kind) {
            case HudSetKind::Toggle:
                if (part == SetPart::Control) SetSettingBool(id, !GetSettingBool(id));
                break;
            case HudSetKind::Select:
                if (part == SetPart::Control) OpenSettingDropdown(id);
                break;
            case HudSetKind::Number:
                if (part == SetPart::Field) {
                    SettingBeginEdit(id);
                    m_setEditDrag = true;
                    SetCapture(hwnd);
                }
                break;
            case HudSetKind::Color:
                if (part == SetPart::Control) {
                    PickAccentColor();   // 色块 → 自绘拾色器；输入框仍走 Field 十六进制编辑
                } else if (part == SetPart::Field) {
                    SettingBeginEdit(id);
                    m_setEditDrag = true;
                    SetCapture(hwnd);
                }
                break;
            case HudSetKind::Slider:
                if (part == SetPart::Slider) {
                    m_setDragId = id;
                    SetCapture(hwnd);
                    HudRect sr{};
                    if (m_hud.SettingsSliderRect(id, sr) && sr.right > sr.left) {
                        const float f = std::clamp(((float)p.x - sr.left) / (sr.right - sr.left), 0.0f, 1.0f);
                        SetSettingNum(id, m->minV + (double)f * (m->maxV - m->minV));
                    }
                } else if (part == SetPart::Field) {
                    SettingBeginEdit(id);
                    m_setEditDrag = true;
                    SetCapture(hwnd);
                }
                break;
            default:
                break;
            }
            m_lastActivity = GetTickCount64();
            ArmIdleTimer();
            m_dirty = true;
        }
        return 0;
    case WM_LBUTTONUP:
        if (m_setEditDrag) {
            m_setEditDrag = false;
            ReleaseCapture();
        }
        if (m_setDragId >= 0) {
            m_setDragId = -1;
            ReleaseCapture();
        }
        m_lastActivity = GetTickCount64();
        ArmIdleTimer();
        m_dirty = true;
        return 0;
    default:
        return 0;
    }
}

// F2 面板开着时的键盘事件（KEYDOWN/SYSKEYDOWN/CHAR）。
LRESULT App::HandleSettingsKey(UINT msg, WPARAM wp, LPARAM lp) {
    (void)lp;
    if (m_pickOpen) return HandlePickerKey(msg, wp, lp);   // 拾色器层优先
    // Select 下拉列表打开时独占键盘：↑↓ 选项环绕、Enter/Space 确认、Esc 只关列表、F2 关设置
    if (m_setDropId >= 0) {
        if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
            if (wp == VK_ESCAPE) { CloseSettingDropdown(); return 0; }
            if (wp == VK_F2) { CloseSettingDropdown(); CloseSettings(); return 0; }
            std::vector<std::wstring> opts;
            int cur = 0;
            BuildSelectOptions(m_setDropId, opts, cur);
            if (!opts.empty()) {
                const int n = (int)opts.size();
                if (wp == VK_UP)
                    m_setDropHover = (m_setDropHover <= 0) ? n - 1 : m_setDropHover - 1;
                else if (wp == VK_DOWN)
                    m_setDropHover = (m_setDropHover < 0 || m_setDropHover >= n - 1) ? 0 : m_setDropHover + 1;
                else if (wp == VK_RETURN || wp == VK_SPACE) {
                    const int did = m_setDropId;
                    const int idx = m_setDropHover;
                    CloseSettingDropdown();
                    ApplySelectOption(did, idx);
                    return 0;
                }
                m_dirty = true;
            }
            return 0;
        }
        return 0;   // 含 WM_CHAR 全吞
    }
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        if (m_setEditId >= 0) {
            if (wp == VK_F2) { CloseSettings(); return 0; }
            if (wp == VK_ESCAPE) { SettingCommitEdit(true); return 0; }
            if (wp == VK_RETURN) { SettingCommitEdit(false); return 0; }
            if (wp == VK_BACK) {
                const int n = (int)wcslen(m_setEditText);
                if (m_setEditFresh) {
                    m_setEditText[0] = 0;
                    m_setEditCaret = m_setEditAnchor = 0;
                    m_setEditFresh = false;
                } else {
                    const int lo = std::min(m_setEditAnchor, m_setEditCaret);
                    const int hi = std::max(m_setEditAnchor, m_setEditCaret);
                    if (hi > lo) {
                        std::wstring s(m_setEditText);
                        s.erase((size_t)lo, (size_t)(hi - lo));
                        wcsncpy_s(m_setEditText, s.c_str(), _TRUNCATE);
                        m_setEditCaret = m_setEditAnchor = lo;
                    } else if (m_setEditCaret > 0 && n > 0) {
                        const int at = std::min(m_setEditCaret, n);
                        std::wstring s(m_setEditText);
                        s.erase((size_t)(at - 1), 1);
                        wcsncpy_s(m_setEditText, s.c_str(), _TRUNCATE);
                        m_setEditCaret = m_setEditAnchor = at - 1;
                    }
                }
                m_dirty = true;
                return 0;
            }
            if (wp == VK_LEFT || wp == VK_RIGHT || wp == VK_HOME || wp == VK_END) {
                const int n = (int)wcslen(m_setEditText);
                const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
                const int lo = std::min(m_setEditAnchor, m_setEditCaret);
                const int hi = std::max(m_setEditAnchor, m_setEditCaret);
                int nc = m_setEditCaret;
                if (wp == VK_HOME) nc = 0;
                else if (wp == VK_END) nc = n;
                else if (!shift && hi > lo) nc = (wp == VK_LEFT) ? lo : hi;
                else nc = std::clamp(m_setEditCaret + (wp == VK_LEFT ? -1 : +1), 0, n);
                m_setEditCaret = nc;
                if (!shift) m_setEditAnchor = nc;
                m_setEditFresh = false;
                m_dirty = true;
                return 0;
            }
            if ((wp == 'A' || wp == 'a') && (GetKeyState(VK_CONTROL) & 0x8000) != 0) {
                m_setEditAnchor = 0;
                m_setEditCaret = (int)wcslen(m_setEditText);
                m_setEditFresh = false;
                m_dirty = true;
                return 0;
            }
            return 0;
        }
        if (wp == VK_F2) { CloseSettings(); return 0; }
        if (wp == VK_ESCAPE) { CloseSettings(); return 0; }
        if (wp == VK_UP || wp == VK_DOWN || wp == VK_PRIOR || wp == VK_NEXT ||
            wp == VK_HOME || wp == VK_END) {
            // 只走当前模式可见的行（隐藏的秒/比例行不能成为焦点）
            int ids[64];
            int nVis = 0;
            const int nMeta = (int)(sizeof(kSetMeta) / sizeof(kSetMeta[0]));
            for (int i = 0; i < nMeta && nVis < 64; ++i)
                if (SetVisibleInMode(kSetMeta[i].id, m_cfg.seekUseSeconds))
                    ids[nVis++] = kSetMeta[i].id;
            if (nVis <= 0) return 0;
            int cur = 0;
            for (int i = 0; i < nVis; ++i) if (ids[i] == m_setHover) { cur = i; break; }
            // 同 mpv console.lua selectable：↑↓ 首尾环绕，PgUp/PgDn 按可见行数翻页，Home/End 到两端
            const int page = std::max(1, Hud::SettingsRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
            if (wp == VK_UP) cur = (cur <= 0) ? nVis - 1 : cur - 1;
            else if (wp == VK_DOWN) cur = (cur >= nVis - 1) ? 0 : cur + 1;
            else if (wp == VK_PRIOR) cur = std::max(0, cur - page + 1);
            else if (wp == VK_NEXT) cur = std::min(nVis - 1, cur + page - 1);
            else if (wp == VK_HOME) cur = 0;
            else cur = nVis - 1;
            m_setHover = ids[cur];
            m_setNavVisible = true;   // 键盘导航：显示整行焦点条
            m_setHot = -1;
            m_setHoverPart = SetPart::None;
            SettingEnsureVisible(m_setHover);
            m_dirty = true;
            return 0;
        }
        if (wp == VK_LEFT || wp == VK_RIGHT) {
            if (m_setHover < 0) m_setHover = kSetMeta[0].id;
            m_setNavVisible = true;
            m_setHot = -1;
            m_setHoverPart = SetPart::None;
            SettingAdjust(m_setHover, wp == VK_LEFT ? -1 : +1);
            return 0;
        }
        if (wp == VK_RETURN || wp == VK_SPACE) {
            if (m_setHover < 0) m_setHover = kSetMeta[0].id;
            m_setNavVisible = true;
            m_setHot = -1;
            m_setHoverPart = SetPart::None;
            const SetMeta* m = FindSetMeta(m_setHover);
            if (m) {
                if (m->kind == HudSetKind::Toggle) SetSettingBool(m->id, !GetSettingBool(m->id));
                else if (m->kind == HudSetKind::Select) CycleSettingSelect(m->id, +1);
                else if (m->kind == HudSetKind::Slider || m->kind == HudSetKind::Number ||
                         m->kind == HudSetKind::Color) SettingBeginEdit(m->id);
            }
            return 0;
        }
        return 0;   // Ctrl / Alt / F1 / F3 / F4 / F12 / 空格以外的快捷键全部吞掉
    }
    // WM_CHAR：文本编辑只收数字/小数点/负号或十六进制字符（不需要中文输入法）
    if (m_setEditId >= 0 && wp >= 32 && wp < 127) {
        const SetMeta* m = FindSetMeta(m_setEditId);
        const wchar_t ch = (wchar_t)wp;
        // 选区/光标处插入：Fresh = 整段替换；有选区 = 删选区再插；否则光标处插入
        std::wstring base;
        int caret = 0;
        int lo = std::min(m_setEditAnchor, m_setEditCaret);
        int hi = std::max(m_setEditAnchor, m_setEditCaret);
        if (m_setEditFresh) {
            caret = 0;
        } else {
            base = m_setEditText;
            const int n0 = (int)base.size();
            lo = std::clamp(lo, 0, n0);
            hi = std::clamp(hi, 0, n0);
            caret = std::clamp(m_setEditCaret, 0, n0);
            if (hi > lo) {
                base.erase((size_t)lo, (size_t)(hi - lo));
                caret = lo;
            }
        }
        std::wstring cand = base;
        cand.insert(cand.begin() + caret, ch);
        bool ok = true;
        if (m && m->kind == HudSetKind::Color) {
            if (cand.size() > 7) ok = false;
            for (size_t i = 0; ok && i < cand.size(); ++i) {
                const wchar_t c = cand[i];
                if (c == L'#') { if (i != 0) ok = false; }
                else if (!((c >= L'0' && c <= L'9') || (c >= L'a' && c <= L'f') ||
                           (c >= L'A' && c <= L'F'))) ok = false;
            }
        } else {
            if (cand.size() > 12) ok = false;
            bool seenDot = false;
            for (size_t i = 0; ok && i < cand.size(); ++i) {
                const wchar_t c = cand[i];
                if (c == L'-') { if (i != 0) ok = false; }
                else if (c == L'.') { if (seenDot) ok = false; seenDot = true; }
                else if (!(c >= L'0' && c <= L'9')) ok = false;
            }
        }
        if (ok) {
            wcsncpy_s(m_setEditText, cand.c_str(), _TRUNCATE);
            m_setEditCaret = m_setEditAnchor = caret + 1;
            m_setEditFresh = false;
            m_dirty = true;
        }
    }
    return 0;
}

