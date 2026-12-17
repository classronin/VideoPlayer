#include "App.h"
#include "Util.h"


// 侧边翻页箭头矩形：160×160·dpi，距左右边 50·dpi，画布（底栏以上）垂直居中。
// 与 Hud::DrawSideArrows 的几何必须一致（命中区和画出来的是同一块）。
HudRect App::SideArrowRect(int side) const {
    const float d = m_dpi / 96.0f;
    const float sz = 160.0f * d, margin = 50.0f * d;
    const float barTop = (float)m_gfx.Height() - 100.0f * d;   // 同 Hud::Compute：底栏上沿
    const float top = std::round((barTop - sz) * 0.5f);
    const float left = (side < 0) ? margin : ((float)m_gfx.Width() - margin - sz);
    return HudRect(left, top, left + sz, top + sz);
}
HudLayout App::LayoutForHit() {
    // 底栏硬隐藏或闲置自动收起时都不接命中：那块区域归画面（可拖窗/缩放/双击全屏）
    if (m_hudHidden || m_hudAutoHidden) return HudLayout{};
    return m_hud.HitLayout((float)m_gfx.Width(), (float)m_gfx.Height(), m_dpi / 96.0f);
}


void App::CloseMenu() {
    const bool changed = m_menuOpen.exchange(kMenuNone) != kMenuNone || m_menuHover != -1;
    m_menuHover = -1;
    if (changed) m_dirty = true;
}


int App::MenuCount() const {
    const int kind = m_menuOpen.load();
    if (kind == kMenuSubtitle) return SubTotal() + 2;   // 关闭字幕 + 内嵌 + 外挂 + 加载外部字幕…
    if (kind == kMenuAudioDevice) return (int)m_player.AudioDevices().size();
    if (kind == kMenuAudioTrack) return m_player.AudioTrackCount() + 1;
    return 0;
}


int App::AudioDeviceIndex() const {
    const std::vector<MpvAudioDevice> devs = m_player.AudioDevices();
    const std::string cur = m_player.AudioDevice();
    for (int i = 0; i < (int)devs.size(); ++i) {
        if (devs[i].name == cur) return i;
    }
    return -1;
}


int App::MenuSelected() const {
    const int kind = m_menuOpen.load();
    if (kind == kMenuSubtitle) return SubCur() + 1;
    if (kind == kMenuAudioDevice) return AudioDeviceIndex();
    if (kind == kMenuAudioTrack) return m_player.AudioTrackSel() + 1;
    return -1;
}


void App::OpenSubtitleMenu() {
    const bool was = m_menuOpen.load() == kMenuSubtitle;
    CloseMenu();
    if (was || !m_player.Opened()) return;
    // 列表始终可开：即使没有内嵌/外挂轨，也还有「加载外部字幕…」一项
    const int total = SubTotal() + 2;
    const int rows = std::max(1, Hud::MenuRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
    const int sel = std::clamp(SubCur() + 1, 0, total - 1);
    m_menuFirst = std::clamp(sel - 2, 0, std::max(0, total - rows));
    m_menuHover = sel;
    m_menuOpen = kMenuSubtitle;
    m_dirty = true;
}


void App::OpenAudioMenu() {
    const bool was = m_menuOpen.load() == kMenuAudioDevice;
    CloseMenu();
    if (was || !m_player.Opened()) return;
    m_player.RefreshAudioDevices();   // 同步问一次 mpv（UI 线程）；渲染线程只读缓存
    const int total = (int)m_player.AudioDevices().size();
    if (total <= 0) { m_dirty = true; return; }
    const int rows = std::max(1, Hud::MenuRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
    int sel = AudioDeviceIndex();
    if (sel < 0) sel = 0;
    m_menuFirst = std::clamp(sel - 2, 0, std::max(0, total - rows));
    m_menuHover = sel;
    m_menuOpen = kMenuAudioDevice;
    m_dirty = true;
}


void App::OpenAudioTrackMenu() {
    const bool was = m_menuOpen.load() == kMenuAudioTrack;
    CloseMenu();
    if (was || !m_player.Opened()) return;
    m_player.RefreshAudioTracks();   // 同步问一次 mpv（UI 线程）；渲染线程只读缓存
    const int total = m_player.AudioTrackCount() + 1;
    if (total <= 1) { m_dirty = true; return; }
    const int rows = std::max(1, Hud::MenuRowCapacity((float)m_gfx.Height(), m_dpi / 96.0f));
    const int sel = std::clamp(m_player.AudioTrackSel() + 1, 0, total - 1);
    m_menuFirst = std::clamp(sel - 2, 0, std::max(0, total - rows));
    m_menuHover = sel;
    m_menuOpen = kMenuAudioTrack;
    m_dirty = true;
}


void App::ActivateMenuItem(int idx) {
    const int kind = m_menuOpen.load();
    if (kind == kMenuSubtitle) {
        const int trackTotal = SubTotal();
        if (idx >= 0 && idx <= trackTotal) {
            SetSubtitleTrack(idx - 1);   // 0 = 关闭字幕，1..trackTotal = 统一字幕序号 0..trackTotal-1
        } else if (idx == trackTotal + 1) {
            CloseMenu();
            OpenSubDialog();             // 最后一项：加载外部字幕…
        }
    } else if (kind == kMenuAudioDevice) {
        const std::vector<MpvAudioDevice> devs = m_player.AudioDevices();
        if (idx >= 0 && idx < (int)devs.size()) {
            const std::wstring name = Utf8ToWide(devs[idx].name);
            if (name != m_cfg.audioDevice) {
                m_cfg.audioDevice = name;
                m_player.SetAudioDevice(devs[idx].name);
                m_dirty = true;
            }
        }
    } else if (kind == kMenuAudioTrack) {
        SetAudioTrack(idx - 1);   // 0 = 关闭音轨，1..n = 轨道 1..n
    }
}


void App::ApplySavedAudioDevice() {
    if (m_cfg.audioDevice.empty()) m_cfg.audioDevice = L"auto";
    if (m_cfg.audioDevice != L"auto") {
        m_player.RefreshAudioDevices();
        const std::vector<MpvAudioDevice> devs = m_player.AudioDevices();
        bool found = false;
        for (const auto& d : devs) {
            if (Utf8ToWide(d.name) == m_cfg.audioDevice) { found = true; break; }
        }
        if (!found) m_cfg.audioDevice = L"auto";
    }
    m_player.SetAudioDevice(WideToUtf8(m_cfg.audioDevice));
}


bool App::PointerBusy() const {
    // 拖动/按住/鼠标停在进度板上方：都不自动收起（否则指针没了按钮还亮着）
    return m_hoverBar || m_lbDown || m_dragPan || m_dragWin || m_dragSeek || m_mmbDown ||
           m_speedHold || m_volBarDrag || m_menuOpen.load() != kMenuNone || m_setOpen;
}


bool App::CanAutoHideHud() const {
    if (m_cfg.hudAutoHideMs <= 0) return false;
    if (m_cfg.hudReserve) return false;             // 底栏占位时藏进度板会留下空黑条或让画面跳动
    if (m_hudHidden) return false;                  // Ctrl 硬隐藏优先
    if (m_help) return false;
    if (GetForegroundWindow() != m_hwnd) return false;
    if (!m_player.Opened() || m_player.Paused() || m_player.AtEnd()) return false;
    return !PointerBusy();
}


void App::ArmIdleTimer() {
    if (!m_hwnd) return;
    KillTimer(m_hwnd, 3);
    const uint64_t now = GetTickCount64();
    uint64_t next = UINT64_MAX;
    if (!m_cursorHidden && m_cfg.cursorHideMs > 0 && !m_help && !PointerBusy()) {
        next = m_lastActivity + (uint64_t)m_cfg.cursorHideMs;
    }
    if (!m_hudAutoHidden.load() && CanAutoHideHud()) {
        const uint64_t t = m_lastActivity + (uint64_t)m_cfg.hudAutoHideMs;
        if (next == UINT64_MAX || t < next) next = t;
    }
    if (next == UINT64_MAX) return;
    uint64_t delay = next > now ? next - now : 1;
    if (delay > 60000) delay = 60000;
    SetTimer(m_hwnd, 3, (UINT)delay, nullptr);
}


void App::EvaluateIdle() {
    if (!m_hwnd) return;
    const uint64_t now = GetTickCount64();
    bool redraw = false;
    if (m_hudAutoHidden.load() && !CanAutoHideHud()) {
        m_hudAutoHidden = false;
        redraw = true;
    }
    if (!m_hudAutoHidden.load() && CanAutoHideHud() && !PointerBusy() &&
        now >= m_lastActivity + (uint64_t)m_cfg.hudAutoHideMs) {
        m_hudAutoHidden = true;
        redraw = true;
    }
    if (!m_cursorHidden && m_cfg.cursorHideMs > 0 && !m_help && !PointerBusy() &&
        now >= m_lastActivity + (uint64_t)m_cfg.cursorHideMs) {
        m_cursorHidden = true;
        // 指针藏起来时画面左右 ◀ / ▶ 跟着一起藏；鼠标一动 TouchMouseActivity 恢复指针，
        // WM_MOUSEMOVE 再按光标所在区域立刻把对应箭头亮回来。
        m_sideHover = 0;
        POINT cp{};
        RECT wr{};
        if (GetCursorPos(&cp) && GetWindowRect(m_hwnd, &wr) && PtInRect(&wr, cp)) SetCursor(nullptr);
    }
    if (redraw) m_dirty = true;
    ArmIdleTimer();
}


void App::TouchMouseActivity() {
    m_lastActivity = GetTickCount64();
    if (m_cursorHidden) {
        m_cursorHidden = false;
        SetCursor(LoadCursorW(nullptr, IDC_ARROW));
    }
    if (m_hudAutoHidden.load()) {
        m_hudAutoHidden = false;
        m_dirty = true;
    }
    ArmIdleTimer();
}

